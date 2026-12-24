/*
 * The Radeon R300 below the accelerator (R300Chip.h).
 *
 * The order of register writes, the packets of fence, copy and ring start and the register rules of checkCommands() are those
 * of Linux's radeon driver: drivers/gpu/drm/radeon/r100.c (r100_pci_gart_enable, r100_cp_init, r100_cp_load_microcode,
 * r100_cp_disable, r100_copy_blit, r100_cs_parse_packet0, r100_packet3_load_vbpntr, r100_reloc_pitch_offset), r300.c
 * (r300_ring_start, r300_mc_program, r300_fence_ring_emit, r300_packet0_check, r300_packet3_check) and radeon_cs.c; the sizes of
 * colour, depth, texture and vertex buffers against a draw follow r100_cs_track_check and r100_cs_track_texture_check there; the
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

void org_106power_AccelChip::free()
{
	fBus.close();
	OSObject::free();
}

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
	fBus.open(card, 32);	/* an entry of the page table is a 32-bit address */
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
		/* AccelMemory gives no address beyond the 32 bits asked for in setUp() */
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

	fTable = org_106power_AccelMemory::withCapacity(bus(), tablePages * 4, true);
	fRingMemory = org_106power_AccelMemory::withCapacity(bus(), kRingWords * 4, false);
	fFenceMemory = org_106power_AccelMemory::withCapacity(bus(), kAccelPageBytes, false);
	fNothing = org_106power_AccelMemory::withCapacity(bus(), kAccelPageBytes, false);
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

/*
 * a client's commands
 *
 * Every draw is held against the buffers the stream has named: colour and depth buffers up to the scissor's corner, each enabled
 * texture with all its levels, vertices up to the greatest index, the resolve's target. The card keeps what an earlier stream
 * wrote, so what this one has not written counts as the worst it can be. The rules begin as those of Linux's r100_cs_track_check
 * and are closer where that one lets something pass: tiles, the stencil, samples, the scissor's first corner, the 2D engine.
 */

struct R300Place {
	UInt64 left;			/* bytes from the place to its buffer's end */
	bool given;
};

struct R300Texture {
	struct R300Place place;
	UInt32 offset, filter, format0, format1, format2;	/* the registers' words */
	UInt8 written;			/* a bit for format0, format1, format2 */
};

struct R300Check {
	UInt32 *words;
	UInt32 count, next;		/* next: the packet after the one looked at, where its relocations are */
	const AccelRange *ranges;
	UInt32 rangeCount, where;
	const char *why;

	UInt32 first, last;		/* the scissor's corners */
	UInt32 colors, colorPitch[4], channels, samples;
	struct R300Place color[4], depth, resolve;
	bool blendReads, clearsByDepth, depthUsed, resolves;
	UInt32 depthFormat, depthPitch, resolvePitch;
	UInt32 textures;		/* a bit for each enabled one */
	struct R300Texture texture[16];
	UInt32 arrays, vertexWords, greatestIndex;
	struct { struct R300Place place; UInt32 words, stride; } array[16];
	UInt32 gui, target, targetPitch, corner;	/* the 2D engine's: control, bytes left, bytes a line, y << 16 | x */
	bool targetGiven, cornerGiven;
};

enum { kR300Border = 1440 };		/* what the scissor's coordinates are ahead of the pixels' */

static bool refuse(struct R300Check *c, const char *why)
{
	c->why = why;
	return false;
}

static UInt64 roundUp(UInt64 value, UInt32 to)
{
	return (value + to - 1) / to * to;
}

/* The bytes of a level or buffer: tiles are 32 bytes, a large tile eight by eight of them. False: the card has no such tile. */
static bool surfaceSize(UInt64 width, UInt64 height, UInt32 bytes, UInt32 micro, bool macro, UInt64 *size)
{
	UInt32 tileWidth, tileHeight;

	if (micro == 0)
		tileWidth = 32 / bytes, tileHeight = 1;
	else if (micro == 1 && bytes <= 8)
		tileWidth = bytes <= 2 ? 8 : 16 / bytes, tileHeight = bytes == 1 ? 4 : 2;
	else if (micro == 2 && bytes == 2)
		tileWidth = 4, tileHeight = 4;
	else
		return false;
	if (macro)
		tileWidth *= 8, tileHeight *= 8;
	*size = roundUp(width, tileWidth) * roundUp(height, tileHeight) * bytes;
	return true;
}

