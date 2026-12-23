/*
 * The Radeon R300 below the accelerator (R300Chip.h).
 *
 * The order of register writes, the packets of fence, copy and ring start and the register rules of checkCommands() are those
 * of Linux's radeon driver: drivers/gpu/drm/radeon/r100.c (r100_pci_gart_enable, r100_cp_init, r100_cp_load_microcode,
 * r100_cp_disable, r100_copy_blit, r100_cs_parse_packet0, r100_packet3_load_vbpntr, r100_reloc_pitch_offset), r300.c
 * (r300_ring_start, r300_mc_program, r300_fence_ring_emit, r300_packet0_check, r300_packet3_check) and radeon_cs.c; the
 * registers a client may write freely are its reg_srcs/r300 (r300-registers.txt).
 *
 * Copyright 2008 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 * Copyright 2009 Jerome Glisse.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

#include "R300Chip.h"
#include "R300Regs.h"
#include "r300_checked.h"	/* made from r300-registers.txt: r300Checked[], a bit for each register that is checked */

#define super org_106power_AccelChip
OSDefineMetaClassAndAbstractStructors(org_106power_AccelChip, OSObject)
OSDefineMetaClassAndStructors(org_106power_R300Chip, org_106power_AccelChip)

UInt32 org_106power_R300Chip::read(UInt32 reg) const
{
	UInt32 value = OSReadLittleInt32((volatile void *)fRegs, reg);

	OSSynchronizeIO();
	return value;
}

void org_106power_R300Chip::write(UInt32 reg, UInt32 value)
{
	OSWriteLittleInt32((volatile void *)fRegs, reg, value);
	OSSynchronizeIO();
}

const char *org_106power_R300Chip::name() const
{
	return "R300";
}

bool org_106power_R300Chip::setUp(IOPCIDevice *card, IOService *owner)
{
	UInt32 location;
	UInt64 top, at;

	fOwner = owner;
	card->setMemoryEnable(true);
	card->setBusMasterEnable(true);
	fRegsMap = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	if (!fRegsMap)
		return false;
	fRegs = (volatile UInt8 *)fRegsMap->getVirtualAddress();

	/*
	 * Video memory stays where the card's own start code put it in the memory controller's map, since the display reads it
	 * from there; what this driver adds goes beside it.
	 */
	location = read(RADEON_MC_FB_LOCATION);
	fLayout.videoBase = (UInt64)(location & 0xffff) << 16;
	top = ((UInt64)(location >> 16) << 16) + 0x10000;
	fLayout.videoSize = read(RADEON_CONFIG_MEMSIZE);
	fLayout.windowSize = read(RADEON_CONFIG_APER_SIZE);
	if (top <= fLayout.videoBase || !fLayout.videoSize || !fLayout.windowSize) {
		IOLog("R300: video memory is not set up: MC_FB_LOCATION %08lx, CONFIG_MEMSIZE %08lx, CONFIG_APER_SIZE %08lx\n",
			(unsigned long)location, (unsigned long)fLayout.videoSize, (unsigned long)fLayout.windowSize);
		return false;
	}
	if (fLayout.videoSize > top - fLayout.videoBase)
		fLayout.videoSize = top - fLayout.videoBase;
	if (fLayout.windowSize > fLayout.videoSize)
		fLayout.windowSize = fLayout.videoSize;
	fLayout.tableSize = 0x10000000;
	for (at = 0; at < 0x100000000ULL; at += fLayout.tableSize)
		if (at >= top || at + fLayout.tableSize <= fLayout.videoBase)
			break;
	fLayout.tableBase = at;
	fLayout.pixelsAlign = 1024;
	fLayout.pitchAlign = 64;
	fHostPath = read(RADEON_HOST_PATH_CNTL) & ~RADEON_HDP_READ_BUFFER_INVALIDATE;
	return true;
}

void org_106power_R300Chip::free()
{
	stop();
	if (fRegsMap)
		fRegsMap->release();
	super::free();
}

/* the page table */

void org_106power_R300Chip::setTable(UInt32 page, UInt64 bus)
{
	if (page < fLayout.tableSize / kAccelPageBytes)
		OSWriteLittleInt32(fTable->bytes(), page * 4, (UInt32)(bus ? bus : fNothing->busOfPage(0)));
}

