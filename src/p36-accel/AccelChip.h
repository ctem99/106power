/*
 * What the accelerator asks of a card: ring, page table, fence, blit and cache flush, and the check of a client's commands.
 * The accelerator, its clients and the surfaces know no register; a card is one class below this one, named in the
 * personality (AccelChipClass).
 *
 * Addresses are the card's own (UInt64). The accelerator holds its lock around every call but completed().
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_CHIP_H
#define ACCEL_CHIP_H

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "AccelMemory.h"

/* a run of card addresses */
struct AccelRange {
	UInt64 address, size;
};

/* pixels in the card's memory, without tiling */
struct AccelPixels {
	UInt64 address;		/* of the first line */
	UInt32 pitch;		/* bytes from line to line */
	UInt32 bytes;		/* a pixel's: 1, 2 or 4 */
};

struct AccelRect {
	UInt32 x, y, width, height;
};

struct AccelLayout {
	UInt64 videoBase, videoSize;	/* video memory as the card addresses it */
	UInt64 windowSize;		/* what of it a processor reaches, from its start */
	UInt64 tableBase, tableSize;	/* the window onto system memory through the page table */
	UInt32 pixelsAlign, pitchAlign;	/* what AccelPixels' address and pitch are multiples of */
};

class org_106power_AccelChip : public OSObject
{
	OSDeclareAbstractStructors(org_106power_AccelChip)
public:
	virtual bool init() { return OSObject::init(); }
	/* maps the registers and reads the card; the display stays as it is */
	virtual bool setUp(IOPCIDevice *card, IOService *owner) = 0;
	/* page table, ring and fence; true when a fence written by the card has come back */
	virtual bool start() = 0;
	virtual void stop() = 0;

	const AccelLayout *layout() const { return &fLayout; }
	/* for the memory the card is given; open from setUp() on */
	const AccelBus *bus() const { return &fBus; }
	virtual const char *name() const = 0;

	/* the page table: a page of the window at a bus address, 0 for none; then flushTable() */
	virtual void setTable(UInt32 page, UInt64 bus) = 0;
	virtual void flushTable() = 0;

	/*
	 * Where in the card's memory BAR video memory is seen with 32-bit pixels and words in the processor's order; screenBytes is
	 * the size of a pixel of the display's, whose own view is left alone.
	 */
	virtual UInt64 processorWindow(UInt32 screenBytes) = 0;

	/* These put commands into the ring; nothing is promised to run before finish(). */
	virtual IOReturn fill(const AccelPixels *to, const AccelRect *rect, UInt32 value) = 0;
	/* the two rectangles must not overlap */
	virtual IOReturn copy(const AccelPixels *from, const AccelPixels *to, UInt32 fromX, UInt32 fromY, const AccelRect *rect) = 0;
	virtual IOReturn execute(UInt64 address, UInt32 words) = 0;
	/* ends what was put: caches flushed, the card idle, then the fence; and starts the card on it */
	virtual IOReturn finish(UInt32 *fence) = 0;

	/* the newest fence the card has written, the newest asked for */
	virtual UInt32 completed() const = 0;
	virtual UInt32 emitted() const = 0;

	/*
	 * A client's commands, in the kernel's own copy: refuses what could reach memory that is not named by a range, puts
	 * the ranges' addresses in. When it refuses, *where is the word and *why says what is wrong.
	 */
	virtual IOReturn checkCommands(UInt32 *words, UInt32 count, const AccelRange *ranges, UInt32 rangeCount,
		UInt32 *where, const char **why) = 0;

protected:
	virtual void free();

	AccelLayout fLayout;
	AccelBus fBus;		/* setUp() opens it with the card's address bits */
};

#endif
