/*
 * Surfaces (AccelSurface.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include <IOKit/IOBufferMemoryDescriptor.h>

#include "AccelSurface.h"
#include "AccelUser.h"

#define super IOUserClient
OSDefineMetaClassAndStructors(org_106power_AccelSurface, OSObject)
OSDefineMetaClassAndStructors(org_106power_AccelSurfaceClient, IOUserClient)

enum { kMode = kIOAccelSurfaceModeWindowedBit | kIOAccelSurfaceModeColorDepth8888, kMaxVisible = 8192 };

/* the window server's own surface: the whole screen, drawn on as it is scanned out; it has a shape and no store */
enum { kScreenSurface = 1 };

void org_106power_AccelSurface::free()
{
	if (visible)
		IOFree(visible, visibleCount * sizeof(*visible));
	OSObject::free();
}

/* the accelerator's side */

org_106power_AccelSurface *org_106power_Accel::openSurface(SInt32 window, task_t task)
{
	org_106power_AccelSurface *surface;

	IOLockLock(fSurfaceLock);
	for (surface = fSurfaces; surface && surface->window != window; surface = surface->next)
		;
	if (!surface) {
		surface = new org_106power_AccelSurface;
		if (surface && !surface->init()) {
			surface->release();
			surface = 0;
		}
		if (surface) {
			surface->window = window;
			surface->opener = task;
			surface->next = fSurfaces;
			fSurfaces = surface;
		}
	}
	if (surface)
		surface->users++;
	IOLockUnlock(fSurfaceLock);
	return surface;
}

void org_106power_Accel::closeSurface(org_106power_AccelSurface *surface)
{
	org_106power_AccelSurface **link;

	IOLockLock(fSurfaceLock);
	if (!--surface->users) {
		for (link = &fSurfaces; *link != surface; link = &(*link)->next)
			;
		*link = surface->next;
		if (surface->store)
			releaseBuffer(surface->store);
		surface->release();
	}
	IOLockUnlock(fSurfaceLock);
}

IOReturn org_106power_Accel::shapeSurface(org_106power_AccelSurface *surface, const IOAccelDeviceRegion *region, UInt32 bytes)
{
	const UInt32 head = offsetof(IOAccelDeviceRegion, rect);
	org_106power_AccelBuffer *store = 0;
	AccelRect *visible = 0;
	AccelPixels pixels;
	IOReturn result = kIOReturnSuccess;
	UInt32 count, i, fence;

	if (bytes < head)
		return kIOReturnBadArgument;
	/* the caller's memory was copied by IOKit, so what is checked here stays */
	count = region->num_rects;
	if (count > kMaxVisible || count > (bytes - head) / sizeof(IOAccelBounds) || region->bounds.w <= 0 || region->bounds.h <= 0)
		return kIOReturnBadArgument;
	if (count) {
		visible = (AccelRect *)IOMalloc(count * sizeof(*visible));
		if (!visible)
			return kIOReturnNoMemory;
		for (i = 0; i < count; i++) {
			const IOAccelBounds *r = &region->rect[i];

			if (r->x < 0 || r->y < 0 || r->w < 0 || r->h < 0) {
				IOFree(visible, count * sizeof(*visible));
				return kIOReturnBadArgument;
			}
			visible[i].x = r->x;
			visible[i].y = r->y;
			visible[i].width = r->w;
			visible[i].height = r->h;
		}
	}
	IOLockLock(fSurfaceLock);
	if (surface->window == kScreenSurface) {
		surface->width = region->bounds.w;
		surface->height = region->bounds.h;
	} else if (!surface->store || surface->width != (UInt32)region->bounds.w || surface->height != (UInt32)region->bounds.h) {
		pixels.bytes = 4;
		pixels.pitch = (region->bounds.w * 4 + layout()->pitchAlign - 1) & ~(layout()->pitchAlign - 1);
		/* a 3D driver measures its pictures in whole tiles of up to 16 lines */
		store = allocateBuffer(kAccelVideo, (UInt64)pixels.pitch * ((region->bounds.h + 15) & ~15), 0);
		if (!store)
			result = kIOReturnNoMemory;
		else {
			AccelRect all = {0, 0, (UInt32)region->bounds.w, (UInt32)region->bounds.h};

			/* nothing of what another program had there is shown; what both sizes have stays */
			pixels.address = store->address;
			result = fill(store, &pixels, &all, 1, 0, &fence);
			if (surface->store) {
				if (all.width > surface->width)
					all.width = surface->width;
				if (all.height > surface->height)
					all.height = surface->height;
				if (result == kIOReturnSuccess)
					result = copy(surface->store, &surface->pixels, store, &pixels, &all, 1, 0, 0, &fence);
			}
			if (result != kIOReturnSuccess)
				releaseBuffer(store);
			else {
				if (surface->store)
					releaseBuffer(surface->store);
				surface->store = store;
				surface->pixels = pixels;
				surface->width = region->bounds.w;
				surface->height = region->bounds.h;
			}
		}
	}
	if (result == kIOReturnSuccess) {
		AccelRect *old = surface->visible;
		UInt32 oldCount = surface->visibleCount;

		surface->visible = visible;
		surface->visibleCount = count;
		surface->screenX = region->bounds.x;
		surface->screenY = region->bounds.y;
		visible = old;
		count = oldCount;
	}
	IOLockUnlock(fSurfaceLock);
	if (visible)
		IOFree(visible, count * sizeof(*visible));
	return result;
}