static bool fits(struct R300Check *c, const struct R300Place *place, UInt32 pitch, UInt32 bytes, UInt32 layout, UInt32 samples,
	const char *none, const char *small)
{
	UInt32 lines = (c->last >> 13 & 0x1fff) + 1 - kR300Border, columns = (c->last & 0x1fff) + 1 - kR300Border;
	UInt64 size;

	if (!place->given)
		return refuse(c, none);
	if (columns > pitch || !surfaceSize(pitch, lines, bytes, layout >> 17 & 3, layout >> 16 & 1, &size) ||
	    size * samples > place->left)
		return refuse(c, small);
	return true;
}

static UInt32 colorBytes(UInt32 pitch)
{
	static const UInt8 bytes[16] = { 0, 0, 0, 2, 2, 0, 4, 16, 0, 1, 8, 1, 1, 2, 0, 2 };

	return bytes[pitch >> 21 & 15];
}

static bool checkTexture(struct R300Check *c, const struct R300Texture *t)
{
	/* bytes of a pixel; of a block with bit 7 */
	static const UInt8 formats[32] = {
		1, 2, 1, 2, 4, 1, 2, 2, 4, 4, 2, 2, 4, 4, 8, 0x88, 0x90, 0x90, 2, 0, 2, 2, 0, 0, 2, 4, 8, 4, 8, 16, 0, 0
	};
	UInt32 bytes = formats[t->format1 & 31], kind = t->format1 >> 25 & 3, levels = t->format0 >> 26 & 15, level;
	UInt32 micro = t->offset >> 3 & 3, tileWidth, tileHeight, height = (t->format0 >> 11 & 0x7ff) + 1;
	bool pitched = t->format0 >> 31, macro = t->offset >> 2 & 1;
	UInt32 width = pitched ? (t->format2 & 0x3fff) + 1 : (t->format0 & 0x7ff) + 1, wrap = t->filter >> 3 & 7;
	UInt64 total = 0, size;

	if (!t->place.given)
		return refuse(c, "a texture without a buffer");
	if ((t->written & 3) != 3 || (pitched && !(t->written & 4)))
		return refuse(c, "a texture without its size");
	if (!bytes || kind == 3 || ((bytes & 0x80) && (micro || macro)))
		return refuse(c, "a texture's format is unknown");
	/* the card finds the lines of a level by shifts, unless the texture ends at its edge */
	if (!pitched)
		while (width & (width - 1))
			width += width & -width;
	if (levels || kind || !(wrap == 2 || wrap == 4 || wrap == 6))
		while (height & (height - 1))
			height += height & -height;
	tileWidth = micro == 0 ? 256 / (bytes & 0x7f) : micro == 1 ? (bytes <= 2 ? 64 : 128 / bytes) : 32;
	tileHeight = micro == 0 ? 8 : micro == 1 ? (bytes == 1 ? 32 : 16) : 32;
	for (level = 0; level <= levels; level++) {
		UInt32 w = width >> level, h = height >> level, d = kind == 1 ? (1u << (t->format0 >> 22 & 15)) >> level : 1;

		w = w ? w : 1, h = h ? h : 1, d = d ? d : 1;
		if (bytes & 0x80)
			size = roundUp((UInt64)((w + 3) / 4) * (bytes & 0x7f), 32) * ((h + 3) / 4);
		else if (!surfaceSize(w, h, bytes, micro, macro && w > tileWidth && h > tileHeight, &size))
			return refuse(c, "a texture's tiles are unknown");
		total += size * d;
	}
	if (total * (kind == 2 ? 6 : 1) > t->place.left)
		return refuse(c, "a texture larger than its buffer");
	return true;
}

