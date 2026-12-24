/*
 * A program's connection to the accelerator (AccelClient.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "AccelClient.h"

#define super IOUserClient
OSDefineMetaClassAndStructors(org_106power_AccelClient, IOUserClient)

bool org_106power_AccelClient::initWithTask(task_t task, void *security, UInt32 type)
{
	fTask = task;
	return super::initWithTask(task, security, type);
}

bool org_106power_AccelClient::start(IOService *provider)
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

void org_106power_AccelClient::releaseAll()
{
	UInt32 i;

	if (!fLock)
		return;
	IOLockLock(fLock);
	for (i = 0; i < fCount; i++) {
		if (fEntries[i].map)
			fEntries[i].map->release();
		if (fEntries[i].buffer)
			fAccel->releaseBuffer(fEntries[i].buffer);
	}
	if (fEntries)
		IOFree(fEntries, fCount * sizeof(*fEntries));
	fEntries = 0;
	fCount = 0;
	IOLockUnlock(fLock);
}

/* also when the program ends without closing (clientDied calls it) */
IOReturn org_106power_AccelClient::clientClose()
{
	releaseAll();
	terminate();
	return kIOReturnSuccess;
}

void org_106power_AccelClient::stop(IOService *provider)
{
	releaseAll();
	super::stop(provider);
}

void org_106power_AccelClient::free()
{
	if (fLock)
		IOLockFree(fLock);
	if (fAccel)
		fAccel->release();
	super::free();
}

IOReturn org_106power_AccelClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
	OSObject *, void *)
{
	static const struct {
		UInt8 scalarsIn, scalarsOut;
		bool structureIn;
		UInt32 structureOut;
	} counts[kAccelSelectors] = {
		{0, 0, false, sizeof(AccelUserInfo)},	/* kAccelGetInfo */
		{3, 3, false, 0},			/* kAccelAllocate */
		{1, 0, false, 0},			/* kAccelFree */
		{1, 2, false, 0},			/* kAccelMap */
		{0, 1, true, 0},			/* kAccelSubmit */
		{2, 1, false, 0},			/* kAccelWait */
		{1, 2, false, 0},			/* kAccelBusy */
		{0, 1, false, 64},			/* kAccelRefusal */
		{0, 1, true, 0},			/* kAccelFill */
		{0, 1, true, 0},			/* kAccelCopy */
		{1, 0, false, sizeof(AccelUserSurface)},	/* kAccelSurfaceBuffer */
		{0, 0, false, sizeof(AccelUserSurface)},	/* kAccelScreenBuffer */
		{1, 0, false, sizeof(AccelUserPlace)},		/* kAccelSurfacePlace */
	};

	if (!fAccel || isInactive())
		return kIOReturnNotAttached;
	if (selector >= kAccelSelectors)
		return kIOReturnUnsupported;
	if (a->scalarInputCount != counts[selector].scalarsIn || a->scalarOutputCount != counts[selector].scalarsOut ||
	    a->structureOutputSize != counts[selector].structureOut || a->structureOutputDescriptor ||
	    (a->structureInputSize || a->structureInputDescriptor) != counts[selector].structureIn)
		return kIOReturnBadArgument;
	switch (selector) {
	case kAccelGetInfo: return getInfo(a);
	case kAccelAllocate: return allocate(a);
	case kAccelFree: return release(a);
	case kAccelMap: return map(a);
	case kAccelSubmit: return submit(a);
	case kAccelWait: return wait(a);
	case kAccelBusy: return busy(a);
	case kAccelRefusal: return refusal(a);
	case kAccelFill: return fill(a);
	case kAccelCopy: return copy(a);
	case kAccelSurfaceBuffer: return surfaceBuffer(a);
	case kAccelScreenBuffer: return screenBuffer(a);
	case kAccelSurfacePlace: return surfacePlace(a);
	}
	return kIOReturnUnsupported;
}

/* handles */

