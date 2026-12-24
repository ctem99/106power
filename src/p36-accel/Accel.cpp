/*
 * The accelerator (Accel.h).
 *
 * After Firebrand's FirebrandAccel.cpp and FirebrandAccel2D.cpp (https://github.com/jbettcher-wg/firebrand, commit
 * 8e912467f523; Copyright (c) 2026 Jordan Bettcher, MIT).
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef __LP64__
#include <IOKit/IOSubMemoryDescriptor.h>
#endif

#include "Accel.h"
#include "AccelClient.h"
#include "AccelSurface.h"

#define super IOAccelerator
OSDefineMetaClassAndStructors(org_106power_Accel, IOAccelerator)
OSDefineMetaClassAndStructors(org_106power_AccelBuffer, OSObject)

#define LOG(format, args...) IOLog("%s: " format "\n", getName(), ## args)

bool org_106power_Accel::start(IOService *provider)
{
	OSString *name = OSDynamicCast(OSString, getProperty("AccelChipClass"));
	OSNumber *reserve = OSDynamicCast(OSNumber, getProperty("DisplayMegabytes"));
	OSDictionary *match;
	OSObject *chip;
	const AccelLayout *l;
	UInt64 size;

	fCard = OSDynamicCast(IOPCIDevice, provider);
	if (!fCard || !super::start(provider))
		return false;
	fLock = IOLockAlloc();
	fScreenLock = IOLockAlloc();
	fSurfaceLock = IOLockAlloc();
	chip = name ? OSMetaClass::allocClassWithName(name) : 0;
	fChip = OSDynamicCast(org_106power_AccelChip, chip);
	if (!fChip) {
		if (chip)
			chip->release();
		LOG("no class for this card");
		goto fail;
	}
	if (!fLock || !fScreenLock || !fSurfaceLock || !fChip->init() || !fChip->setUp(fCard, this))
		goto fail;
	fChipStarted = true;
	if (!fChip->start()) {
		LOG("the card does not answer, it stays without acceleration");
		goto fail;
	}
	l = fChip->layout();
	fReserved = (UInt64)(reserve ? reserve->unsigned32BitValue() : 32) << 20;
	size = l->videoSize > fReserved ? l->videoSize - fReserved : 0;
	/* the window's first pages are the chip's own */
	if (!fVideo.setUp(fReserved, size) || !fSystem.setUp(0x100000, l->tableSize - 0x100000))
		goto fail;
	fWindow = fChip->processorWindow(4);
	fSlotBuffer = allocateLocked(kAccelSystem, kSlots * kSlotBytes, kAccelPageBytes);
	fScratch = allocateLocked(kAccelVideo, 0x100000, kAccelPageBytes);
	if (!fSlotBuffer || !fScratch || !fSlotBuffer->memory->bytes() || !checkEngine()) {
		LOG("the 2D engine's check failed, it stays without acceleration");
		goto fail;
	}
	setProperty("AccelChip", fChip->name());
	setProperty("AccelFenceAtStart", fChip->completed(), 32);
	setProperty("AccelRefusedStreams", 0ULL, 32);

	match = serviceMatching("IOFramebuffer");
	if (match) {
#ifdef __LP64__
		fDisplayNotifier = addMatchingNotification(gIOPublishNotification, match, &org_106power_Accel::displayMatched, this);
		match->release();
#else
		fDisplayNotifier = addNotification(gIOPublishNotification, match, &org_106power_Accel::displayFound, this);
#endif
	}
	registerService();
	return true;

fail:
	stop(provider);
	return false;
}

