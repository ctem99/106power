/*
 * System memory the card reaches (AccelMemory.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include <IOKit/IOLib.h>

#include "AccelMemory.h"

#define super OSObject
OSDefineMetaClassAndStructors(org_106power_AccelMemory, OSObject)

org_106power_AccelMemory *org_106power_AccelMemory::withCapacity(UInt64 bytes, bool contiguous)
{
	org_106power_AccelMemory *me = new org_106power_AccelMemory;
	IOBufferMemoryDescriptor *memory;

	if (!me || !me->init()) {
		if (me)
			me->release();
		return 0;
	}
	bytes = (bytes + kAccelPageBytes - 1) & ~(UInt64)(kAccelPageBytes - 1);
	/* every card served here takes 32 address bits from its bus */
	memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut |
		(contiguous ? kIOMemoryPhysicallyContiguous : 0), bytes, 0xfffff000ULL);
	if (memory) {
		me->fBytes = memory->getBytesNoCopy();
		if (me->fBytes)
			bzero(me->fBytes, bytes);
	}
	if (!memory || !me->fBytes || !me->wire(memory, bytes)) {
		me->release();
		return 0;
	}
	return me;
}

org_106power_AccelMemory *org_106power_AccelMemory::forSharing(UInt64 bytes)
{
	org_106power_AccelMemory *me = new org_106power_AccelMemory;
	IOBufferMemoryDescriptor *memory;

	if (!me || !me->init()) {
		if (me)
			me->release();
		return 0;
	}
	bytes = (bytes + kAccelPageBytes - 1) & ~(UInt64)(kAccelPageBytes - 1);
	memory = IOBufferMemoryDescriptor::inTaskWithOptions(0, kIODirectionInOut | kIOMemoryPageable | kIOMemoryKernelUserShared,
		bytes, page_size);
	if (!memory || !me->wire(memory, bytes)) {
		me->release();
		return 0;
	}
	return me;
}

/* Takes over the reference to memory. */
bool org_106power_AccelMemory::wire(IOBufferMemoryDescriptor *memory, UInt64 bytes)
{
	UInt64 offset = 0;
	UInt32 page = 0;

	fMemory = memory;
	fLength = bytes;
	if (fMemory->prepare(kIODirectionInOut) != kIOReturnSuccess)
		return false;
	fPrepared = true;
	fBus = (UInt64 *)IOMalloc(pages() * sizeof(UInt64));
	if (!fBus)
		return false;
	bzero(fBus, pages() * sizeof(UInt64));
	fCommand = IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0, IODMACommand::kMapped, 0, kAccelPageBytes);
	if (!fCommand || fCommand->setMemoryDescriptor(fMemory, true) != kIOReturnSuccess)
		return false;
	fCommandSet = true;
	while (offset < bytes) {
		IODMACommand::Segment64 segment[8];
		UInt32 count = 8, i;

		if (fCommand->genIOVMSegments(&offset, segment, &count) != kIOReturnSuccess || !count)
			return false;
		for (i = 0; i < count; i++) {
			UInt64 at = segment[i].fIOVMAddr, end = at + segment[i].fLength;

			if ((at | end) & (kAccelPageBytes - 1))
				return false;
			for (; at < end && page < pages(); at += kAccelPageBytes)
				fBus[page++] = at;
		}
	}
	return page == pages();
}

void org_106power_AccelMemory::free()
{
	if (fCommandSet)
		fCommand->clearMemoryDescriptor(true);
	if (fCommand)
		fCommand->release();
	if (fBus)
		IOFree(fBus, pages() * sizeof(UInt64));
	if (fPrepared)
		fMemory->complete(kIODirectionInOut);
	if (fMemory)
		fMemory->release();
	super::free();
}