/* the visible part of the surface to the screen */
IOReturn org_106power_Accel::flushSurface(org_106power_AccelSurface *surface)
{
	IOReturn result = kIOReturnSuccess;
	UInt32 width, height, count, i, fence;
	AccelRect all, *rects, *cut;
	AccelPixels pixels;

	if (surface->window == kScreenSurface)
		return kIOReturnSuccess;
	if (!screen(&pixels, &width, &height))
		return kIOReturnNotReady;
	IOLockLock(fSurfaceLock);
	if (!surface->store || pixels.bytes != surface->pixels.bytes) {
		IOLockUnlock(fSurfaceLock);
		return surface->store ? kIOReturnUnsupported : kIOReturnNotReady;
	}
	count = surface->visibleCount;
	rects = surface->visible;
	if (!count) {
		SInt32 right = surface->screenX + (SInt32)surface->width, bottom = surface->screenY + (SInt32)surface->height;

		all.x = surface->screenX > 0 ? surface->screenX : 0;
		all.y = surface->screenY > 0 ? surface->screenY : 0;
		all.width = right > (SInt32)all.x ? right - all.x : 0;
		all.height = bottom > (SInt32)all.y ? bottom - all.y : 0;
		rects = &all;
		count = 1;
	}
	cut = (AccelRect *)IOMalloc(count * sizeof(*cut));
	if (!cut)
		result = kIOReturnNoMemory;
	else {
		for (i = 0; i < count; i++) {
			SInt32 x = rects[i].x, y = rects[i].y, right = x + (SInt32)rects[i].width, bottom = y + (SInt32)rects[i].height;

			/* inside the surface and the screen both */
			if (x < surface->screenX)
				x = surface->screenX;
			if (y < surface->screenY)
				y = surface->screenY;
			if (right > surface->screenX + (SInt32)surface->width)
				right = surface->screenX + surface->width;
			if (bottom > surface->screenY + (SInt32)surface->height)
				bottom = surface->screenY + surface->height;
			if (right > (SInt32)width)
				right = width;
			if (bottom > (SInt32)height)
				bottom = height;
			cut[i].x = x;
			cut[i].y = y;
			cut[i].width = right > x ? right - x : 0;
			cut[i].height = bottom > y ? bottom - y : 0;
		}
		result = copy(surface->store, &surface->pixels, 0, &pixels, cut, count, -surface->screenX, -surface->screenY, &fence);
		IOFree(cut, count * sizeof(*cut));
	}
	IOLockUnlock(fSurfaceLock);
	return result;
}