void org_106power_Accel::stop(IOService *provider)
{
	fStopping = true;
	if (fDisplayNotifier)
		fDisplayNotifier->remove();
	if (fModeNotifier)
		fModeNotifier->remove();
	fDisplayNotifier = fModeNotifier = 0;
	if (fFramebuffer) {
		announce(false);
		fFramebuffer->release();
	}
	fFramebuffer = 0;
	if (fChipStarted) {
		(void)wait(fChip->emitted(), kUntilHung);
		/* from here on the card reads and writes no system memory, so also what it hung on can go */
		fChip->stop();
		fChipStarted = false;
	}
	if (fLock) {
		IOLockLock(fLock);
		while (fWaiting) {
			org_106power_AccelBuffer *buffer = fWaiting;

			fWaiting = buffer->next;
			destroy(buffer);
		}
		if (fSlotBuffer)
			destroy(fSlotBuffer);
		if (fScratch)
			destroy(fScratch);
		fSlotBuffer = fScratch = 0;
		IOLockUnlock(fLock);
	}
	super::stop(provider);
}

void org_106power_Accel::free()
{
	fVideo.tearDown();
	fSystem.tearDown();
	if (fChip)
		fChip->release();
	if (fLock)
		IOLockFree(fLock);
	if (fScreenLock)
		IOLockFree(fScreenLock);
	if (fSurfaceLock)
		IOLockFree(fSurfaceLock);
	super::free();
}

IOReturn org_106power_Accel::newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client)
{
	IOUserClient *made = 0;

	if (type == kAccelClientType)
		made = new org_106power_AccelClient;
	else if (type == kIOAccelSurfaceClientType)
		made = new org_106power_AccelSurfaceClient;
	else
		return kIOReturnUnsupported;
	if (!made)
		return kIOReturnNoMemory;
	if (!made->initWithTask(task, security, type)) {
		made->release();
		return kIOReturnNoMemory;
	}
	if (!made->attach(this)) {
		made->release();
		return kIOReturnUnsupported;
	}
	if (!made->start(this)) {
		made->detach(this);
		made->release();
		return kIOReturnUnsupported;
	}
	*client = made;
	return kIOReturnSuccess;
}

/* the display */

bool org_106power_Accel::displayFound(void *target, void *, IOService *service)
{
	org_106power_Accel *me = (org_106power_Accel *)target;
	IOFramebuffer *framebuffer = OSDynamicCast(IOFramebuffer, service);

	/* the frame buffer driver of this card has the same provider, whichever driver it is */
	if (!framebuffer || me->fFramebuffer || me->fStopping || framebuffer->getProvider() != me->fCard)
		return true;
	framebuffer->retain();
	me->fFramebuffer = framebuffer;
	me->announce(true);
	/* first told of changes, then read: the window server may be opening the display now */
	me->fModeNotifier = framebuffer->addFramebufferNotification(&org_106power_Accel::displayChanged, me, 0);
	me->readScreen();
	return true;
}

/*
 * The frame buffer names the 2D plug-in for the window server. IOAccelTypes, by which programs find an accelerator with surfaces
 * and OpenGL, is set only when the personality says so (AnnounceOpenGL): with it the window server looks for an OpenGL driver.
 */
void org_106power_Accel::announce(bool present)
{
	static const char *const names[] = { kIOCFPlugInTypesKey, kIOAccelTypesKey, kIOAccelIndexKey, kIOAccelRevisionKey };
	OSObject *plugIn = getProperty(kIOCFPlugInTypesKey);
	char path[512];
	int length = sizeof(path);
	UInt32 i;

	if (!present) {
		for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
			fFramebuffer->removeProperty(names[i]);
		return;
	}
	if (plugIn)
		fFramebuffer->setProperty(kIOCFPlugInTypesKey, plugIn);
	if (getProperty("AnnounceOpenGL") == kOSBooleanTrue && getPath(path, &length, gIOServicePlane)) {
		setProperty("AccelCaps", 3ULL, 32);	/* what the window server may do by OpenGL: 1 compose, 2 draw windows */
		fFramebuffer->setProperty(kIOAccelTypesKey, path);
		fFramebuffer->setProperty(kIOAccelIndexKey, 0ULL, 32);
		fFramebuffer->setProperty(kIOAccelRevisionKey, (unsigned long long)kCurrentGraphicsInterfaceRevision, 32);
	}
}