/* A draw whose control word is at `at`; `inStream`: the words of its vertices, or of its indices, in the packet. */
static bool checkDraw(struct R300Check *c, UInt32 at, UInt32 inStream)
{
	UInt32 control = c->words[at], walk = control >> 4 & 3, vertices = control >> 16, i;
	UInt32 colors = c->channels || c->blendReads || c->clearsByDepth ? c->colors : 0, bytes;

	c->where = at;
	if ((c->first & 0x1fff) < kR300Border || (c->first >> 13 & 0x1fff) < kR300Border)
		return refuse(c, "the scissor begins before the first pixel");
	if ((c->last & 0x1fff) < kR300Border || (c->last >> 13 & 0x1fff) < kR300Border)
		return refuse(c, "the scissor ends before the first pixel");
	for (i = 0; i < colors; i++) {
		if (!(bytes = colorBytes(c->colorPitch[i])))
			return refuse(c, "a colour buffer's format is unknown");
		if (!fits(c, &c->color[i], c->colorPitch[i] & 0x3ffe, bytes, c->colorPitch[i], c->samples, "a colour buffer is missing",
		    "a colour buffer smaller than the scissor"))
			return false;
	}
	if (c->depthUsed) {
		if (c->depthFormat > 2)
			return refuse(c, "the depth buffer's format is unknown");
		if (!fits(c, &c->depth, c->depthPitch & 0x3ffc, c->depthFormat == 2 ? 4 : 2, c->depthPitch, c->samples,
		    "the depth buffer is missing", "a depth buffer smaller than the scissor"))
			return false;
	}
	if (c->resolves) {
		if (!(bytes = colorBytes(c->colorPitch[0])))
			return refuse(c, "a colour buffer's format is unknown");
		if (!fits(c, &c->resolve, c->resolvePitch & 0x3ffe, bytes, c->colorPitch[0], 1, "the resolve has no buffer",
		    "the resolve's buffer smaller than the scissor"))
			return false;
	}
	for (i = 0; i < 16; i++)
		if ((c->textures >> i & 1) && !checkTexture(c, &c->texture[i]))
			return false;
	if (control & 1 << 14)
		return refuse(c, "a draw this card does not have");
	if (walk == 3)
		return (UInt64)vertices * c->vertexWords == inStream ? true : refuse(c, "a wrong number of words for the vertices");
	if (walk == 0 || (walk == 2 && inStream))
		return refuse(c, "a draw without vertices");
	/* indices in the packet, of 32 or of 16 bits; the card itself holds every index at VAP_VF_MAX_VTX_INDX */
	if (inStream && inStream != (control & 1 << 11 ? vertices : (vertices + 1) / 2))
		return refuse(c, "a wrong number of words for the indices");
	if (walk == 2 && !vertices)
		return true;
	for (i = 0; i < c->arrays; i++) {
		UInt64 most = walk == 1 ? c->greatestIndex : vertices - 1;

		if (!c->array[i].place.given)
			return refuse(c, "a vertex array is missing");
		if ((most * c->array[i].stride + c->array[i].words) * 4 > c->array[i].place.left)
			return refuse(c, "vertices beyond their buffer");
	}
	return true;
}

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

/*
 * The 2D engine: a client may fill rectangles of one colour in a buffer it names, no more; copies are the accelerator's own. A
 * rectangle starts with the write of its size.
 */
static bool check2D(struct R300Check *c, UInt32 at, UInt32 reg)
{
	UInt32 value = c->words[at], bytes, x, y;
	const AccelRange *range;
	UInt64 place;

	c->where = at;
	switch (reg) {
	case RADEON_DST_PITCH_OFFSET:
		range = nextRange(c, at);
		if (!range)
			return false;
		place = (UInt64)(value & 0x3fffff) << 10;
		if (place >= range->size)
			return refuse(c, "the place lies beyond the buffer");
		if (value >> 30)
			return refuse(c, "tiles are not given to clients of the 2D engine");
		c->targetGiven = true;
		c->target = range->size - place > 0xffffffff ? 0xffffffff : (UInt32)(range->size - place);
		c->targetPitch = (value >> 22 & 0xff) * 64;
		c->words[at] = (value & 0xffc00000) | ((value & 0x3fffff) + (UInt32)(range->address >> 10));
		return true;
	case 0x146c:						/* DP_GUI_MASTER_CNTL */
		c->gui = value;
		return true;
	case 0x1438:						/* DST_Y_X */
		c->corner = value;
		c->cornerGiven = true;
		return true;
	case 0x1598:						/* DST_WIDTH_HEIGHT */
		bytes = (c->gui >> 8 & 15) == 2 ? 1 : (c->gui >> 8 & 15) == 4 ? 2 : (c->gui >> 8 & 15) == 6 ? 4 : 0;
		if (!bytes || (c->gui & (RADEON_GMC_DST_PITCH_OFFSET_CNTL | 15 << 4 | 0xff << 16)) !=
		    (RADEON_GMC_DST_PITCH_OFFSET_CNTL | RADEON_GMC_BRUSH_SOLID_COLOR | RADEON_ROP3_P))
			return refuse(c, "the 2D engine only fills for clients");
		if (!c->targetGiven || !c->cornerGiven)
			return refuse(c, "a rectangle without its place");
		c->cornerGiven = false;				/* the engine moves it */
		x = c->corner & 0xffff, y = c->corner >> 16;
		if (x > 0x1fff || y > 0x1fff || (value >> 16) > 0x1fff || (value & 0xffff) > 0x1fff)
			return refuse(c, "a rectangle beyond the buffer");
		x = (x + (value >> 16)) * bytes, y += value & 0xffff;
		if (x > c->targetPitch || (UInt64)y * c->targetPitch > c->target)
			return refuse(c, "a rectangle beyond the buffer");
		return true;
	case 0x1474: case 0x1478: case 0x147c: case 0x1480: case 0x1484:	/* the brush */
	case 0x15c0: case 0x15c4: case 0x15c8: case 0x15cc:			/* CLR_CMP */
	case 0x15d8: case 0x15dc: case 0x16cc:					/* DP_SRC_FRGD_CLR, DP_SRC_BKGD_CLR, DP_WRITE_MSK */
	case 0x16e8: case 0x16ec: case 0x16f0: case 0x16f4:			/* the scissors */
		return true;
	}
	return refuse(c, "a register clients may not write");
}

