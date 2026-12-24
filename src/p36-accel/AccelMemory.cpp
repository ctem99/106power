/*
 * System memory the card reaches (AccelMemory.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "AccelMemory.h"

#define super OSObject
OSDefineMetaClassAndStructors(org_106power_AccelMemory, OSObject)

void AccelBus::open(IOPCIDevice *card, UInt32 bits)
{
	addressBits = bits;
#ifdef __LP64__
	mapper = IOMapper::copyMapperForDevice(card);	/* a host bridge has its own */
#else
	(void)card;
	mapper = 0;
#endif
	if (!mapper) {
		IOMapper::checkForSystemMapper();
		mapper = IOMapper::gSystem;
		if (mapper)
			mapper->retain();
	}
}

void AccelBus::close()
{
	if (mapper)
		mapper->release();
	mapper = 0;
}

org_106power_AccelMemory *org_106power_AccelMemory::withCapacity(const AccelBus *bus, UInt64 bytes, bool contiguous)
{
	org_106power_AccelMemory *me = new org_106power_AccelMemory;
	IOBufferMemoryDescriptor *memory;

	if (!me || !me->init()) {
		if (me)
			me->release();
		return 0;
	}
	bytes = (bytes + kAccelPageBytes - 1) & ~(UInt64)(kAccelPageBytes - 1);
	/* a mapper reaches all memory for the card; without one the memory has to lie where the card's address bits reach */
	if (bus->mapper || bus->addressBits >= 64)
		memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut |
			(contiguous ? kIOMemoryPhysicallyContiguous : 0), bytes, page_size);
	else
		memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut |
			(contiguous ? kIOMemoryPhysicallyContiguous : 0), bytes,
			((1ULL << bus->addressBits) - 1) & ~(UInt64)(kAccelPageBytes - 1));
	if (memory) {
		me->fBytes = memory->getBytesNoCopy();
		if (me->fBytes)
			bzero(me->fBytes, bytes);
	}
	if (!memory || !me->fBytes || !me->wire(bus, memory, bytes, contiguous)) {
		me->release();
		return 0;
	}
	return me;
}

org_106power_AccelMemory *org_106power_AccelMemory::forSharing(const AccelBus *bus, UInt64 bytes)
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
	if (!memory || !me->wire(bus, memory, bytes, false)) {
		me->release();
		return 0;
	}
	return me;
}

/* Takes over the reference to memory. */
bool org_106power_AccelMemory::wire(const AccelBus *bus, IOBufferMemoryDescriptor *memory, UInt64 bytes, bool contiguous)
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
	/* a card of 64 address bits goes around the mapper's table, which has room for part of the memory only */
	fCommand = IODMACommand::withSpecification(kIODMACommandOutputHost64, bus->addressBits, 0,
		bus->addressBits >= 64 ? IODMACommand::kBypassed : IODMACommand::kMapped, 0, kAccelPageBytes, bus->mapper);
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
			/* what the card cannot put out is refused here, so that no chip's table is given a cut address */
			if (end <= at || (bus->addressBits < 64 && (end - 1) >> bus->addressBits))
				return false;
			if (contiguous && page && at != fBus[page - 1] + kAccelPageBytes)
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