IOReturn org_106power_Accel::displayChanged(OSObject *self, void *, IOFramebuffer *, IOIndex event, void *)
{
	org_106power_Accel *me = OSDynamicCast(org_106power_Accel, self);

	if (me && event == kIOFBNotifyDisplayModeDidChange)
		me->readScreen();
	return kIOReturnSuccess;
}

void org_106power_Accel::readScreen()
{
	IODeviceMemory *memory = fCard->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0), *range;
	IOPixelInformation info;
	IODisplayModeID mode;
	IOIndex depth;
	AccelPixels pixels;

	bzero(&pixels, sizeof(pixels));
	bzero(&info, sizeof(info));
	range = fFramebuffer->getApertureRange(kIOFBSystemAperture);
	if (range && memory && fFramebuffer->getCurrentDisplayMode(&mode, &depth) == kIOReturnSuccess &&
	    fFramebuffer->getPixelInformation(mode, depth, kIOFBSystemAperture, &info) == kIOReturnSuccess &&
	    range->getPhysicalAddress() >= memory->getPhysicalAddress()) {
		UInt64 at = range->getPhysicalAddress() - memory->getPhysicalAddress();

		/* a second aperture shows the same memory again */
		at %= layout()->windowSize;
		if (at + (UInt64)info.bytesPerRow * info.activeHeight <= fReserved) {
			pixels.address = layout()->videoBase + at;
			pixels.pitch = info.bytesPerRow;
			pixels.bytes = info.bitsPerPixel / 8;
		}
	}
	if (range)
		range->release();
	IOLockLock(fScreenLock);
	fScreen = pixels;
	fScreenWidth = pixels.pitch ? info.activeWidth : 0;
	fScreenHeight = pixels.pitch ? info.activeHeight : 0;
	IOLockUnlock(fScreenLock);
	if (pixels.pitch) {
		IOLockLock(fLock);
		fWindow = fChip->processorWindow(pixels.bytes);
		IOLockUnlock(fLock);
		LOG("the display is %s: %lux%lu, %lu bytes a pixel, %lu a line, at %08lx", fFramebuffer->getName(),
			(unsigned long)info.activeWidth, (unsigned long)info.activeHeight, (unsigned long)pixels.bytes,
			(unsigned long)pixels.pitch, (unsigned long)pixels.address);
	}
}

bool org_106power_Accel::screen(AccelPixels *pixels, UInt32 *width, UInt32 *height)
{
	/* a display that had no mode yet when it was found */
	if (!fScreenWidth && fFramebuffer && !fStopping)
		readScreen();
	IOLockLock(fScreenLock);
	*pixels = fScreen;
	*width = fScreenWidth;
	*height = fScreenHeight;
	IOLockUnlock(fScreenLock);
	return *width != 0;
}

IOReturn org_106power_Accel::copyScreen(org_106power_AccelBuffer **store, AccelSurfaceShape *shape)
{
	org_106power_AccelBuffer *buffer;

	bzero(shape, sizeof(*shape));
	if (!screen(&shape->pixels, &shape->width, &shape->height))
		return kIOReturnNotReady;
	/* buffers start with a page */
	if (shape->pixels.address & (kAccelPageBytes - 1))
		return kIOReturnNotAligned;
	buffer = new org_106power_AccelBuffer;
	if (!buffer || !buffer->init()) {
		if (buffer)
			buffer->release();
		return kIOReturnNoMemory;
	}
	buffer->domain = kAccelVideo;
	buffer->address = shape->pixels.address;
	buffer->offset = buffer->address - layout()->videoBase;
	buffer->size = ((UInt64)shape->pixels.pitch * shape->height + kAccelPageBytes - 1) & ~(UInt64)(kAccelPageBytes - 1);
	buffer->fence = fChip->completed();
	buffer->owners = 1;
	buffer->lent = true;
	*store = buffer;
	return kIOReturnSuccess;
}

