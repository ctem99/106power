/*
 * The 2D plug-in of the accelerator: the CFPlugIn that Mac OS X loads for a frame buffer whose IOCFPlugInTypes names it. The
 * window server asks its IOGraphicsAcceleratorInterface for routines that fill and copy the screen; they hand their rectangles
 * to the card through the user client (AccelUser.h). A region of the screen can also be copied into a surface
 * (IOFBBlitSurfaceCopy of IOKit). While OpenGL composes the screen, the window server moves windows by it: into the surface that
 * is the screen itself, shaped to the box that is about to change. Nothing else is drawn on; windows' surfaces have a user
 * client of their own (AccelSurface.h).
 *
 * The card's fills and copies are queued, not waited for: Flush, Synchronize and WaitComplete wait for the last one. When the
 * card refuses one, the error is kept and returned from then on until Reset; the processor never draws in its place, since the
 * order with what is queued would be lost.
 *
 * After radeonni/ga/RadeonNIGA.c of Firebrand (https://github.com/jbettcher-wg/firebrand, commit 8e912467f523), without its
 * counters and its drawing by the processor.
 *
 * Copyright (c) 2026 kouta-kun and Claude
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/graphics/IOGraphicsInterface.h>

#include "AccelUser.h"

/* B7A5C9D2-3F0E-4C61-9A84-6E1D52F07B38, as in Info.plist */
#define kFactoryID CFUUIDGetConstantUUIDWithBytes(NULL, 0xB7, 0xA5, 0xC9, 0xD2, 0x3F, 0x0E, 0x4C, 0x61, 0x9A, 0x84, 0x6E, 0x1D, \
	0x52, 0xF0, 0x7B, 0x38)

enum { kWaitMilliseconds = 2000 };

struct accelerator {
	IOGraphicsAcceleratorInterface *calls;
	CFUUIDRef factory;
	UInt32 references;
	io_connect_t connection;
	SInt32 width, height;		/* the screen's; read again on Reset, which follows a mode change. 0: not usable */
	int pending;			/* fence is the last operation's, and not known to have passed */
	uint32_t fence;
	IOReturn error;			/* the first since Reset */
	SInt32 target;			/* the window number of the surface that copyRegion writes to; 0: the screen */
};

struct fill {
	struct AccelUserFill head;
	struct AccelUserRect rects[kAccelMaxRects];
};

struct copy {
	struct AccelUserCopy head;
	struct AccelUserRect rects[kAccelMaxRects];
};

static IOGraphicsAcceleratorInterface calls;

static IOReturn readScreen(struct accelerator *me)
{
	struct AccelUserInfo info;
	size_t size = sizeof(info);
	IOReturn result = IOConnectCallStructMethod(me->connection, kAccelGetInfo, NULL, 0, &info, &size);

	me->width = me->height = 0;
	if (result != kIOReturnSuccess)
		return result;
	if (info.version != kAccelUserVersion || !info.screenWidth)
		return kIOReturnNotReady;
	me->width = info.screenWidth;
	me->height = info.screenHeight;
	return kIOReturnSuccess;
}

static IOReturn finish(struct accelerator *me)
{
	uint64_t in[2] = { me->fence, kWaitMilliseconds }, passed;
	uint32_t count = 1;
	IOReturn result;

	if (me->error || !me->pending)
		return me->error;
	result = IOConnectCallScalarMethod(me->connection, kAccelWait, in, 2, &passed, &count);
	if (result == kIOReturnSuccess)
		me->pending = 0;
	return result;
}

static IOReturn send(struct accelerator *me, uint32_t selector, const void *request, size_t size)
{
	uint64_t fence = 0;
	uint32_t count = 1;

	if (me->error)
		return me->error;
	me->error = IOConnectCallMethod(me->connection, selector, NULL, 0, request, size, &fence, &count, NULL, NULL);
	if (me->error == kIOReturnSuccess) {
		me->fence = (uint32_t)fence;
		me->pending = 1;
	}
	return me->error;
}

static IOReturn sendFill(struct accelerator *me, struct fill *fill)
{
	IOReturn result = me->error;

	if (fill->head.count)
		result = send(me, kAccelFill, fill, sizeof(fill->head) + fill->head.count * sizeof(fill->rects[0]));
	fill->head.count = 0;
	return result;
}

/*
 * OpenGL's contexts in this process that draw on the screen keep a picture of it, and may have put off showing the last of it.
 * The OpenGL driver, once it is loaded, is told of a copy before and after it.
 */