void org_106power_R300Chip::flushTable()
{
	/* the table is snooped; the card keeps no copy that r100_pci_gart_tlb_flush would drop */
	OSSynchronizeIO();
	(void)read(RADEON_AIC_CNTL);
}

/* the ring */

bool org_106power_R300Chip::room(UInt32 words)
{
	UInt32 tries, at = fWrite & (kRingWords - 1);

	/* a run that would pass the ring's end starts at its beginning */
	if (at + words > kRingWords)
		words += kRingWords - at;
	for (tries = 0; tries < 2000; tries++) {
		UInt32 used = (fWrite - read(RADEON_CP_RB_RPTR)) & (kRingWords - 1);

		if (kRingWords - 1 - used >= words) {
			if (at + words > kRingWords)
				while (fWrite & (kRingWords - 1))
					out(PACKET2);
			return true;
		}
		IOSleep(1);
	}
	IOLog("R300: the ring does not empty (read %lu, write %lu)\n", (unsigned long)read(RADEON_CP_RB_RPTR),
		(unsigned long)(fWrite & (kRingWords - 1)));
	return false;
}

void org_106power_R300Chip::outReg(UInt32 reg, UInt32 value)
{
	out(PACKET0(reg, 1));
	out(value);
}

void org_106power_R300Chip::kick()
{
	while (fWrite & 15)
		out(PACKET2);
	OSSynchronizeIO();
	write(RADEON_CP_RB_WPTR, fWrite & (kRingWords - 1));
	(void)read(RADEON_CP_RB_WPTR);
}

bool org_106power_R300Chip::waitIdle()
{
	UInt32 tries;

	for (tries = 0; tries < 1000; tries++) {
		if (!(read(RADEON_RBBM_STATUS) & RADEON_RBBM_ACTIVE))
			return true;
		IOSleep(1);
	}
	return false;
}

/*
 * The command processor's microcode, 256 pairs of big-endian words, from the property R300Microcode. A card needs it; it is ATI's
 * and does not come with this driver. Without the property the processor runs with what it holds.
 */
void org_106power_R300Chip::loadMicrocode()
{
	OSData *code = OSDynamicCast(OSData, fOwner->getProperty("R300Microcode"));
	const UInt32 *words = code ? (const UInt32 *)code->getBytesNoCopy() : 0;
	UInt32 count = code ? code->getLength() / 8 : 0, i;

	if (!count) {
		IOLog("R300: no microcode given (R300Microcode)\n");
		return;
	}
	(void)waitIdle();
	write(RADEON_CP_ME_RAM_ADDR, 0);
	for (i = 0; i < count; i++) {
		write(RADEON_CP_ME_RAM_DATAH, OSSwapBigToHostInt32(words[2 * i]));
		write(RADEON_CP_ME_RAM_DATAL, OSSwapBigToHostInt32(words[2 * i + 1]));
	}
}

void org_106power_R300Chip::ringStart()
{
	outReg(RADEON_ISYNC_CNTL, RADEON_ISYNC_ALL);
	outReg(R300_GB_TILE_CONFIG, R300_ENABLE_TILING | R300_PIPE_COUNT_R300 | R300_TILE_SIZE_16);
	outReg(RADEON_WAIT_UNTIL, RADEON_WAIT_2D_IDLECLEAN | RADEON_WAIT_3D_IDLECLEAN);
	outReg(R300_DST_PIPE_CONFIG, R300_PIPE_AUTO_CONFIG);
	outReg(R300_GB_SELECT, 0);
	outReg(R300_GB_ENABLE, 0);
	outReg(R300_RB3D_DSTCACHE_CTLSTAT, R300_RB3D_DC_FLUSH | R300_RB3D_DC_FREE);
	outReg(R300_ZB_ZCACHE_CTLSTAT, R300_ZC_FLUSH | R300_ZC_FREE);
	outReg(RADEON_WAIT_UNTIL, RADEON_WAIT_2D_IDLECLEAN | RADEON_WAIT_3D_IDLECLEAN);
	outReg(R300_GB_AA_CONFIG, 0);
	outReg(R300_RB3D_DSTCACHE_CTLSTAT, R300_RB3D_DC_FLUSH | R300_RB3D_DC_FREE);
	outReg(R300_ZB_ZCACHE_CTLSTAT, R300_ZC_FLUSH | R300_ZC_FREE);
	outReg(R300_GB_MSPOS0, 0x66666666);
	outReg(R300_GB_MSPOS1, 0x06666666);
	outReg(R300_GA_ENHANCE, 3);
	outReg(R300_GA_POLY_MODE, 2 << 4 | 2 << 7);
	outReg(R300_GA_ROUND_MODE, 1 | 1 << 2);
}