IOReturn org_106power_Accel::copySurface(SInt32 window, org_106power_AccelSurface *surface, org_106power_AccelBuffer **store,
	AccelSurfaceShape *shape, task_t asker)
{
	IOReturn result = kIOReturnNotFound;

	IOLockLock(fSurfaceLock);
	if (!surface)
		for (surface = fSurfaces; surface && surface->window != window; surface = surface->next)
			;
	if (surface) {
		result = kIOReturnNotReady;
		if (surface->store) {
			*store = surface->store;
			retainBuffer(surface->store);
			if (asker && asker != surface->opener)
				surface->drawn = true;
			shape->pixels = surface->pixels;
			shape->width = surface->width;
			shape->height = surface->height;
			shape->screenX = surface->screenX;
			shape->screenY = surface->screenY;
			result = kIOReturnSuccess;
		}
	}
	IOLockUnlock(fSurfaceLock);
	return result;
}

void org_106power_Accel::backSurface(org_106power_AccelSurface *surface, task_t task, UInt64 address, UInt32 pitch, bool stale)
{
	IOLockLock(fSurfaceLock);
	surface->backingTask = task;
	surface->backing = address;
	surface->backingPitch = pitch;
	surface->backingStale = stale;
	IOLockUnlock(fSurfaceLock);
}

bool org_106power_Accel::surfaceDrawn(org_106power_AccelSurface *surface)
{
	bool drawn;

	IOLockLock(fSurfaceLock);
	drawn = surface->drawn;
	IOLockUnlock(fSurfaceLock);
	return drawn;
}

IOReturn org_106power_Accel::surfacePlace(SInt32 window, task_t task, AccelUserPlace *place)
{
	org_106power_AccelSurface *surface;
	IOReturn result = kIOReturnNotFound;
	UInt32 i;

	bzero(place, sizeof(*place));
	IOLockLock(fSurfaceLock);
	for (surface = fSurfaces; surface && surface->window != window; surface = surface->next)
		;
	if (surface) {
		result = surface->width ? kIOReturnSuccess : kIOReturnNotReady;
		place->screenX = surface->screenX;
		place->screenY = surface->screenY;
		place->width = surface->width;
		place->height = surface->height;
		if (surface->backing && surface->backingTask == task) {
			place->backing = surface->backing;
			place->backingPitch = surface->backingPitch;
			place->backingStale = surface->backingStale;
		}
		place->count = surface->visibleCount;
		for (i = 0; place->count <= kAccelPlaceRects && i < place->count; i++) {
			place->rects[i].x = surface->visible[i].x;
			place->rects[i].y = surface->visible[i].y;
			place->rects[i].width = surface->visible[i].width;
			place->rects[i].height = surface->visible[i].height;
		}
	}
	IOLockUnlock(fSurfaceLock);
	return result;
}

/* the connection */

bool org_106power_AccelSurfaceClient::initWithTask(task_t task, void *security, UInt32 type)
{
	fTask = task;
	return super::initWithTask(task, security, type);
}

bool org_106power_AccelSurfaceClient::start(IOService *provider)
{
	fAccel = OSDynamicCast(org_106power_Accel, provider);
	fLock = IOLockAlloc();
	if (!fAccel || !fLock || !super::start(provider)) {
		fAccel = 0;
		return false;
	}
	fAccel->retain();
	return true;
}

/* fLock is held */
void org_106power_AccelSurfaceClient::dropMap()
{
	if (fMap)
		fMap->release();
	if (fMapped)
		fAccel->releaseBuffer(fMapped);
	fMap = 0;
	fMapped = 0;
}

void org_106power_AccelSurfaceClient::release()
{
	if (!fLock)
		return;
	IOLockLock(fLock);
	dropMap();
	dropBacking();
	if (fSurface)
		fAccel->closeSurface(fSurface);
	fSurface = 0;
	IOLockUnlock(fLock);
}

IOReturn org_106power_AccelSurfaceClient::clientClose()
{
	release();
	terminate();
	return kIOReturnSuccess;
}

void org_106power_AccelSurfaceClient::stop(IOService *provider)
{
	release();
	super::stop(provider);
}

void org_106power_AccelSurfaceClient::free()
{
	if (fLock)
		IOLockFree(fLock);
	if (fAccel)
		fAccel->release();
	super::free();
}