static void (*beforeCopy)(void);
static void (*afterCopy)(int count, const int *rects);

static void findOpenGL(void)
{
	void *driver;

	if (afterCopy)
		return;
	driver = dlopen("/System/Library/Extensions/RadeonAccelGL.bundle/Contents/MacOS/RadeonAccelGL", RTLD_LAZY | RTLD_NOLOAD);
	if (!driver)
		return;
	*(void **)&beforeCopy = dlsym(driver, "RadeonAccelGLBeforeCopy");
	if (beforeCopy)
		*(void **)&afterCopy = dlsym(driver, "RadeonAccelGLAfterCopy");
	if (!afterCopy)
		dlclose(driver);
}

static IOReturn sendCopy(struct accelerator *me, struct copy *copy)
{
	IOReturn result = me->error;

	if (copy->head.count) {
		findOpenGL();
		if (afterCopy)
			beforeCopy();
		result = send(me, kAccelCopy, copy, sizeof(copy->head) + copy->head.count * sizeof(copy->rects[0]));
		if (afterCopy && result == kIOReturnSuccess && !copy->head.to.handle)
			afterCopy((int)copy->head.count, (const int *)copy->rects);
	}
	copy->head.count = 0;
	return result;
}

/* one side of a rectangle against the screen's; 0 when nothing is left */
static int clip(SInt32 *at, SInt32 *length, SInt32 limit)
{
	if (*at < 0) {
		*length += *at;
		*at = 0;
	}
	if (*length > limit - *at)
		*length = limit - *at;
	return *length > 0;
}

/* A copy's target (x, y), width by height large, with its source (dx, dy) away: both have to lie inside, the source on the screen. */
static int addCopyTo(struct accelerator *me, struct copy *copy, SInt32 width, SInt32 height, SInt32 x, SInt32 y, SInt32 w, SInt32 h)
{
	SInt32 dx = copy->head.moveX, dy = copy->head.moveY;
	struct AccelUserRect *rect = &copy->rects[copy->head.count];

	if (!clip(&x, &w, width) || !clip(&y, &h, height))
		return 0;
	x += dx, y += dy;
	if (!clip(&x, &w, me->width) || !clip(&y, &h, me->height))
		return 0;
	rect->x = x - dx;
	rect->y = y - dy;
	rect->width = w;
	rect->height = h;
	copy->head.count++;
	return 1;
}

static int addCopy(struct accelerator *me, struct copy *copy, SInt32 x, SInt32 y, SInt32 w, SInt32 h)
{
	return addCopyTo(me, copy, me->width, me->height, x, y, w, h);
}

/* the surface's store as it is now, with a handle to be given back by freeStore */
static IOReturn getStore(struct accelerator *me, SInt32 window, struct AccelUserSurface *store)
{
	uint64_t in = (uint32_t)window;
	size_t size = sizeof(*store);

	return IOConnectCallMethod(me->connection, kAccelSurfaceBuffer, &in, 1, NULL, 0, NULL, NULL, store, &size);
}

/* where the window server's own surface lies on the screen */
static IOReturn getPlace(struct accelerator *me, struct AccelUserPlace *place)
{
	uint64_t in = kAccelScreenSurface;
	size_t size = sizeof(*place);

	return IOConnectCallMethod(me->connection, kAccelSurfacePlace, &in, 1, NULL, 0, NULL, NULL, place, &size);
}

static void freeStore(struct accelerator *me, const struct AccelUserSurface *store)
{
	uint64_t in = store->handle;

	IOConnectCallScalarMethod(me->connection, kAccelFree, &in, 1, NULL, NULL);
}

/* blitters */

enum { SOURCE_MASK = 0x7ffff000 };

/* IOKit asks for a blitter once and also calls it for a copy from one surface to another (IOFBBlitSurfaceSurfaceCopy). */
static int fromScreen(IOBlitSourceType sourceType)
{
	sourceType &= SOURCE_MASK;
	return sourceType == kIOBlitSourceDefault || sourceType == kIOBlitSourceFramebuffer;
}