bool org_106power_R300Chip::start()
{
	const UInt32 tablePages = (UInt32)(fLayout.tableSize / kAccelPageBytes);
	const UInt64 fencePage = fLayout.tableBase + (UInt64)kFencePage * kAccelPageBytes;
	UInt32 control, i, fence;

	fTable = org_106power_AccelMemory::withCapacity(tablePages * 4, true);
	fRingMemory = org_106power_AccelMemory::withCapacity(kRingWords * 4, false);
	fFenceMemory = org_106power_AccelMemory::withCapacity(kAccelPageBytes, false);
	fNothing = org_106power_AccelMemory::withCapacity(kAccelPageBytes, false);
	if (!fTable || !fRingMemory || !fFenceMemory || !fNothing) {
		IOLog("R300: no memory for page table and ring\n");
		return false;
	}
	fRing = (volatile UInt32 *)fRingMemory->bytes();
	fFenceWords = (volatile UInt32 *)fFenceMemory->bytes();

	/* page table */
	for (i = 0; i < tablePages; i++)
		setTable(i, 0);
	for (i = 0; i < kRingPages; i++)
		setTable(kRingPage + i, fRingMemory->busOfPage(i));
	setTable(kFencePage, fFenceMemory->busOfPage(0));
	OSSynchronizeIO();
	write(RADEON_BUS_CNTL, read(RADEON_BUS_CNTL) & ~RADEON_BUS_MASTER_DIS);
	write(RADEON_CP_CSQ_CNTL, 0);
	(void)waitIdle();
	/* no AGP window: also in an AGP slot the card's own page table is used, with PCI cycles */
	write(RADEON_MC_AGP_LOCATION, 0x0fffffff);
	write(RADEON_AGP_BASE, 0);
	write(RADEON_AGP_BASE_2, 0);
	write(RADEON_AIC_CNTL, read(RADEON_AIC_CNTL) | RADEON_DIS_OUT_OF_PCI_GART_ACCESS);
	write(RADEON_AIC_LO_ADDR, (UInt32)fLayout.tableBase);
	write(RADEON_AIC_HI_ADDR, (UInt32)(fLayout.tableBase + fLayout.tableSize - 1));
	write(RADEON_AIC_PT_BASE, (UInt32)fTable->busOfPage(0));
	write(RADEON_AIC_CNTL, read(RADEON_AIC_CNTL) | RADEON_PCIGART_TRANSLATE_EN);
	fStarted = true;

	/* command processor: 4096 words, read in fetches of 32 bytes, the read pointer written every 4096 bytes */
	loadMicrocode();
	write(R300_2D_SOURCE_SWAP, 0);
	write(RADEON_CP_RB_WPTR_DELAY, 64);
	control = 11 | 9 << 8 | 1 << 18;
#ifdef __BIG_ENDIAN__
	control |= RADEON_BUF_SWAP_32BIT;
#endif
	write(RADEON_CP_RB_CNTL, control | RADEON_RB_NO_UPDATE);
	write(RADEON_CP_RB_BASE, (UInt32)(fLayout.tableBase + kRingPage * kAccelPageBytes));
	write(RADEON_CP_RB_CNTL, control | RADEON_RB_RPTR_WR_ENA | RADEON_RB_NO_UPDATE);
	write(RADEON_CP_RB_RPTR_WR, 0);
	fWrite = 0;
	write(RADEON_CP_RB_WPTR, 0);
	write(RADEON_CP_RB_RPTR_ADDR, (UInt32)(fencePage + kReadPointerWord * 4));
	write(RADEON_SCRATCH_ADDR, (UInt32)(fencePage + kScratchWords * 4));
	write(RADEON_SCRATCH_UMSK, 0xff);
	write(RADEON_CP_RB_CNTL, control);
	IODelay(10);
	write(RADEON_CP_RB_WPTR_DELAY, 0);
	write(RADEON_CP_CSQ_MODE, 0x00004d4d);
	write(RADEON_CP_CSQ_CNTL, RADEON_CSQ_PRIBM_INDBM);

	/* the first commands, and the proof that the card reads the ring and writes memory through the page table */
	fEmitted = 0;
	if (!room(64))
		return false;
	ringStart();
	if (finish(&fence) != kIOReturnSuccess)
		return false;
	for (i = 0; completed() != fence; i++) {
		if (i == 1000) {
			IOLog("R300: no fence came back: SCRATCH_REG0 %08lx, memory %08lx, asked for %lu; read pointer %lu of %lu\n",
				(unsigned long)read(RADEON_SCRATCH_REG0), (unsigned long)completed(), (unsigned long)fence,
				(unsigned long)read(RADEON_CP_RB_RPTR), (unsigned long)fWrite);
			return false;
		}
		IOSleep(1);
	}
	IOLog("R300: fence %lu came back; %lu MB at %08lx, page table for %lu MB at %08lx\n", (unsigned long)fence,
		(unsigned long)(fLayout.videoSize >> 20), (unsigned long)fLayout.videoBase,
		(unsigned long)(fLayout.tableSize >> 20), (unsigned long)fLayout.tableBase);
	return true;
}