/* fLock is held; 0 when there is no room */
UInt32 org_106power_AccelClient::add(org_106power_AccelBuffer *buffer)
{
	UInt32 i, more;
	Entry *entries;

	for (i = 0; i < fCount && fEntries[i].buffer; i++)
		;
	if (i == fCount) {
		if (fCount >= kMaxHandles)
			return 0;
		more = fCount ? fCount * 2 : 64;
		entries = (Entry *)IOMalloc(more * sizeof(*entries));
		if (!entries)
			return 0;
		bzero(entries, more * sizeof(*entries));
		if (fEntries) {
			bcopy(fEntries, entries, fCount * sizeof(*entries));
			IOFree(fEntries, fCount * sizeof(*entries));
		}
		fEntries = entries;
		fCount = more;
	}
	fEntries[i].buffer = buffer;
	return i + 1;
}

org_106power_AccelClient::Entry *org_106power_AccelClient::find(UInt32 handle)
{
	return handle && handle <= fCount && fEntries[handle - 1].buffer ? &fEntries[handle - 1] : 0;
}

/* calls */

IOReturn org_106power_AccelClient::getInfo(IOExternalMethodArguments *a)
{
	AccelUserInfo *info = (AccelUserInfo *)a->structureOutput;
	const AccelLayout *l = fAccel->layout();
	UInt64 videoFree, systemFree;
	UInt32 width, height;
	AccelPixels screen;

	bzero(info, sizeof(*info));
	info->version = kAccelUserVersion;
	info->fence = fAccel->emitted();
	info->passed = fAccel->completed();
	info->maxWords = org_106power_Accel::kSlotWords;
	info->videoBase = l->videoBase;
	info->videoSize = l->videoSize;
	info->windowSize = l->windowSize;
	info->systemBase = l->tableBase;
	info->systemSize = l->tableSize;
	fAccel->available(&videoFree, &systemFree);
	info->videoFree = videoFree;
	info->systemFree = systemFree;
	if (fAccel->screen(&screen, &width, &height)) {
		info->screenWidth = width;
		info->screenHeight = height;
		info->screenAddress = screen.address;
		info->screenPitch = screen.pitch;
		info->screenBytes = screen.bytes;
	}
	strncpy(info->chip, fAccel->chipName(), sizeof(info->chip) - 1);
	return kIOReturnSuccess;
}

IOReturn org_106power_AccelClient::allocate(IOExternalMethodArguments *a)
{
	org_106power_AccelBuffer *buffer;
	UInt32 handle;

	if (a->scalarInput[0] != kAccelUserVideo && a->scalarInput[0] != kAccelUserSystem)
		return kIOReturnBadArgument;
	if (!a->scalarInput[1] || a->scalarInput[1] > fAccel->layout()->tableSize + fAccel->layout()->videoSize ||
	    (a->scalarInput[2] & (a->scalarInput[2] - 1)))
		return kIOReturnBadArgument;
	buffer = fAccel->allocateBuffer((UInt32)a->scalarInput[0], a->scalarInput[1], a->scalarInput[2]);
	if (!buffer)
		return kIOReturnNoMemory;
	IOLockLock(fLock);
	handle = add(buffer);
	IOLockUnlock(fLock);
	if (!handle) {
		fAccel->releaseBuffer(buffer);
		return kIOReturnNoResources;
	}
	a->scalarOutput[0] = handle;
	a->scalarOutput[1] = buffer->address;
	a->scalarOutput[2] = buffer->size;
	return kIOReturnSuccess;
}

IOReturn org_106power_AccelClient::release(IOExternalMethodArguments *a)
{
	Entry *entry;
	Entry gone;

	IOLockLock(fLock);
	entry = a->scalarInput[0] <= kMaxHandles ? find((UInt32)a->scalarInput[0]) : 0;
	if (entry) {
		gone = *entry;
		bzero(entry, sizeof(*entry));
	}
	IOLockUnlock(fLock);
	if (!entry)
		return kIOReturnBadArgument;
	if (gone.map)
		gone.map->release();
	fAccel->releaseBuffer(gone.buffer);
	return kIOReturnSuccess;
}