static IOReturn fillRects(void *self, IOOptionBits options, IOBlitType type, IOBlitSourceType sourceType,
	IOBlitOperation *operation, void *source)
{
	struct accelerator *me = self;
	IOBlitRectangles *rects = (IOBlitRectangles *)operation;
	struct fill fill;
	IOItemCount i;

	if (!me || !me->width || !rects)
		return kIOReturnNotReady;
	if (me->target)
		return kIOReturnUnsupported;
	memset(&fill.head, 0, sizeof(fill.head));
	fill.head.value = rects->operation.color0;
	for (i = 0; i < rects->count; i++) {
		SInt32 x = rects->rects[i].x, y = rects->rects[i].y, w = rects->rects[i].width, h = rects->rects[i].height;
		struct AccelUserRect *rect = &fill.rects[fill.head.count];

		if (!clip(&x, &w, me->width) || !clip(&y, &h, me->height))
			continue;
		rect->x = x;
		rect->y = y;
		rect->width = w;
		rect->height = h;
		if (++fill.head.count == kAccelMaxRects && sendFill(me, &fill))
			return me->error;
	}
	return sendFill(me, &fill);
}

/* Each rectangle has its own way; one after the other, as they are listed. */
static IOReturn copyRects(void *self, IOOptionBits options, IOBlitType type, IOBlitSourceType sourceType,
	IOBlitOperation *operation, void *source)
{
	struct accelerator *me = self;
	IOBlitCopyRectangles *rects = (IOBlitCopyRectangles *)operation;
	struct copy copy;
	IOItemCount i;

	if (!me || !me->width || !rects)
		return kIOReturnNotReady;
	if (me->target)
		return kIOReturnUnsupported;
	memset(&copy.head, 0, sizeof(copy.head));
	for (i = 0; i < rects->count; i++) {
		copy.head.moveX = rects->rects[i].sourceX - rects->rects[i].x;
		copy.head.moveY = rects->rects[i].sourceY - rects->rects[i].y;
		if (addCopy(me, &copy, rects->rects[i].x, rects->rects[i].y, rects->rects[i].width, rects->rects[i].height) &&
		    sendCopy(me, &copy))
			break;
	}
	return me->error;
}

/* The screen and a surface are apart, so the order of the rectangles is free. An error of the lookup is this copy's alone. */
static IOReturn copyToSurface(struct accelerator *me, struct copy *copy, const IOAccelDeviceRegion *region)
{
	struct AccelUserSurface store;
	IOAccelBounds all = region->bounds;
	const IOAccelBounds *rects = region->num_rects ? region->rect : &all;
	UInt32 count = region->num_rects ? region->num_rects : 1, i;
	IOReturn result = getStore(me, me->target, &store);

	if (result != kIOReturnSuccess)
		return result;
	copy->head.to.handle = store.handle;
	copy->head.to.pitch = store.pitch;
	copy->head.to.bytes = store.bytes;
	for (i = 0; i < count; i++)
		if (addCopyTo(me, copy, store.width, store.height, rects[i].x - copy->head.moveX, rects[i].y - copy->head.moveY,
			rects[i].w, rects[i].h) && copy->head.count == kAccelMaxRects && sendCopy(me, copy))
			break;
	result = sendCopy(me, copy);
	freeStore(me, &store);
	return result;
}

/*
 * A region's rectangles are where the pixels are now, and deltaX and deltaY say where its bounds go. One request reads all its
 * rectangles before it writes one, so their order does not matter there. A region of more is sent in the order in which no
 * rectangle covers another's source before that is read: the bands (rectangles with the same y, listed from the top) away from
 * the motion first, and the same for the rectangles of a band.
 */