/* buffers */

org_106power_AccelBuffer *org_106power_Accel::allocateLocked(UInt32 domain, UInt64 size, UInt64 align)
{
	const AccelLayout *l = fChip->layout();
	org_106power_AccelBuffer *buffer;
	AccelHeap *heap = domain == kAccelVideo ? &fVideo : &fSystem;
	UInt32 page;

	if ((domain != kAccelVideo && domain != kAccelSystem) || !size || size > (domain == kAccelVideo ? l->videoSize : l->tableSize) || (align & (align - 1)))
		return 0;
	if (align < kAccelPageBytes)
		align = kAccelPageBytes;
	size = (size + kAccelPageBytes - 1) & ~(UInt64)(kAccelPageBytes - 1);
	buffer = new org_106power_AccelBuffer;
	if (!buffer)
		return 0;
	if (!buffer->init()) {
		buffer->release();
		return 0;
	}
	reap();
	if (!heap->allocate(size, align, &buffer->offset)) {
		UInt32 last;

		/* what waits for the card may be what is missing */
		if (!fWaiting || finishLocked(&last) != kIOReturnSuccess || wait(last, kUntilHung) != kIOReturnSuccess) {
			buffer->release();
			return 0;
		}
		reap();
		if (!heap->allocate(size, align, &buffer->offset)) {
			buffer->release();
			return 0;
		}
	}
	buffer->domain = domain;
	buffer->size = size;
	buffer->fence = fChip->completed();
	buffer->owners = 1;
	buffer->lent = false;
	if (domain == kAccelVideo) {
		buffer->address = l->videoBase + buffer->offset;
		return buffer;
	}
	buffer->address = l->tableBase + buffer->offset;
	/* the first one is this driver's own, which it writes itself */
	buffer->memory = fSlotBuffer ? org_106power_AccelMemory::forSharing(fChip->bus(), size) :
		org_106power_AccelMemory::withCapacity(fChip->bus(), size, false);
	if (!buffer->memory) {
		heap->release(buffer->offset);
		buffer->release();
		return 0;
	}
	for (page = 0; page < buffer->memory->pages(); page++)
		fChip->setTable((UInt32)(buffer->offset / kAccelPageBytes) + page, buffer->memory->busOfPage(page));
	fChip->flushTable();
	return buffer;
}

void org_106power_Accel::destroy(org_106power_AccelBuffer *buffer)
{
	UInt32 page;

	if (buffer->domain == kAccelSystem) {
		if (fChipStarted) {
			for (page = 0; page < buffer->memory->pages(); page++)
				fChip->setTable((UInt32)(buffer->offset / kAccelPageBytes) + page, 0);
			fChip->flushTable();
		}
		fSystem.release(buffer->offset);
		buffer->memory->release();
	} else if (!buffer->lent)
		fVideo.release(buffer->offset);
	buffer->release();
}

void org_106power_Accel::reap()
{
	org_106power_AccelBuffer **link = &fWaiting, *buffer;

	if (fHung)
		return;
	while ((buffer = *link) != 0) {
		if (passed(buffer->fence)) {
			*link = buffer->next;
			destroy(buffer);
		} else
			link = &buffer->next;
	}
}

void org_106power_Accel::releaseLocked(org_106power_AccelBuffer *buffer)
{
	if (--buffer->owners)
		return;
	if (passed(buffer->fence) || !fChipStarted) {
		destroy(buffer);
		return;
	}
	buffer->next = fWaiting;
	fWaiting = buffer;
}

org_106power_AccelBuffer *org_106power_Accel::allocateBuffer(UInt32 domain, UInt64 size, UInt64 align)
{
	org_106power_AccelBuffer *buffer = 0;

	IOLockLock(fLock);
	if (!fHung && !fStopping)
		buffer = allocateLocked(domain, size, align);
	IOLockUnlock(fLock);
	return buffer;
}