IOReturn org_106power_AccelClient::map(IOExternalMethodArguments *a)
{
	IOReturn result = kIOReturnSuccess;
	IOMemoryDescriptor *memory;
	Entry *entry;

	IOLockLock(fLock);
	entry = a->scalarInput[0] <= kMaxHandles ? find((UInt32)a->scalarInput[0]) : 0;
	if (!entry)
		result = kIOReturnBadArgument;
	else if (!entry->map) {
		memory = fAccel->copyDescriptor(entry->buffer);
		if (!memory)
			result = kIOReturnNoSpace;
		else {
			entry->map = memory->createMappingInTask(fTask, 0, kIOMapAnywhere);
			memory->release();
			if (!entry->map)
				result = kIOReturnVMError;
		}
	}
	if (result == kIOReturnSuccess) {
		a->scalarOutput[0] = entry->map->getAddress();
		a->scalarOutput[1] = entry->map->getSize();
	}
	IOLockUnlock(fLock);
	return result;
}

IOReturn org_106power_AccelClient::wait(IOExternalMethodArguments *a)
{
	IOReturn result = fAccel->wait((UInt32)a->scalarInput[0],
		a->scalarInput[1] > 0xffffffffULL ? 0xffffffff : (UInt32)a->scalarInput[1]);

	a->scalarOutput[0] = fAccel->completed();
	return result;
}