/* what IOAccelSurfaceInformation and IOAccelSurfaceReadData are in a program of 32 bits and of 64 */
struct Information32 {
	UInt32 address[4];
	UInt32 rowBytes, width, height, pixelFormat, flags;
	SInt32 colorTemperature[4];
	UInt32 typeDependent[4];
};
struct Information64 {
	UInt64 address[4];
	UInt32 rowBytes, width, height, pixelFormat, flags;
	SInt32 colorTemperature[4];
	UInt32 typeDependent[4], pad;
};
struct Read32 {
	SInt32 x, y, w, h;
	UInt32 address, rowBytes;
};
struct Read64 {
	SInt64 x, y, w, h;
	UInt64 address, rowBytes;
};

static void tell(IOExternalMethodArguments *a, UInt64 at, UInt32 pitch, UInt32 width, UInt32 height)
{
	bzero(a->structureOutput, a->structureOutputSize);
	if (a->structureOutputSize == sizeof(Information32)) {
		Information32 *info = (Information32 *)a->structureOutput;

		info->address[0] = (UInt32)at;
		info->rowBytes = pitch;
		info->width = width;
		info->height = height;
		info->pixelFormat = kIOAccelSurfaceModeColorDepth8888;
	} else {
		Information64 *info = (Information64 *)a->structureOutput;

		info->address[0] = at;
		info->rowBytes = pitch;
		info->width = width;
		info->height = height;
		info->pixelFormat = kIOAccelSurfaceModeColorDepth8888;
	}
}

/*
 * The backing. The window server draws a window's picture in its own memory, and wants the card to have it (to filter what is
 * behind a menu bar, say); a program or the window server itself may then draw into the store by the card. Which of the two is
 * newer follows from the calls, by the rules Firebrand's kext has found (FirebrandSurface.cpp of commit 8e91246, MIT):
 *   - a shape with a backing and the end of a write lock send the backing up, unless the shape's options call it stale;
 *   - a lock for the backing brings the store down, if a program has drawn there or the backing is stale;
 *   - a write lock after that brings nothing: between the two only the processor has written.
 * What the window server's OpenGL draws there the bundle itself brings down when it flushes.
 */
void org_106power_AccelSurfaceClient::dropBacking()
{
	if (!fBacking)
		return;
	fAccel->backSurface(fSurface, 0, 0, 0, false);
	fBackingMap->release();
	fBacking->complete();
	fBacking->release();
	fBetweenMap->release();
	fAccel->releaseBuffer(fBetween);
	fBacking = 0;
	fBackingMap = fBetweenMap = 0;
	fBetween = 0;
	fStale = fFetched = false;
}

/* fSurface has the shape already */
IOReturn org_106power_AccelSurfaceClient::takeBacking(UInt64 address, UInt64 pitch, UInt64 length, const IOAccelDeviceRegion *region,
	bool stale)
{
	UInt32 width = region->bounds.w, height = region->bounds.h, line;
	IOMemoryDescriptor *memory, *between;
	UInt64 bytes = pitch * height;

	if (pitch < (UInt64)width * 4 || pitch > 0x1000000 || (pitch & 3) || (address & 3) || (length && bytes > length))
		return kIOReturnBadArgument;
	if (!fBacking || fBackingAddress != address || fBackingPitch != pitch || fBackingWidth != width || fBackingHeight != height) {
		dropBacking();
		memory = IOMemoryDescriptor::withAddressRange(address, bytes, kIODirectionOutIn, fTask);
		if (!memory)
			return kIOReturnNoMemory;
		if (memory->prepare() != kIOReturnSuccess) {
			memory->release();
			return kIOReturnVMError;
		}
		fBackingMap = memory->map();
		line = (width * 4 + fAccel->layout()->pitchAlign - 1) & ~(fAccel->layout()->pitchAlign - 1);
		fBetween = fAccel->allocateBuffer(kAccelSystem, (UInt64)line * height, 0);
		between = fBetween ? fAccel->copyDescriptor(fBetween) : 0;
		fBetweenMap = between ? between->map() : 0;
		if (between)
			between->release();
		if (!fBackingMap || !fBetweenMap) {
			if (fBackingMap)
				fBackingMap->release();
			if (fBetween)
				fAccel->releaseBuffer(fBetween);
			fBackingMap = 0;
			fBetween = 0;
			memory->complete();
			memory->release();
			return kIOReturnNoMemory;
		}
		fBacking = memory;
		fBackingAddress = address;
		fBackingPitch = (UInt32)pitch;
		fBackingWidth = width;
		fBackingHeight = height;
	}
	fStale = stale;
	fAccel->backSurface(fSurface, fTask, address, (UInt32)pitch, stale);
	return stale ? kIOReturnSuccess : sync(false);
}