void org_106power_Accel::retainBuffer(org_106power_AccelBuffer *buffer)
{
	IOLockLock(fLock);
	buffer->owners++;
	IOLockUnlock(fLock);
}

void org_106power_Accel::releaseBuffer(org_106power_AccelBuffer *buffer)
{
	IOLockLock(fLock);
	releaseLocked(buffer);
	IOLockUnlock(fLock);
}

IOMemoryDescriptor *org_106power_Accel::copyDescriptor(org_106power_AccelBuffer *buffer)
{
	IODeviceMemory *memory = fCard->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);

	if (buffer->domain == kAccelSystem) {
		buffer->memory->descriptor()->retain();
		return buffer->memory->descriptor();
	}
	if (!memory || buffer->offset + buffer->size > layout()->windowSize ||
	    fWindow + buffer->offset + buffer->size > memory->getLength())
		return 0;
#ifdef __LP64__
	return IOSubMemoryDescriptor::withSubRange(memory, fWindow + buffer->offset, buffer->size, kIODirectionInOut);
#else
	return IOMemoryDescriptor::withSubRange(memory, fWindow + buffer->offset, buffer->size, kIODirectionInOut);
#endif
}

void org_106power_Accel::available(UInt64 *video, UInt64 *system)
{
	UInt64 largest;

	IOLockLock(fLock);
	reap();
	*video = fVideo.available(&largest);
	*system = fSystem.available(&largest);
	IOLockUnlock(fLock);
}

/* fences */

IOReturn org_106power_Accel::finishLocked(UInt32 *fence)
{
	IOReturn result = fChip->finish(fence);

	if (result == kIOReturnNotResponding && !fHung) {
		fHung = true;
		LOG("the card hangs, nothing more is given to it");
	}
	return result;
}

IOReturn org_106power_Accel::wait(UInt32 fence, UInt32 milliseconds)
{
	UInt32 tries, last = fChip->completed(), still = 0;
	UInt64 start, now, spent;

	if ((SInt32)(fence - fChip->emitted()) > 0)
		return kIOReturnBadArgument;
	for (tries = 0; tries < 50; tries++) {
		if (passed(fence))
			return kIOReturnSuccess;
		IODelay(2);
	}
	clock_get_uptime(&start);
	for (;;) {
		UInt32 newest = fChip->completed();

		if (passed(fence))
			return kIOReturnSuccess;
		if (fHung)
			return kIOReturnNotResponding;
		clock_get_uptime(&now);
		absolutetime_to_nanoseconds(now - start, &spent);
		spent /= 1000000;
		if (newest != last) {
			last = newest;
			still = 0;
		} else if (++still > kHungLooks) {
			fHung = true;
			LOG("the card hangs: fence %lu asked for, %lu came back", (unsigned long)fence, (unsigned long)newest);
			return kIOReturnNotResponding;
		}
		if (spent >= milliseconds)
			return kIOReturnTimeout;
		IOSleep(1);
	}
}

/* 2D */

IOReturn org_106power_Accel::fill(org_106power_AccelBuffer *to, const AccelPixels *toPixels, const AccelRect *rects, UInt32 count,
	UInt32 value, UInt32 *fence)
{
	IOReturn result = kIOReturnSuccess;
	UInt32 i;

	IOLockLock(fLock);
	if (fHung || fStopping)
		result = kIOReturnNotResponding;
	for (i = 0; i < count && result == kIOReturnSuccess; i++)
		if (rects[i].width && rects[i].height)
			result = fChip->fill(toPixels, &rects[i], value);
	/* also after an error: what was put before it runs, and the buffers are its */
	if (!fHung && !fStopping) {
		IOReturn ended = finishLocked(fence);

		if (ended != kIOReturnSuccess)
			result = ended;
		if (to)
			to->fence = fChip->emitted();
	}
	IOLockUnlock(fLock);
	return result;
}