void org_106power_R300Chip::stop()
{
	if (fStarted) {
		(void)waitIdle();
		write(RADEON_CP_CSQ_MODE, 0);
		write(RADEON_CP_CSQ_CNTL, 0);
		write(RADEON_SCRATCH_UMSK, 0);
		(void)waitIdle();
		write(RADEON_CP_RB_CNTL, RADEON_RB_NO_UPDATE);
		write(RADEON_AIC_CNTL, (read(RADEON_AIC_CNTL) | RADEON_DIS_OUT_OF_PCI_GART_ACCESS) & ~RADEON_PCIGART_TRANSLATE_EN);
		write(RADEON_AIC_LO_ADDR, 0);
		write(RADEON_AIC_HI_ADDR, 0);
		fStarted = false;
	}
	/* the card has let go of the memory by now */
	fRing = 0;
	fFenceWords = 0;
	if (fTable)
		fTable->release();
	if (fRingMemory)
		fRingMemory->release();
	if (fFenceMemory)
		fFenceMemory->release();
	if (fNothing)
		fNothing->release();
	fTable = fRingMemory = fFenceMemory = fNothing = 0;
}

UInt32 org_106power_R300Chip::completed() const
{
	return fFenceWords ? OSReadLittleInt32((volatile void *)fFenceWords, kScratchWords * 4) : fEmitted;
}

UInt32 org_106power_R300Chip::emitted() const
{
	return fEmitted;
}

IOReturn org_106power_R300Chip::finish(UInt32 *fence)
{
	if (!room(64))
		return kIOReturnNotResponding;
	outReg(R300_RE_SCISSORS_TL, 0);
	outReg(R300_RE_SCISSORS_BR, 0);
	outReg(R300_RB3D_DSTCACHE_CTLSTAT, R300_RB3D_DC_FLUSH);
	outReg(R300_ZB_ZCACHE_CTLSTAT, R300_ZC_FLUSH);
	outReg(RADEON_DSTCACHE_CTLSTAT, RADEON_RB2D_DC_FLUSH_ALL);
	outReg(RADEON_WAIT_UNTIL, RADEON_WAIT_3D_IDLECLEAN | RADEON_WAIT_2D_IDLECLEAN | RADEON_WAIT_DMA_GUI_IDLE);
	outReg(RADEON_HOST_PATH_CNTL, fHostPath | RADEON_HDP_READ_BUFFER_INVALIDATE);
	outReg(RADEON_HOST_PATH_CNTL, fHostPath);
	outReg(RADEON_SCRATCH_REG0, ++fEmitted);
	kick();
	*fence = fEmitted;
	return kIOReturnSuccess;
}

IOReturn org_106power_R300Chip::execute(UInt64 address, UInt32 words)
{
	if (!words || (address & 4095))
		return kIOReturnBadArgument;
	if (!room(16))
		return kIOReturnNotResponding;
	out(PACKET0(RADEON_CP_IB_BASE, 2));
	out((UInt32)address);
	out(words);
	return kIOReturnSuccess;
}

/* what a processor sees of video memory */