/* the whole picture by the card, through system memory of the kext's own: the card's words are little-endian there */
IOReturn org_106power_AccelSurfaceClient::sync(bool toBacking)
{
	UInt8 *backing, *between;
	org_106power_AccelBuffer *store;
	AccelSurfaceShape shape;
	AccelPixels pixels;
	AccelRect all;
	IOReturn result;
	UInt32 x, y, fence;

	if (toBacking && !fStale && !fAccel->surfaceDrawn(fSurface))
		return kIOReturnSuccess;
	result = fAccel->copySurface(0, fSurface, &store, &shape);
	if (result != kIOReturnSuccess)
		return result;
	if (shape.width != fBackingWidth || shape.height != fBackingHeight) {	/* a new size, whose backing is yet to come */
		fAccel->releaseBuffer(store);
		return kIOReturnSuccess;
	}
	backing = (UInt8 *)fBackingMap->getVirtualAddress();
	between = (UInt8 *)fBetweenMap->getVirtualAddress();
	pixels.address = fBetween->address;
	pixels.bytes = 4;
	pixels.pitch = (fBackingWidth * 4 + fAccel->layout()->pitchAlign - 1) & ~(fAccel->layout()->pitchAlign - 1);
	all.x = all.y = 0;
	all.width = fBackingWidth;
	all.height = fBackingHeight;
	if (toBacking) {
		result = fAccel->copy(store, &shape.pixels, fBetween, &pixels, &all, 1, 0, 0, &fence);
		if (result == kIOReturnSuccess)
			result = fAccel->wait(fence, 0xffffffff);
		for (y = 0; result == kIOReturnSuccess && y < fBackingHeight; y++)
			for (x = 0; x < fBackingWidth; x++)
				((UInt32 *)(backing + y * fBackingPitch))[x] = OSSwapLittleToHostInt32(((UInt32 *)(between + y * pixels.pitch))[x]);
	} else {
		result = fAccel->wait(fBetween->fence, 0xffffffff);
		for (y = 0; result == kIOReturnSuccess && y < fBackingHeight; y++)
			for (x = 0; x < fBackingWidth; x++)
				((UInt32 *)(between + y * pixels.pitch))[x] = OSSwapHostToLittleInt32(((UInt32 *)(backing + y * fBackingPitch))[x]);
		OSSynchronizeIO();
		if (result == kIOReturnSuccess)
			result = fAccel->copy(fBetween, &pixels, store, &shape.pixels, &all, 1, 0, 0, &fence);
	}
	fAccel->releaseBuffer(store);
	if (result == kIOReturnSuccess) {
		fFetched = toBacking;
		if (fStale) {
			fStale = false;
			fAccel->backSurface(fSurface, fTask, fBackingAddress, fBackingPitch, false);
		}
	}
	return result;
}

/* what CoreGraphics asks of a surface beside its picture; 4 and 5: may the card's copy be thrown away, 1 and (5, 0): bring it down */
IOReturn org_106power_AccelSurfaceClient::control(IOExternalMethodArguments *a)
{
	UInt32 selector = (UInt32)a->scalarInput[0];
	bool on = a->scalarInput[1] != 0;

	if (!fBacking || (selector != 1 && selector != 4 && selector != 5))
		return kIOReturnUnsupported;
	a->scalarOutput[0] = selector != 1;
	if (selector == 1 || (selector == 5 && !on && (!fFetched || fStale)))
		return sync(true);
	if (selector == 5 && on && !fAccel->surfaceDrawn(fSurface))
		return sync(false);
	return kIOReturnSuccess;
}

/*
 * The store in the program's memory, once the card is done with it. Without a backing a lock for that, for the card or for
 * either is one thing, and there is nothing to do when it ends.
 */