static bool relocate(struct R300Check *c, UInt32 at, UInt32 kept, struct R300Place *place)
{
	const AccelRange *range = nextRange(c, at);
	UInt32 value = c->words[at];

	if (!range)
		return false;
	if ((value & ~kept) >= range->size)
		return refuse(c, "the place lies beyond the buffer");
	place->given = true;
	place->left = range->size - (value & ~kept);
	c->words[at] = (value & kept) | (UInt32)((value & ~kept) + range->address);
	return true;
}

static bool checkRegister(struct R300Check *c, UInt32 at, UInt32 reg)
{
	UInt32 value = c->words[at], i = reg >> 2 & 15;
	struct R300Place place;

	c->where = at;
	if (reg >= R300_TX_OFFSET_0 && reg < R300_TX_OFFSET_0 + 16 * 4) {
		c->texture[i].offset = value;
		return relocate(c, at, 31, &c->texture[i].place);	/* the low five bits: tiling and byte order */
	}
	if (reg >= 0x4400 && reg < 0x4440) {				/* TX_FILTER0 */
		c->texture[i].filter = value;
		return true;
	}
	if (reg >= 0x4480 && reg < 0x44c0) {				/* TX_FORMAT0 */
		c->texture[i].format0 = value;
		c->texture[i].written |= 1;
		return true;
	}
	if (reg >= 0x44c0 && reg < 0x4500) {				/* TX_FORMAT1 */
		c->texture[i].format1 = value;
		c->texture[i].written |= 2;
		return true;
	}
	if (reg >= 0x4500 && reg < 0x4540) {				/* TX_FORMAT2 */
		c->texture[i].format2 = value;
		c->texture[i].written |= 4;
		return true;
	}
	switch (reg) {
	case R300_RB3D_COLOROFFSET0:
	case R300_RB3D_COLOROFFSET0 + 4:
	case R300_RB3D_COLOROFFSET0 + 8:
	case R300_RB3D_COLOROFFSET0 + 12:
		return relocate(c, at, 0, &c->color[(reg - R300_RB3D_COLOROFFSET0) / 4]);
	case R300_RB3D_COLORPITCH0:
	case R300_RB3D_COLORPITCH0 + 4:
	case R300_RB3D_COLORPITCH0 + 8:
	case R300_RB3D_COLORPITCH0 + 12:
		c->colorPitch[(reg - R300_RB3D_COLORPITCH0) / 4] = value;
		return true;
	case R300_ZB_DEPTHOFFSET:
		return relocate(c, at, 0, &c->depth);
	case R300_RB3D_AARESOLVE_OFFSET:
		return relocate(c, at, 0, &c->resolve);
	case R300_ZB_ZPASS_ADDR:					/* each pipe writes its count there */
		return relocate(c, at, 0, &place) && (place.left >= 4 || refuse(c, "the place lies beyond the buffer"));
	case R300_RB3D_CCTL:
		c->colors = (value >> 5 & 3) + 1;
		return !(value & 1 << 10) || refuse(c, "the colour mask memory is not given to clients");
	case R300_SC_HYPERZ_EN:
		c->words[at] = value & ~1;
		return true;
	case R300_ZB_BW_CNTL:
		c->clearsByDepth = value >> 5 & 1;
		return !(value & R300_HYPERZ_BITS) || refuse(c, "HyperZ is not given to clients");
	case R300_ZB_MASK_OFFSET:
	case R300_ZB_ZMASK_PITCH:
	case R300_ZB_HIZ_OFFSET:
	case R300_ZB_HIZ_PITCH:
		return !value || refuse(c, "HyperZ is not given to clients");
	case R300_GB_AA_CONFIG:
		c->samples = !(value & 1) ? 1 : (value >> 1 & 3) == 3 ? 6 : (value >> 1 & 3) + 2;
		return true;
	case R300_RE_SCISSORS_TL:
		c->first = value;
		return true;
	case R300_RE_SCISSORS_BR:
		c->last = value;
		return true;
	case 0x20b4:							/* VAP_VTX_SIZE */
		c->vertexWords = value & 0x7f;
		return true;
	case 0x2134:							/* VAP_VF_MAX_VTX_INDX */
		c->greatestIndex = value & 0xffffff;
		return true;
	case 0x4104:							/* TX_ENABLE */
		c->textures = value & 0xffff;
		return true;
	case 0x4e04:							/* RB3D_BLENDCNTL: the buffer is read */
		c->blendReads = value >> 2 & 1;
		return true;
	case 0x4e0c:							/* RB3D_COLOR_CHANNEL_MASK */
		c->channels = value;
		return true;
	case 0x4e84:							/* RB3D_AARESOLVE_PITCH */
		c->resolvePitch = value;
		return true;
	case 0x4e88:							/* RB3D_AARESOLVE_CTL */
		c->resolves = value & 1;
		return true;
	case 0x4f00:							/* ZB_CNTL: stencil, depth, depth written */
		c->depthUsed = value & 7;
		return true;
	case 0x4f10:							/* ZB_FORMAT */
		c->depthFormat = value & 15;
		return true;
	case 0x4f24:							/* ZB_DEPTHPITCH */
		c->depthPitch = value;
		return true;
	}
	return refuse(c, "a register clients may not write");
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
		if (reg >= 0x1400 && reg < RADEON_DSTCACHE_CTLSTAT) {
			if (!check2D(c, at + 1 + i, reg))
				return false;
		} else if ((reg == R300_RE_SCISSORS_TL || reg == R300_GB_AA_CONFIG || (r300Checked[word] >> (reg >> 2 & 31) & 1)) &&
		    !checkRegister(c, at + 1 + i, reg))
			return false;
		if (!PACKET0_ONE_REG(header))
			reg += 4;
	}
	return true;
}