/* one rectangle, whether or not it overlaps where it comes from */
IOReturn org_106power_Accel::copyOne(const AccelPixels *from, const AccelPixels *to, SInt32 fromX, SInt32 fromY, const AccelRect *rect)
{
	const AccelLayout *l = fChip->layout();
	UInt64 fromStart, fromEnd, toStart, toEnd;
	AccelPixels scratch;
	UInt32 lines, done;
	bool up;

	if (fromX < 0 || fromY < 0)
		return kIOReturnBadArgument;
	fromStart = from->address + (UInt64)from->pitch * fromY;
	fromEnd = fromStart + (UInt64)from->pitch * rect->height;
	toStart = to->address + (UInt64)to->pitch * rect->y;
	toEnd = toStart + (UInt64)to->pitch * rect->height;
	if (fromEnd <= toStart || toEnd <= fromStart ||
	    (from->address == to->address && from->pitch == to->pitch &&
	     ((UInt32)fromX + rect->width <= rect->x || rect->x + rect->width <= (UInt32)fromX)))
		return fChip->copy(from, to, fromX, fromY, rect);
	/*
	 * Through a place of its own, in bands, from the side the picture moves to: the engine's order of work inside a
	 * rectangle is not relied upon.
	 */
	if (from->pitch != to->pitch)
		return kIOReturnUnsupported;
	scratch.address = fScratch->address;
	scratch.bytes = to->bytes;
	scratch.pitch = (rect->width * to->bytes + l->pitchAlign - 1) & ~(l->pitchAlign - 1);
	lines = (UInt32)fScratch->size / scratch.pitch;
	up = toStart <= fromStart;
	for (done = 0; done < rect->height; ) {
		UInt32 now = rect->height - done < lines ? rect->height - done : lines;
		UInt32 line = up ? done : rect->height - done - now;
		AccelRect there, here;
		IOReturn result;

		there.x = 0;
		there.y = 0;
		there.width = here.width = rect->width;
		there.height = here.height = now;
		here.x = rect->x;
		here.y = rect->y + line;
		result = fChip->copy(from, &scratch, fromX, fromY + line, &there);
		if (result == kIOReturnSuccess)
			result = fChip->copy(&scratch, to, 0, 0, &here);
		if (result != kIOReturnSuccess)
			return result;
		done += now;
	}
	return kIOReturnSuccess;
}

/* All that is moved goes to a place of its own first, so that the order of the rectangles does not matter. */
IOReturn org_106power_Accel::copyRegion(const AccelPixels *from, const AccelPixels *to, const AccelRect *rects, UInt32 count,
	SInt32 moveX, SInt32 moveY)
{
	const AccelLayout *l = fChip->layout();
	UInt32 left = 0xffffffff, top = 0xffffffff, right = 0, bottom = 0, i;
	org_106power_AccelBuffer *place;
	IOReturn result = kIOReturnSuccess;
	AccelPixels between;
	AccelRect there;

	for (i = 0; i < count; i++) {
		if (!rects[i].width || !rects[i].height)
			continue;
		if (rects[i].x < left)
			left = rects[i].x;
		if (rects[i].y < top)
			top = rects[i].y;
		if (rects[i].x + rects[i].width > right)
			right = rects[i].x + rects[i].width;
		if (rects[i].y + rects[i].height > bottom)
			bottom = rects[i].y + rects[i].height;
	}
	if (right <= left)
		return kIOReturnSuccess;
	between.bytes = to->bytes;
	between.pitch = ((right - left) * to->bytes + l->pitchAlign - 1) & ~(l->pitchAlign - 1);
	place = allocateLocked(kAccelVideo, (UInt64)between.pitch * (bottom - top), kAccelPageBytes);
	if (!place)
		return kIOReturnNoMemory;
	between.address = place->address;
	for (i = 0; i < count && result == kIOReturnSuccess; i++) {
		there = rects[i];
		there.x -= left;
		there.y -= top;
		if (there.width && there.height)
			result = fChip->copy(from, &between, rects[i].x + moveX, rects[i].y + moveY, &there);
	}
	for (i = 0; i < count && result == kIOReturnSuccess; i++)
		if (rects[i].width && rects[i].height)
			result = fChip->copy(&between, to, rects[i].x - left, rects[i].y - top, &rects[i]);
	/* the next fence is the one that ends this */
	place->fence = fChip->emitted() + 1;
	releaseLocked(place);
	return result;
}