IOReturn org_106power_AccelSurfaceClient::lock(IOExternalMethodArguments *a, bool write)
{
	org_106power_AccelBuffer *store;
	IOMemoryDescriptor *memory;
	UInt32 kind = a->scalarInputCount ? a->scalarInput[0] & kIOAccelSurfaceLockInMask : kIOAccelSurfaceLockInBacking;
	AccelSurfaceShape shape;
	IOReturn result;
	UInt64 at;

	if (a->structureOutputSize != sizeof(Information32) && a->structureOutputSize != sizeof(Information64))
		return kIOReturnBadArgument;
	if (fBacking) {
		bool toBacking = kind == kIOAccelSurfaceLockInBacking || (write && kind != kIOAccelSurfaceLockInAccel);

		result = toBacking && !(write && fFetched && !fStale) ? sync(true) : kIOReturnSuccess;
		if (result == kIOReturnSuccess)
			tell(a, fBackingAddress, fBackingPitch, fBackingWidth, fBackingHeight);
		return result;
	}
	result = fAccel->copySurface(0, fSurface, &store, &shape);
	if (result != kIOReturnSuccess)
		return result;
	if (store == fMapped)
		fAccel->releaseBuffer(store);
	else {
		dropMap();
		fMapped = store;
		memory = fAccel->copyDescriptor(store);
		if (memory) {
			fMap = memory->createMappingInTask(fTask, 0, kIOMapAnywhere);
			memory->release();
		}
		if (!fMap) {
			dropMap();
			return kIOReturnVMError;
		}
	}
	result = fAccel->wait(fMapped->fence, 0xffffffff);
	if (result != kIOReturnSuccess)
		return result;
	at = fMap->getAddress();
	tell(a, at, shape.pixels.pitch, shape.width, shape.height);
	return kIOReturnSuccess;
}

/* a part of the surface into the program's own memory, by way of system memory the card writes */
IOReturn org_106power_AccelSurfaceClient::read(IOExternalMethodArguments *a)
{
	org_106power_AccelBuffer *store, *between;
	IOMemoryDescriptor *memory, *target = 0;
	IOMemoryMap *map = 0;
	AccelSurfaceShape shape;
	AccelPixels pixels;
	AccelRect rect;
	IOReturn result;
	SInt64 x, y, w, h;
	UInt64 address, rowBytes;
	UInt32 line, fence;

	if (a->structureInputSize == sizeof(Read32)) {
		const Read32 *r = (const Read32 *)a->structureInput;

		x = r->x, y = r->y, w = r->w, h = r->h, address = r->address, rowBytes = r->rowBytes;
	} else if (a->structureInputSize == sizeof(Read64)) {
		const Read64 *r = (const Read64 *)a->structureInput;

		x = r->x, y = r->y, w = r->w, h = r->h, address = r->address, rowBytes = r->rowBytes;
	} else
		return kIOReturnBadArgument;
	result = fAccel->copySurface(0, fSurface, &store, &shape);
	if (result != kIOReturnSuccess)
		return result;
	if (x < 0 || y < 0 || w <= 0 || h <= 0 || x > (SInt64)shape.width || y > (SInt64)shape.height ||
	    w > (SInt64)shape.width - x || h > (SInt64)shape.height - y || rowBytes < (UInt64)w * 4 || rowBytes > 0x1000000) {
		fAccel->releaseBuffer(store);
		return kIOReturnBadArgument;
	}
	pixels.bytes = 4;
	pixels.pitch = ((UInt32)w * 4 + fAccel->layout()->pitchAlign - 1) & ~(fAccel->layout()->pitchAlign - 1);
	between = fAccel->allocateBuffer(kAccelSystem, (UInt64)pixels.pitch * h, 0);
	if (!between) {
		fAccel->releaseBuffer(store);
		return kIOReturnNoMemory;
	}
	pixels.address = between->address;
	rect.x = rect.y = 0;
	rect.width = (UInt32)w;
	rect.height = (UInt32)h;
	result = fAccel->copy(store, &shape.pixels, between, &pixels, &rect, 1, (SInt32)x, (SInt32)y, &fence);
	if (result == kIOReturnSuccess)
		result = fAccel->wait(fence, 0xffffffff);
	memory = fAccel->copyDescriptor(between);
	if (result == kIOReturnSuccess) {
		map = memory ? memory->map() : 0;
		target = IOMemoryDescriptor::withAddressRange(address, rowBytes * (h - 1) + w * 4, kIODirectionIn, fTask);
		result = map && target ? target->prepare() : kIOReturnNoMemory;
	}
	if (result == kIOReturnSuccess) {
		UInt32 *words = (UInt32 *)map->getVirtualAddress(), i;

		/* the card's words are little-endian there */
		for (i = 0; i < pixels.pitch / 4 * (UInt32)h; i++)
			words[i] = OSSwapLittleToHostInt32(words[i]);
		for (line = 0; line < (UInt32)h; line++)
			if (target->writeBytes((IOByteCount)(line * rowBytes), (const UInt8 *)map->getVirtualAddress() +
			    line * pixels.pitch, (IOByteCount)w * 4) != (IOByteCount)w * 4)
				result = kIOReturnVMError;
		target->complete();
	}
	if (target)
		target->release();
	if (map)
		map->release();
	if (memory)
		memory->release();
	fAccel->releaseBuffer(between);
	fAccel->releaseBuffer(store);
	return result;
}