IOReturn org_106power_AccelClient::busy(IOExternalMethodArguments *a)
{
	Entry *entry;

	IOLockLock(fLock);
	entry = a->scalarInput[0] <= kMaxHandles ? find((UInt32)a->scalarInput[0]) : 0;
	if (entry) {
		a->scalarOutput[0] = !fAccel->passed(entry->buffer->fence);
		a->scalarOutput[1] = entry->buffer->fence;
	}
	IOLockUnlock(fLock);
	return entry ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn org_106power_AccelClient::refusal(IOExternalMethodArguments *a)
{
	bzero(a->structureOutput, a->structureOutputSize);
	a->scalarOutput[0] = fRefusedAt;
	if (fRefusedWhy)
		strncpy((char *)a->structureOutput, fRefusedWhy, a->structureOutputSize - 1);
	return kIOReturnSuccess;
}

IOReturn org_106power_AccelClient::submit(IOExternalMethodArguments *a)
{
	enum { kMostBytes = sizeof(AccelUserSubmit) + kAccelMaxBuffers * sizeof(AccelUserBuffer) + org_106power_Accel::kSlotBytes };
	const UInt64 length = a->structureInputDescriptor ? a->structureInputDescriptor->getLength() : a->structureInputSize;
	UInt32 bytes;
	const AccelUserBuffer *named;
	org_106power_AccelBuffer **buffers = 0;
	const AccelUserSubmit *head;
	UInt32 count = 0, fence = 0, i;
	IOReturn result;
	UInt8 *copied;

	if (length < sizeof(*head) || length > kMostBytes)
		return kIOReturnBadArgument;
	bytes = (UInt32)length;
	/* the kernel's own copy: what is checked is what runs */
	copied = (UInt8 *)IOMalloc(bytes);
	if (!copied)
		return kIOReturnNoMemory;
	if (a->structureInputDescriptor) {
		result = a->structureInputDescriptor->prepare(kIODirectionOut);
		if (result == kIOReturnSuccess) {
			if (a->structureInputDescriptor->readBytes(0, copied, bytes) != bytes)
				result = kIOReturnVMError;
			a->structureInputDescriptor->complete(kIODirectionOut);
		}
		if (result != kIOReturnSuccess)
			goto done;
	} else
		bcopy(a->structureInput, copied, bytes);
	head = (const AccelUserSubmit *)copied;
	result = kIOReturnBadArgument;
	if (head->version != kAccelUserVersion || head->flags || head->buffers > kAccelMaxBuffers || !head->words ||
	    head->words > org_106power_Accel::kSlotWords ||
	    bytes != sizeof(*head) + head->buffers * sizeof(*named) + head->words * 4)
		goto done;
	named = (const AccelUserBuffer *)(head + 1);
	count = head->buffers;
	if (count) {
		buffers = (org_106power_AccelBuffer **)IOMalloc(count * sizeof(*buffers));
		if (!buffers) {
			result = kIOReturnNoMemory;
			goto done;
		}
	}
	/* held until the buffers have their new fence, so that none is freed in between */
	IOLockLock(fLock);
	for (i = 0; i < count; i++) {
		Entry *entry = find(named[i].handle);

		if (!entry || named[i].use)
			break;
		buffers[i] = entry->buffer;
	}
	if (i == count) {
		fRefusedAt = 0;
		fRefusedWhy = 0;
		result = fAccel->submit((UInt32 *)(named + count), head->words, buffers, count, &fence, &fRefusedAt, &fRefusedWhy);
	}
	IOLockUnlock(fLock);
	a->scalarOutput[0] = fence;
done:
	if (buffers)
		IOFree(buffers, count * sizeof(*buffers));
	IOFree(copied, bytes);
	return result;
}

/* 2D */

/* fLock is held; bytes: what follows the first pixel, width and height: the screen's */
IOReturn org_106power_AccelClient::pixels(const AccelUserPixels *asked, org_106power_AccelBuffer **buffer, AccelPixels *pixels,
	UInt64 *bytes, UInt32 *width, UInt32 *height)
{
	Entry *entry;

	*buffer = 0;
	if (asked->zero)
		return kIOReturnBadArgument;
	if (!asked->handle) {
		if (asked->pitch || asked->bytes || asked->offset)
			return kIOReturnBadArgument;
		if (!fAccel->screen(pixels, width, height))
			return kIOReturnNotReady;
		*bytes = (UInt64)pixels->pitch * *height;
		return kIOReturnSuccess;
	}
	entry = find(asked->handle);
	if (!entry || !asked->pitch || (asked->bytes != 1 && asked->bytes != 2 && asked->bytes != 4) ||
	    asked->offset >= entry->buffer->size)
		return kIOReturnBadArgument;
	*buffer = entry->buffer;
	pixels->address = entry->buffer->address + asked->offset;
	pixels->pitch = asked->pitch;
	pixels->bytes = asked->bytes;
	*bytes = entry->buffer->size - asked->offset;
	*width = asked->pitch / asked->bytes;
	*height = 0xffffffff;
	return kIOReturnSuccess;
}

bool org_106power_AccelClient::inside(const AccelPixels *pixels, UInt64 bytes, UInt32 width, UInt32 height, SInt64 x, SInt64 y,
	UInt32 w, UInt32 h)
{
	if (!w || !h)
		return true;
	return x >= 0 && y >= 0 && x + w <= width && y + h <= height &&
		(UInt64)(y + h - 1) * pixels->pitch + (UInt64)(x + w) * pixels->bytes <= bytes;
}

IOReturn org_106power_AccelClient::fill(IOExternalMethodArguments *a)
{
	const AccelUserFill *asked = (const AccelUserFill *)a->structureInput;
	const AccelRect *rects = (const AccelRect *)(asked + 1);
	org_106power_AccelBuffer *to;
	UInt32 width, height, fence = 0, i;
	AccelPixels toPixels;
	IOReturn result;
	UInt64 bytes;

	if (!asked || a->structureInputSize < sizeof(*asked) || !asked->count || asked->count > kAccelMaxRects ||
	    a->structureInputSize != sizeof(*asked) + asked->count * sizeof(*rects))
		return kIOReturnBadArgument;
	IOLockLock(fLock);
	result = pixels(&asked->to, &to, &toPixels, &bytes, &width, &height);
	for (i = 0; i < asked->count && result == kIOReturnSuccess; i++)
		if (!inside(&toPixels, bytes, width, height, rects[i].x, rects[i].y, rects[i].width, rects[i].height))
			result = kIOReturnBadArgument;
	if (result == kIOReturnSuccess)
		result = fAccel->fill(to, &toPixels, rects, asked->count, asked->value, &fence);
	IOLockUnlock(fLock);
	a->scalarOutput[0] = fence;
	return result;
}

IOReturn org_106power_AccelClient::copy(IOExternalMethodArguments *a)
{
	const AccelUserCopy *asked = (const AccelUserCopy *)a->structureInput;
	const AccelRect *rects = (const AccelRect *)(asked + 1);
	UInt32 fromWidth, fromHeight, toWidth, toHeight, fence = 0, i;
	org_106power_AccelBuffer *from, *to;
	AccelPixels fromPixels, toPixels;
	UInt64 fromBytes, toBytes;
	IOReturn result;

	if (!asked || a->structureInputSize < sizeof(*asked) || !asked->count || asked->count > kAccelMaxRects || asked->zero ||
	    a->structureInputSize != sizeof(*asked) + asked->count * sizeof(*rects))
		return kIOReturnBadArgument;
	IOLockLock(fLock);
	result = pixels(&asked->from, &from, &fromPixels, &fromBytes, &fromWidth, &fromHeight);
	if (result == kIOReturnSuccess)
		result = pixels(&asked->to, &to, &toPixels, &toBytes, &toWidth, &toHeight);
	if (result == kIOReturnSuccess && fromPixels.bytes != toPixels.bytes)
		result = kIOReturnBadArgument;
	for (i = 0; i < asked->count && result == kIOReturnSuccess; i++)
		if (!inside(&toPixels, toBytes, toWidth, toHeight, rects[i].x, rects[i].y, rects[i].width, rects[i].height) ||
		    !inside(&fromPixels, fromBytes, fromWidth, fromHeight, (SInt64)rects[i].x + asked->moveX,
			(SInt64)rects[i].y + asked->moveY, rects[i].width, rects[i].height))
			result = kIOReturnBadArgument;
	if (result == kIOReturnSuccess)
		result = fAccel->copy(from, &fromPixels, to, &toPixels, rects, asked->count, asked->moveX, asked->moveY, &fence);
	IOLockUnlock(fLock);
	a->scalarOutput[0] = fence;
	return result;
}

/* a handle for the caller of a buffer that is not its own; the reference on it goes along */
IOReturn org_106power_AccelClient::lend(org_106power_AccelBuffer *store, const AccelSurfaceShape *shape, AccelUserSurface *out)
{
	bzero(out, sizeof(*out));
	IOLockLock(fLock);
	out->handle = add(store);
	IOLockUnlock(fLock);
	if (!out->handle) {
		fAccel->releaseBuffer(store);
		return kIOReturnNoResources;
	}
	out->width = shape->width;
	out->height = shape->height;
	out->pitch = shape->pixels.pitch;
	out->bytes = shape->pixels.bytes;
	out->screenX = shape->screenX;
	out->screenY = shape->screenY;
	out->address = shape->pixels.address;
	return kIOReturnSuccess;
}

/* the surface's store as it is now: after a change of its size the program asks again */
IOReturn org_106power_AccelClient::surfaceBuffer(IOExternalMethodArguments *a)
{
	org_106power_AccelBuffer *store;
	AccelSurfaceShape shape;
	IOReturn result = fAccel->copySurface((SInt32)a->scalarInput[0], 0, &store, &shape, fTask);

	return result == kIOReturnSuccess ? lend(store, &shape, (AccelUserSurface *)a->structureOutput) : result;
}

IOReturn org_106power_AccelClient::surfacePlace(IOExternalMethodArguments *a)
{
	return fAccel->surfacePlace((SInt32)a->scalarInput[0], fTask, (AccelUserPlace *)a->structureOutput);
}

IOReturn org_106power_AccelClient::screenBuffer(IOExternalMethodArguments *a)
{
	org_106power_AccelBuffer *store;
	AccelSurfaceShape shape;
	IOReturn result = fAccel->copyScreen(&store, &shape);

	return result == kIOReturnSuccess ? lend(store, &shape, (AccelUserSurface *)a->structureOutput) : result;
}