IOReturn org_106power_Accel::copy(org_106power_AccelBuffer *from, const AccelPixels *fromPixels, org_106power_AccelBuffer *to,
	const AccelPixels *toPixels, const AccelRect *rects, UInt32 count, SInt32 moveX, SInt32 moveY, UInt32 *fence)
{
	IOReturn result = kIOReturnSuccess;
	UInt32 i;

	IOLockLock(fLock);
	if (fHung || fStopping)
		result = kIOReturnNotResponding;
	else if (count > 1 && from == to)
		result = copyRegion(fromPixels, toPixels, rects, count, moveX, moveY);
	for (i = 0; i < count && (count == 1 || from != to) && result == kIOReturnSuccess; i++)
		if (rects[i].width && rects[i].height)
			result = copyOne(fromPixels, toPixels, (SInt32)rects[i].x + moveX, (SInt32)rects[i].y + moveY, &rects[i]);
	if (!fHung && !fStopping) {
		IOReturn ended = finishLocked(fence);

		if (ended != kIOReturnSuccess)
			result = ended;
		if (from)
			from->fence = fChip->emitted();
		if (to)
			to->fence = fChip->emitted();
	}
	IOLockUnlock(fLock);
	return result;
}

/* commands */

IOReturn org_106power_Accel::submit(UInt32 *words, UInt32 count, org_106power_AccelBuffer **buffers, UInt32 bufferCount, UInt32 *fence,
	UInt32 *where, const char **why)
{
	AccelRange *ranges = 0;
	IOReturn result;
	UInt32 i, slot;

	*where = 0;
	*why = 0;
	if (!count || count > kSlotWords)
		return kIOReturnBadArgument;
	if (bufferCount) {
		ranges = (AccelRange *)IOMalloc(bufferCount * sizeof(*ranges));
		if (!ranges)
			return kIOReturnNoMemory;
		for (i = 0; i < bufferCount; i++) {
			ranges[i].address = buffers[i]->address;
			ranges[i].size = buffers[i]->size;
		}
	}
	result = fChip->checkCommands(words, count, ranges, bufferCount, where, why);
	if (ranges)
		IOFree(ranges, bufferCount * sizeof(*ranges));
	if (result != kIOReturnSuccess) {
		IOLockLock(fLock);
		i = ++fRefused;
		IOLockUnlock(fLock);
		setProperty("AccelRefusedStreams", i, 32);
		if (i <= 8)
			LOG("a stream of %lu words was refused at word %lu: %s", (unsigned long)count, (unsigned long)*where, *why ? *why : "?");
		return result;
	}

	IOLockLock(fLock);
	slot = fSlot;
	if (fHung || fStopping)
		result = kIOReturnNotResponding;
	else
		result = wait(fSlotFence[slot], kUntilHung);
	if (result == kIOReturnSuccess) {
		bcopy(words, (UInt8 *)fSlotBuffer->memory->bytes() + slot * kSlotBytes, count * 4);
		OSSynchronizeIO();
		result = fChip->execute(fSlotBuffer->address + slot * kSlotBytes, count);
		if (result == kIOReturnSuccess)
			result = finishLocked(fence);
		fSlotFence[slot] = fChip->emitted();
		fSlot = (slot + 1) % kSlots;
		for (i = 0; i < bufferCount; i++)
			buffers[i]->fence = fChip->emitted();
	}
	IOLockUnlock(fLock);
	return result;
}