/* the shape, and the backing that comes with it */
IOReturn org_106power_AccelSurfaceClient::shape(IOExternalMethodArguments *a, const IOAccelDeviceRegion *region, UInt32 bytes, bool backed)
{
	IOReturn result = fAccel->shapeSurface(fSurface, region, bytes);

	if (result == kIOReturnSuccess && backed)
		result = takeBacking(a->scalarInput[2], (UInt32)a->scalarInput[3], a->scalarInputCount > 4 ? (UInt32)a->scalarInput[4] : 0,
			region, (a->scalarInput[0] & kIOAccelSurfaceShapeStaleBackingBit) != 0);
	return result;
}

IOReturn org_106power_AccelSurfaceClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
	OSObject *, void *)
{
	static const struct {
		UInt8 scalarsIn, scalarsOut;
		bool structureIn, structureOut;
	} counts[kIOAccelNumSurfaceMethods] = {
		{1, 0, false, true},	/* kIOAccelSurfaceReadLockOptions */
		{1, 0, false, false},	/* kIOAccelSurfaceReadUnlockOptions */
		{0, 1, false, false},	/* kIOAccelSurfaceGetState */
		{1, 0, false, true},	/* kIOAccelSurfaceWriteLockOptions */
		{1, 0, false, false},	/* kIOAccelSurfaceWriteUnlockOptions */
		{0, 0, true, false},	/* kIOAccelSurfaceRead */
		{4, 0, true, false},	/* kIOAccelSurfaceSetShapeBacking: options, frame buffer, backing, its line */
		{2, 0, false, false},	/* kIOAccelSurfaceSetIDMode: window, mode */
		{1, 0, true, false},	/* kIOAccelSurfaceSetScale */
		{2, 0, true, false},	/* kIOAccelSurfaceSetShape: options, frame buffer */
		{2, 0, false, false},	/* kIOAccelSurfaceFlush: frame buffers, options */
		{0, 0, false, false},	/* kIOAccelSurfaceQueryLock */
		{0, 0, false, true},	/* kIOAccelSurfaceReadLock */
		{0, 0, false, false},	/* kIOAccelSurfaceReadUnlock */
		{0, 0, false, true},	/* kIOAccelSurfaceWriteLock */
		{0, 0, false, false},	/* kIOAccelSurfaceWriteUnlock */
		{2, 1, false, false},	/* kIOAccelSurfaceControl */
		{5, 0, true, false},	/* kIOAccelSurfaceSetShapeBackingAndLength: and the backing's length */
	};
	IOReturn result = kIOReturnUnsupported;
	const void *structure = a->structureInput;
	UInt64 bytes = a->structureInputSize;
	bool backed = false;

	if (!fAccel || isInactive())
		return kIOReturnNotAttached;
	if (selector >= kIOAccelNumSurfaceMethods)
		return kIOReturnUnsupported;
	/* 10.5's IOKit.framework asks for a scalar it does not use when it reads a surface */
	if (a->scalarInputCount != counts[selector].scalarsIn || a->scalarOutputCount < counts[selector].scalarsOut ||
	    a->structureOutputDescriptor || (a->structureOutputSize != 0) != counts[selector].structureOut ||
	    (a->structureInputSize || a->structureInputDescriptor) != counts[selector].structureIn)
		return kIOReturnBadArgument;
	bzero(a->scalarOutput, a->scalarOutputCount * sizeof(*a->scalarOutput));
	IOLockLock(fLock);
	if (selector == kIOAccelSurfaceSetIDMode) {
		if (!fSurface && a->scalarInput[1] == kMode) {
			fSurface = fAccel->openSurface((SInt32)a->scalarInput[0], fTask);
			result = fSurface ? kIOReturnSuccess : kIOReturnNoMemory;
		}
		IOLockUnlock(fLock);
		return result;
	}
	if (!fSurface) {
		IOLockUnlock(fLock);
		return kIOReturnNotOpen;
	}
	switch (selector) {
	case kIOAccelSurfaceReadLockOptions:
	case kIOAccelSurfaceWriteLockOptions:
	case kIOAccelSurfaceReadLock:
	case kIOAccelSurfaceWriteLock:
		result = lock(a, selector == kIOAccelSurfaceWriteLockOptions || selector == kIOAccelSurfaceWriteLock);
		break;
	case kIOAccelSurfaceReadUnlockOptions:
	case kIOAccelSurfaceReadUnlock:
	case kIOAccelSurfaceQueryLock:
		result = kIOReturnSuccess;
		break;
	case kIOAccelSurfaceWriteUnlockOptions:
	case kIOAccelSurfaceWriteUnlock:
		result = fBacking ? sync(false) : kIOReturnSuccess;
		break;
	case kIOAccelSurfaceControl:
		result = control(a);
		break;
	case kIOAccelSurfaceGetState:
		a->scalarOutput[0] = kIOAccelSurfaceStateIdleBit;
		result = kIOReturnSuccess;
		break;
	case kIOAccelSurfaceRead:
		result = a->structureInputDescriptor ? kIOReturnBadArgument : read(a);
		break;
	case kIOAccelSurfaceSetShapeBacking:
	case kIOAccelSurfaceSetShapeBackingAndLength:
		backed = a->scalarInput[2] != 0;	/* without one it is a shape */
		if (backed && fSurface->window == kScreenSurface)
			break;
	case kIOAccelSurfaceSetShape:
		if (a->scalarInput[1])
			break;		/* there is one frame buffer */
		if (a->structureInputDescriptor) {
			IOBufferMemoryDescriptor *copy;

			/* more than a page: into memory the program cannot change while it is looked at */
			bytes = a->structureInputDescriptor->getLength();
			result = kIOReturnBadArgument;
			if (bytes > sizeof(IOAccelDeviceRegion) + kMaxVisible * sizeof(IOAccelBounds))
				break;
			result = kIOReturnNoMemory;
			copy = IOBufferMemoryDescriptor::withCapacity((vm_size_t)bytes, kIODirectionInOut);
			if (!copy)
				break;
			structure = copy->getBytesNoCopy();
			result = a->structureInputDescriptor->prepare();
			if (result == kIOReturnSuccess) {
				if (a->structureInputDescriptor->readBytes(0, (void *)structure, (IOByteCount)bytes) != bytes)
					result = kIOReturnVMError;
				a->structureInputDescriptor->complete();
			}
			if (result == kIOReturnSuccess)
				result = shape(a, (const IOAccelDeviceRegion *)structure, (UInt32)bytes, backed);
			copy->release();
		} else
			result = shape(a, (const IOAccelDeviceRegion *)structure, (UInt32)bytes, backed);
		break;
	case kIOAccelSurfaceFlush:
		result = fBacking ? sync(true) : a->scalarInput[0] & 1 ? fAccel->flushSurface(fSurface) : kIOReturnSuccess;
		break;
	}
	IOLockUnlock(fLock);
	return result;
}