static bool checkPacket3(struct R300Check *c, UInt32 at, UInt32 header)
{
	UInt32 body = at + 1, count = PACKET_COUNT(header) + 1, arrays, i;
	struct R300Place place;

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
		c->arrays = arrays;
		for (i = 0; i < arrays; i++) {
			UInt32 sizes = c->words[body + 1 + i / 2 * 3] >> (i & 1) * 16;

			c->array[i].words = sizes & 0x7f;
			c->array[i].stride = sizes >> 8 & 0x7f;
			if (!relocate(c, body + 1 + i / 2 * 3 + 1 + (i & 1), 0, &c->array[i].place))
				return false;
		}
		return true;
	case PACKET3_INDX_BUFFER:
		if (count < 3) {
			c->why = "a short packet";
			return false;
		}
		if (c->words[body] != (1u << 31 | 0x2040 >> 2)) {	/* all to VAP_PORT_IDX0 */
			c->why = "indices for another register";
			return false;
		}
		if (!relocate(c, body + 1, 0, &place))
			return false;
		return (UInt64)c->words[body + 2] * 4 <= place.left || refuse(c, "indices beyond their buffer");
	case PACKET3_3D_DRAW_IMMD:			/* a word of the vertex format goes first, then the control word */
	case PACKET3_3D_DRAW_VBUF:
	case PACKET3_3D_DRAW_INDX:
		body++, count--;
		/* fall through */
	case PACKET3_3D_DRAW_IMMD_2:
	case PACKET3_3D_DRAW_VBUF_2:
	case PACKET3_3D_DRAW_INDX_2:
		if (!count)
			return refuse(c, "a short packet");
		return checkDraw(c, body, count - 1);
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

	bzero(&c, sizeof(c));
	c.words = words;
	c.count = count;
	c.ranges = ranges;
	c.rangeCount = rangeCount;
	/* what the stream does not write counts as the worst */
	c.colors = 4;
	c.channels = ~0u;
	c.samples = 6;
	c.blendReads = c.clearsByDepth = c.depthUsed = c.resolves = true;
	c.textures = 0xffff;
	c.arrays = 16;
	c.vertexWords = 0x7f;
	c.greatestIndex = 0xffffff;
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
