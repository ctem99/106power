/*
 * The Radeon R300 (Radeon 9700 Pro) below AccelChip.h: command processor ring, the card's own PCI page table, scratch-register
 * fences, 2D packets and the check of command streams, in the order of Linux's radeon driver.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef R300_CHIP_H
#define R300_CHIP_H

#include "AccelChip.h"
#include "AccelMemory.h"

class org_106power_R300Chip : public org_106power_AccelChip
{
	OSDeclareDefaultStructors(org_106power_R300Chip)
public:
	virtual bool setUp(IOPCIDevice *card, IOService *owner);
	virtual bool start();
	virtual void stop();
	virtual void free();
	virtual const char *name() const;

	virtual void setTable(UInt32 page, UInt64 bus);
	virtual void flushTable();
	virtual UInt64 processorWindow(UInt32 screenBytes);

	virtual IOReturn fill(const AccelPixels *to, const AccelRect *rect, UInt32 value);
	virtual IOReturn copy(const AccelPixels *from, const AccelPixels *to, UInt32 fromX, UInt32 fromY, const AccelRect *rect);
	virtual IOReturn execute(UInt64 address, UInt32 words);
	virtual IOReturn finish(UInt32 *fence);
	virtual UInt32 completed() const;
	virtual UInt32 emitted() const;

	virtual IOReturn checkCommands(UInt32 *words, UInt32 count, const AccelRange *ranges, UInt32 rangeCount,
		UInt32 *where, const char **why);

private:
	enum {
		kRingWords = 4096,		/* a power of two */
		kRingPage = 0,			/* the first pages of the window: ring, then the fence's page */
		kRingPages = kRingWords * 4 / kAccelPageBytes,
		kFencePage = kRingPages,
		kOwnPages = kRingPages + 1,
		kScratchWords = 0,		/* where in the fence's page SCRATCH_REG0 to 5 and the read pointer land */
		kReadPointerWord = 8
	};

	UInt32 read(UInt32 reg) const;
	void write(UInt32 reg, UInt32 value);
	void out(UInt32 word) { fRing[fWrite++ & (kRingWords - 1)] = word; }
	void outReg(UInt32 reg, UInt32 value);
	bool room(UInt32 words);
	void kick();
	bool waitIdle();
	void loadMicrocode();
	void ringStart();
	bool pitchOffset(const AccelPixels *pixels, const AccelRect *rect, UInt32 *word, UInt32 *format) const;

	IOService *fOwner;
	IOMemoryMap *fRegsMap;
	volatile UInt8 *fRegs;
	org_106power_AccelMemory *fTable, *fRingMemory, *fFenceMemory, *fNothing;
	volatile UInt32 *fRing;
	volatile UInt32 *fFenceWords;
	UInt32 fWrite;		/* where the next word goes, not wrapped */
	UInt32 fEmitted;
	UInt32 fHostPath;
	bool fStarted;
};

#endif