static IOReturn copyRegion(void *self, IOOptionBits options, IOBlitType type, IOBlitSourceType sourceType,
	IOBlitOperation *operation, void *source)
{
	struct accelerator *me = self;
	IOBlitCopyRegion *request = (IOBlitCopyRegion *)operation;
	IOAccelDeviceRegion *region = request ? request->region : NULL;
	struct AccelUserPlace place;
	struct copy copy;
	IOReturn result;
	SInt32 dx, dy;
	UInt32 count, first, end, i;

	if (!me || !me->width || !region)
		return kIOReturnNotReady;
	if (!fromScreen(sourceType))
		return kIOReturnUnsupported;
	dx = request->deltaX - region->bounds.x;
	dy = request->deltaY - region->bounds.y;
	if (me->target == kAccelScreenSurface) {
		result = getPlace(me, &place);
		if (result != kIOReturnSuccess)
			return result;
		dx += place.screenX;
		dy += place.screenY;
	}
	memset(&copy.head, 0, sizeof(copy.head));
	copy.head.moveX = -dx;
	copy.head.moveY = -dy;
	if (me->target && me->target != kAccelScreenSurface)
		return copyToSurface(me, &copy, region);
	count = region->num_rects;
	if (!count)
		addCopy(me, &copy, region->bounds.x + dx, region->bounds.y + dy, region->bounds.w, region->bounds.h);
	if (count <= kAccelMaxRects) {
		for (i = 0; i < count; i++)
			addCopy(me, &copy, region->rect[i].x + dx, region->rect[i].y + dy, region->rect[i].w, region->rect[i].h);
		return sendCopy(me, &copy);
	}
	for (first = dy > 0 ? count : 0; dy > 0 ? first > 0 : first < count; first = dy > 0 ? first : end) {
		if (dy > 0) {
			end = first--;
			while (first && region->rect[first - 1].y == region->rect[first].y)
				first--;
		} else
			for (end = first + 1; end < count && region->rect[end].y == region->rect[first].y; end++)
				;
		for (i = first; i < end; i++) {
			IOAccelBounds *rect = &region->rect[dx > 0 ? end - 1 - (i - first) : i];

			if (addCopy(me, &copy, rect->x + dx, rect->y + dy, rect->w, rect->h) && sendCopy(me, &copy))
				return me->error;
		}
	}
	return me->error;
}

/* IOGraphicsAcceleratorInterface */

static HRESULT queryInterface(void *self, REFIID wanted, LPVOID *out)
{
	struct accelerator *me = self;
	CFUUIDRef id = CFUUIDCreateFromUUIDBytes(NULL, wanted);
	int known = CFEqual(id, kIOGraphicsAcceleratorInterfaceID) || CFEqual(id, kIOCFPlugInInterfaceID) || CFEqual(id, IUnknownUUID);

	CFRelease(id);
	*out = known ? me : NULL;
	if (known)
		me->references++;
	return known ? S_OK : E_NOINTERFACE;
}

static ULONG addReference(void *self)
{
	return ++((struct accelerator *)self)->references;
}

static IOReturn stop(void *self)
{
	struct accelerator *me = self;
	IOReturn result = finish(me);

	if (me->connection)
		IOServiceClose(me->connection);
	me->connection = 0;
	me->width = me->height = 0;
	me->pending = 0;
	me->error = kIOReturnSuccess;
	return result;
}

static ULONG releaseReference(void *self)
{
	struct accelerator *me = self;
	ULONG left = --me->references;

	if (!left) {
		CFUUIDRef factory = me->factory;

		stop(me);
		free(me);
		CFPlugInRemoveInstanceForFactory(factory);
		CFRelease(factory);
	}
	return left;
}

static IOReturn probe(void *self, CFDictionaryRef properties, io_service_t service, SInt32 *order)
{
	return kIOReturnSuccess;
}

static IOReturn start(void *self, CFDictionaryRef properties, io_service_t service)
{
	struct accelerator *me = self;
	io_service_t accelerator = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching(kAccelServiceClass));
	IOReturn result;

	if (!accelerator)
		return kIOReturnNoDevice;
	result = IOServiceOpen(accelerator, mach_task_self(), kAccelClientType, &me->connection);
	IOObjectRelease(accelerator);
	if (result == kIOReturnSuccess)
		return readScreen(me);
	me->connection = 0;
	return result;
}

static IOReturn reset(void *self, IOOptionBits options)
{
	struct accelerator *me = self;

	me->error = kIOReturnSuccess;
	me->target = 0;
	(void)finish(me);
	return readScreen(me);
}

static IOReturn copyCapabilities(void *self, FourCharCode select, CFTypeRef *capabilities)
{
	return kIOReturnUnsupported;
}

static IOReturn flush(void *self, IOOptionBits options)
{
	return finish(self);
}

static IOReturn synchronize(void *self, UInt32 options, UInt32 x, UInt32 y, UInt32 w, UInt32 h)
{
	return finish(self);
}

static IOReturn getBeamPosition(void *self, IOOptionBits options, SInt32 *position)
{
	return kIOReturnUnsupported;
}