UInt64 org_106power_R300Chip::processorWindow(UInt32 screenBytes)
{
#ifdef __BIG_ENDIAN__
	const UInt32 mask0 = RADEON_NONSURF_SWP_MASK << RADEON_NONSURF_AP0_SWP_SHIFT;
	const UInt32 mask1 = RADEON_NONSURF_SWP_MASK << RADEON_NONSURF_AP1_SWP_SHIFT;
	UInt32 control = read(RADEON_SURFACE_CNTL);

	/* the display's 32-bit pixels need the same exchange of bytes; else the second aperture gets it */
	if (screenBytes == 4) {
		write(RADEON_SURFACE_CNTL, (control & ~mask0) | RADEON_NONSURF_SWP_32BPP << RADEON_NONSURF_AP0_SWP_SHIFT);
		return 0;
	}
	write(RADEON_SURFACE_CNTL, (control & ~mask1) | RADEON_NONSURF_SWP_32BPP << RADEON_NONSURF_AP1_SWP_SHIFT);
	return read(RADEON_CONFIG_APER_SIZE);
#else
	return 0;
#endif
}

/* 2D */

bool org_106power_R300Chip::pitchOffset(const AccelPixels *pixels, const AccelRect *rect, UInt32 *word, UInt32 *format) const
{
	if ((pixels->address & (fLayout.pixelsAlign - 1)) || (pixels->address >> 32) || (pixels->pitch & (fLayout.pitchAlign - 1)) ||
	    !pixels->pitch || pixels->pitch >> 6 > 0xff)
		return false;
	if (!rect->width || !rect->height || rect->width > 0x1fff || rect->height > 0x1fff || rect->x > 0x1fff - rect->width ||
	    rect->y > 0x1fff - rect->height)
		return false;
	switch (pixels->bytes) {
	case 1: *format = RADEON_GMC_DST_8BPP_CI; break;
	case 2: *format = RADEON_GMC_DST_16BPP; break;
	case 4: *format = RADEON_GMC_DST_32BPP; break;
	default: return false;
	}
	*word = (pixels->pitch >> 6) << 22 | (UInt32)(pixels->address >> 10);
	return true;
}

IOReturn org_106power_R300Chip::fill(const AccelPixels *to, const AccelRect *rect, UInt32 value)
{
	UInt32 place, format;

	if (!pitchOffset(to, rect, &place, &format))
		return kIOReturnBadArgument;
	if (!room(16))
		return kIOReturnNotResponding;
	out(PACKET3(PACKET3_PAINT_MULTI, 5));
	out(RADEON_GMC_DST_PITCH_OFFSET_CNTL | RADEON_GMC_BRUSH_SOLID_COLOR | format | RADEON_GMC_SRC_DATATYPE_COLOR | RADEON_ROP3_P |
		RADEON_GMC_CLR_CMP_CNTL_DIS | RADEON_GMC_WR_MSK_DIS);
	out(place);
	out(value);
	out(rect->x << 16 | rect->y);
	out(rect->width << 16 | rect->height);
	return kIOReturnSuccess;
}

IOReturn org_106power_R300Chip::copy(const AccelPixels *from, const AccelPixels *to, UInt32 fromX, UInt32 fromY, const AccelRect *rect)
{
	UInt32 source, target, format, fromFormat;
	AccelRect fromRect;

	fromRect.x = fromX;
	fromRect.y = fromY;
	fromRect.width = rect->width;
	fromRect.height = rect->height;
	if (!pitchOffset(to, rect, &target, &format) || !pitchOffset(from, &fromRect, &source, &fromFormat) || format != fromFormat)
		return kIOReturnBadArgument;
	if (!room(24))
		return kIOReturnNotResponding;
	out(PACKET3(PACKET3_BITBLT_MULTI, 9));
	out(RADEON_GMC_SRC_PITCH_OFFSET_CNTL | RADEON_GMC_DST_PITCH_OFFSET_CNTL | RADEON_GMC_SRC_CLIPPING | RADEON_GMC_DST_CLIPPING |
		RADEON_GMC_BRUSH_NONE | format | RADEON_GMC_SRC_DATATYPE_COLOR | RADEON_ROP3_S | RADEON_DP_SRC_SOURCE_MEMORY |
		RADEON_GMC_CLR_CMP_CNTL_DIS | RADEON_GMC_WR_MSK_DIS);
	out(source);
	out(target);
	out(0x1fff | 0x1fff << 16);
	out(0);
	out(0x1fff | 0x1fff << 16);
	out(fromX << 16 | fromY);
	out(rect->x << 16 | rect->y);
	out(rect->width << 16 | rect->height);
	/* what the next copy reads may be what this one wrote */
	outReg(RADEON_DSTCACHE_CTLSTAT, RADEON_RB2D_DC_FLUSH_ALL);
	outReg(RADEON_WAIT_UNTIL, RADEON_WAIT_2D_IDLECLEAN | RADEON_WAIT_HOST_IDLECLEAN | RADEON_WAIT_DMA_GUI_IDLE);
	return kIOReturnSuccess;
}

