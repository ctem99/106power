/*
 * System memory the card reaches: a memory descriptor kept wired, with the addresses the card's bus uses for its pages.
 * They come from IODMACommand, so that a machine with an I/O address mapper (a G5's DART) and a 64-bit kernel are served
 * by the same code.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_MEMORY_H
#define ACCEL_MEMORY_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>

enum { kAccelPageBytes = 4096 };	/* the unit of the cards' page tables, whatever the kernel's page is */

class org_106power_AccelMemory : public OSObject
{
	OSDeclareDefaultStructors(org_106power_AccelMemory)
public:
	/* wired, zeroed kernel memory; contiguous for the card when asked */
	static org_106power_AccelMemory *withCapacity(UInt64 bytes, bool contiguous);
	/* pages that no task has mapped yet (map() of descriptor() gives them to one), zeroed */
	static org_106power_AccelMemory *forSharing(UInt64 bytes);

	virtual void free();

	void *bytes() const { return fBytes; }		/* withCapacity's only */
	UInt64 length() const { return fLength; }
	UInt32 pages() const { return (UInt32)(fLength / kAccelPageBytes); }
	IOMemoryDescriptor *descriptor() const { return fMemory; }
	/* the bus address of a page; 0 when there is none */
	UInt64 busOfPage(UInt32 page) const { return page < pages() ? fBus[page] : 0; }

private:
	bool wire(IOBufferMemoryDescriptor *memory, UInt64 bytes);

	IOBufferMemoryDescriptor *fMemory;
	IODMACommand *fCommand;
	UInt64 *fBus;		/* one address a page */
	void *fBytes;
	UInt64 fLength;
	bool fPrepared, fCommandSet;
};

#endif