/*
 * The engine's proof at start, away from the screen: a fill, a copy in video memory with overlap, a copy to system memory, each
 * read back by the processor. System memory holds the card's words with the least significant byte first.
 */
bool org_106power_Accel::checkEngine()
{
	enum { kWidth = 64, kLines = 32, kPitch = kWidth * 4 };
	org_106power_AccelBuffer *video = allocateLocked(kAccelVideo, kPitch * kLines * 2, 0), *own = fSlotBuffer;
	IOMemoryDescriptor *descriptor = video ? copyDescriptor(video) : 0;
	IOMemoryMap *map = descriptor ? descriptor->map(kIOMapInhibitCache) : 0;
	volatile UInt32 *seen = map ? (volatile UInt32 *)map->getVirtualAddress() : 0;
	volatile UInt32 *system = (volatile UInt32 *)own->memory->bytes();
	AccelPixels pixels, out;
	AccelRect rect;
	UInt32 fence, x, y, wrong = 0, first = 0, firstValue = 0;
	IOReturn result = kIOReturnNoMemory;

	if (seen) {
		pixels.address = video->address;
		out.address = own->address;
		pixels.pitch = out.pitch = kPitch;
		pixels.bytes = out.bytes = 4;
		for (y = 0; y < kLines; y++)
			for (x = 0; x < kWidth; x++)
				seen[y * kWidth + x] = y << 16 | x;
		OSSynchronizeIO();
		(void)seen[0];
		/* a corner filled, then all but the last columns and lines moved right and down by 3 and 5, then all to system memory */
		rect.x = 2, rect.y = 1, rect.width = 7, rect.height = 4;
		result = fChip->fill(&pixels, &rect, 0x12345678);
		rect.x = 3, rect.y = 5, rect.width = kWidth - 3, rect.height = kLines - 5;
		if (result == kIOReturnSuccess)
			result = copyOne(&pixels, &pixels, 0, 0, &rect);
		rect.x = rect.y = 0, rect.width = kWidth, rect.height = kLines;
		if (result == kIOReturnSuccess)
			result = fChip->copy(&pixels, &out, 0, 0, &rect);
		if (result == kIOReturnSuccess)
			result = finishLocked(&fence);
		if (result == kIOReturnSuccess)
			result = wait(fence, kUntilHung);
		video->fence = fChip->emitted();
	}
	if (result == kIOReturnSuccess)
		for (y = 0; y < kLines; y++)
			for (x = 0; x < kWidth; x++) {
				bool moved = x >= 3 && y >= 5;
				UInt32 ox = moved ? x - 3 : x, oy = moved ? y - 5 : y;
				UInt32 good = ox >= 2 && ox < 9 && oy >= 1 && oy < 5 ? 0x12345678 : oy << 16 | ox;

				if (seen[y * kWidth + x] != good || OSSwapLittleToHostInt32(system[y * kWidth + x]) != good) {
					if (!wrong++) {
						first = y << 16 | x;
						firstValue = seen[y * kWidth + x] != good ? seen[y * kWidth + x] : system[y * kWidth + x];
					}
				}
			}
	if (result != kIOReturnSuccess || wrong)
		LOG("engine check: result %08lx, %lu pixels wrong, the first at %08lx: %08lx", (unsigned long)result, (unsigned long)wrong,
			(unsigned long)first, (unsigned long)firstValue);
	else
		LOG("engine check: fill, copy and copy to system memory are right");
	setProperty("AccelEngineCheck", result == kIOReturnSuccess && !wrong ? "right" : "wrong");
	if (map)
		map->release();
	if (descriptor)
		descriptor->release();
	if (video)
		releaseLocked(video);
	return result == kIOReturnSuccess && !wrong;
}