/* a client's commands */

struct R300Check {
	UInt32 *words;
	UInt32 count, next;		/* next: the packet after the one looked at, where its relocations are */
	const AccelRange *ranges;
	UInt32 rangeCount, where;
	const char *why;
};

/* The relocation that follows: a NOP packet whose word is four times the range's number, as Linux's users write it. */
static const AccelRange *nextRange(struct R300Check *c, UInt32 at)
{
	UInt32 number;

	c->where = at;
	if (c->next + 1 >= c->count || PACKET_TYPE(c->words[c->next]) != 3 || PACKET3_OPCODE(c->words[c->next]) != PACKET3_NOP) {
		c->why = "no relocation follows";
		return 0;
	}
	number = c->words[c->next + 1] / 4;
	if (c->next + PACKET_COUNT(c->words[c->next]) + 2 > c->count) {
		c->why = "the relocation passes the end";
		return 0;
	}
	if (number >= c->rangeCount) {
		c->why = "the relocation names no buffer of the call";
		return 0;
	}
	c->next += PACKET_COUNT(c->words[c->next]) + 2;
	return &c->ranges[number];
}

static bool relocate(struct R300Check *c, UInt32 at, UInt32 kept)
{
	const AccelRange *range = nextRange(c, at);
	UInt32 value = c->words[at];

	if (!range)
		return false;
	if ((value & ~kept) >= range->size) {
		c->why = "the place lies beyond the buffer";
		return false;
	}
	c->words[at] = (value & kept) | (UInt32)((value & ~kept) + range->address);
	return true;
}

static bool checkRegister(struct R300Check *c, UInt32 at, UInt32 reg)
{
	UInt32 value = c->words[at];
	const AccelRange *range;

	c->where = at;
	if (reg >= R300_TX_OFFSET_0 && reg < R300_TX_OFFSET_0 + 16 * 4)
		return relocate(c, at, 31);	/* the low five bits: tiling and byte order */
	switch (reg) {
	case RADEON_SRC_PITCH_OFFSET:
	case RADEON_DST_PITCH_OFFSET:
		range = nextRange(c, at);
		if (!range)
			return false;
		if ((UInt64)(value & 0x3fffff) << 10 >= range->size) {
			c->why = "the place lies beyond the buffer";
			return false;
		}
		c->words[at] = (value & 0xffc00000) | ((value & 0x3fffff) + (UInt32)(range->address >> 10));
		return true;
	case R300_RB3D_COLOROFFSET0:
	case R300_RB3D_COLOROFFSET0 + 4:
	case R300_RB3D_COLOROFFSET0 + 8:
	case R300_RB3D_COLOROFFSET0 + 12:
	case R300_ZB_DEPTHOFFSET:
	case R300_ZB_ZPASS_ADDR:
	case R300_RB3D_AARESOLVE_OFFSET:
		return relocate(c, at, 0);
	case R300_RB3D_CCTL:
		if (!(value & (1 << 10)))
			return true;
		c->why = "the colour mask memory is not given to clients";
		return false;
	case R300_SC_HYPERZ_EN:
		c->words[at] = value & ~1;
		return true;
	case R300_ZB_BW_CNTL:
		if (!(value & R300_HYPERZ_BITS))
			return true;
		c->why = "HyperZ is not given to clients";
		return false;
	case R300_ZB_MASK_OFFSET:
	case R300_ZB_ZMASK_PITCH:
	case R300_ZB_HIZ_OFFSET:
	case R300_ZB_HIZ_PITCH:
		if (!value)
			return true;
		c->why = "HyperZ is not given to clients";
		return false;
	case R300_RB3D_COLORPITCH0:
	case R300_RB3D_COLORPITCH0 + 4:
	case R300_RB3D_COLORPITCH0 + 8:
	case R300_RB3D_COLORPITCH0 + 12:
	case 0x2084: case 0x20b4: case 0x2134:			/* VAP_VF_CNTL, VAP_VTX_SIZE, VAP_VF_MAX_VTX_INDX */
	case R300_RE_SCISSORS_BR:
	case 0x4104:						/* TX_ENABLE */
	case 0x4e04: case 0x4e0c:				/* RB3D_BLENDCNTL, RB3D_COLOR_CHANNEL_MASK */
	case 0x4e84: case 0x4e88:				/* RB3D_AARESOLVE_PITCH, RB3D_AARESOLVE_CTL */
	case 0x4f00: case 0x4f10: case 0x4f24:			/* ZB_CNTL, ZB_FORMAT, ZB_DEPTHPITCH */
		return true;
	}
	if ((reg >= 0x4400 && reg < 0x4440) || (reg >= 0x4480 && reg < 0x4540))	/* TX_FILTER0, TX_SIZE, TX_FORMAT, TX_PITCH */
		return true;
	if (reg >= 0x44c0 && reg < 0x4500)
		return true;
	c->why = "a register clients may not write";
	return false;
}