/* Only a surface that the window server has made already; its window number is all that is kept. */
static IOReturn allocateSurface(void *self, IOOptionBits options, IOBlitSurface *surface, void *cgsSurfaceID)
{
	struct accelerator *me = self;
	struct AccelUserSurface store;
	struct AccelUserPlace place;
	SInt32 window = (SInt32)(intptr_t)cgsSurfaceID;
	IOReturn result;

	if (!surface || !window)
		return kIOReturnBadArgument;
	surface->interfaceRef = NULL;
	if (options != kIOBlitHasCGSSurface)
		return kIOReturnUnsupported;
	if (window == kAccelScreenSurface) {
		result = getPlace(me, &place);
		if (result != kIOReturnSuccess)
			return result;
		store.width = place.width;
		store.height = place.height;
		store.pitch = 0;		/* no memory of its own */
	} else {
		result = getStore(me, window, &store);
		if (result != kIOReturnSuccess)
			return result;
		freeStore(me, &store);
	}
	surface->size.x = surface->size.y = 0;
	surface->size.width = store.width;
	surface->size.height = store.height;
	surface->rowBytes = store.pitch;
	surface->byteOffset = 0;
	surface->interfaceRef = (IOBlitMemoryRef)(intptr_t)window;
	return kIOReturnSuccess;
}

/* The destination stays: IOKit goes on with the old one when the next surface is refused, and that must not be the screen. */
static IOReturn freeSurface(void *self, IOOptionBits options, IOBlitSurface *surface)
{
	if (!surface)
		return kIOReturnBadArgument;
	surface->interfaceRef = NULL;
	return kIOReturnSuccess;
}

static IOReturn lockSurface(void *self, IOOptionBits options, IOBlitSurface *surface, vm_address_t *address)
{
	return kIOReturnUnsupported;
}

static IOReturn swapSurface(void *self, IOOptionBits options, IOBlitSurface *surface, IOOptionBits *swapFlags)
{
	return kIOReturnUnsupported;
}

static IOReturn setDestination(void *self, IOOptionBits options, IOBlitSurface *surface)
{
	struct accelerator *me = self;

	if (options == kIOBlitFramebufferDestination)
		me->target = 0;
	else if (options == kIOBlitSurfaceDestination && surface && surface->interfaceRef)
		me->target = (SInt32)(intptr_t)surface->interfaceRef;
	else
		return kIOReturnUnsupported;
	return kIOReturnSuccess;
}

static IOReturn getBlitter(void *self, IOOptionBits options, IOBlitType type, IOBlitSourceType sourceType, IOBlitterPtr *blitter)
{
	int screen = fromScreen(sourceType);

	if (!blitter)
		return kIOReturnBadArgument;
	type &= kIOBlitTypeVerbMask;
	if (type == kIOBlitTypeRects && (sourceType & SOURCE_MASK) == kIOBlitSourceSolid)
		*blitter = fillRects;
	else if (type == kIOBlitTypeCopyRects && screen)
		*blitter = copyRects;
	else if (type == kIOBlitTypeCopyRegion && screen)
		*blitter = copyRegion;
	else
		return kIOReturnUnsupported;
	return kIOReturnSuccess;
}

static IOReturn waitComplete(void *self, IOOptionBits options)
{
	return finish(self);
}

/* the factory function that Info.plist names */
void *org_106power_AccelGA(CFAllocatorRef allocator, CFUUIDRef type);

void *org_106power_AccelGA(CFAllocatorRef allocator, CFUUIDRef type)
{
	struct accelerator *me;

	if (!CFEqual(type, kIOGraphicsAcceleratorTypeID) || !(me = calloc(1, sizeof(*me))))
		return NULL;
	calls.QueryInterface = queryInterface;
	calls.AddRef = addReference;
	calls.Release = releaseReference;
	calls.version = kCurrentGraphicsInterfaceVersion;
	calls.revision = kCurrentGraphicsInterfaceRevision;
	calls.Probe = probe;
	calls.Start = start;
	calls.Stop = stop;
	calls.Reset = reset;
	calls.CopyCapabilities = copyCapabilities;
	calls.Flush = flush;
	calls.Synchronize = synchronize;
	calls.GetBeamPosition = getBeamPosition;
	calls.AllocateSurface = allocateSurface;
	calls.FreeSurface = freeSurface;
	calls.LockSurface = lockSurface;
	calls.UnlockSurface = swapSurface;
	calls.SwapSurface = swapSurface;
	calls.SetDestination = setDestination;
	calls.GetBlitter = getBlitter;
	calls.WaitComplete = waitComplete;
	me->calls = &calls;
	me->factory = CFRetain(kFactoryID);
	CFPlugInAddInstanceForFactory(me->factory);
	me->references = 1;
	return me;
}