static bool checkPacket0(struct R300Check *c, UInt32 at, UInt32 header)
{
	UInt32 reg = PACKET0_REG(header), count = PACKET_COUNT(header) + 1, i;

	for (i = 0; i < count; i++) {
		UInt32 word = reg >> 7;

		c->where = at + 1 + i;
		if (word >= sizeof(r300Checked) / sizeof(r300Checked[0])) {
			c->why = "a register clients may not write";
			return false;
		}
		if ((r300Checked[word] >> ((reg >> 2) & 31) & 1) && !checkRegister(c, at + 1 + i, reg))
			return false;
		if (!PACKET0_ONE_REG(header))
			reg += 4;
	}
	return true;
}

static bool checkPacket3(struct R300Check *c, UInt32 at, UInt32 header)
{
	UInt32 body = at + 1, count = PACKET_COUNT(header) + 1, arrays, i;

	c->where = at;
	switch (PACKET3_OPCODE(header)) {
	case PACKET3_NOP:
		return true;
	case PACKET3_3D_LOAD_VBPNTR:
		/* the number of arrays, then for each two a word of sizes and two places; for an odd last one a word and a place */
		arrays = c->words[body] & 0x1f;
		if (arrays > 16 || count < 1 + arrays / 2 * 3 + (arrays & 1) * 2) {
			c->why = "a wrong number of vertex arrays";
			return false;
		}
		for (i = 0; i < arrays; i++)
			if (!relocate(c, body + 1 + i / 2 * 3 + 1 + (i & 1), 0))
				return false;
		return true;
	case PACKET3_INDX_BUFFER:
		if (count < 3) {
			c->why = "a short packet";
			return false;
		}
		return relocate(c, body + 1, 0);
	case PACKET3_3D_DRAW_IMMD:
	case PACKET3_3D_DRAW_IMMD_2:
		i = PACKET3_OPCODE(header) == PACKET3_3D_DRAW_IMMD ? 1 : 0;
		if (count > i && (c->words[body + i] >> 4 & 3) == 3)
			return true;
		c->why = "an immediate draw without its vertices in the stream";
		return false;
	case PACKET3_3D_DRAW_VBUF:
	case PACKET3_3D_DRAW_VBUF_2:
	case PACKET3_3D_DRAW_INDX:
	case PACKET3_3D_DRAW_INDX_2:
		return true;
	}
	c->why = "a packet clients may not send";
	return false;
}

IOReturn org_106power_R300Chip::checkCommands(UInt32 *words, UInt32 count, const AccelRange *ranges, UInt32 rangeCount,
	UInt32 *where, const char **why)
{
	struct R300Check c;
	UInt32 at = 0;
	bool good = true;

	c.words = words;
	c.count = count;
	c.ranges = ranges;
	c.rangeCount = rangeCount;
	c.why = 0;
	c.where = 0;
	while (good && at < count) {
		UInt32 header = words[at];

		if (PACKET_TYPE(header) == 2) {
			at++;
			continue;
		}
		c.where = at;
		c.next = at + PACKET_COUNT(header) + 2;
		if (c.next > count || PACKET_TYPE(header) == 1) {
			c.why = PACKET_TYPE(header) == 1 ? "an unknown packet" : "the packet passes the end";
			break;
		}
		good = PACKET_TYPE(header) == 0 ? checkPacket0(&c, at, header) : checkPacket3(&c, at, header);
		at = c.next;
	}
	*where = c.where;
	*why = c.why;
	return c.why ? kIOReturnNotPermitted : kIOReturnSuccess;
}
