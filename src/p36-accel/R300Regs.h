/*
 * Registers and packets of the Radeon R300 this driver uses, with the names and values of Linux's radeon driver
 * (drivers/gpu/drm/radeon/radeon_reg.h, r100d.h, r300_reg.h, r300d.h).
 *
 * Copyright 2000 ATI Technologies Inc., Markham, Ontario, and VA Linux Systems Inc., Fremont, California.
 * Copyright 2008 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 * Copyright 2009 Jerome Glisse.
 * Copyright (C) 2004-2005 Nicolai Haehnle et al.
 * SPDX-License-Identifier: MIT
 */
#ifndef R300_REGS_H
#define R300_REGS_H

#define RADEON_BUS_CNTL			0x0030
#define  RADEON_BUS_MASTER_DIS		(1u << 6)
#define RADEON_CONFIG_MEMSIZE		0x00f8
#define RADEON_CONFIG_APER_SIZE		0x0108
#define RADEON_HOST_PATH_CNTL		0x0130
#define  RADEON_HDP_READ_BUFFER_INVALIDATE (1u << 27)
#define RADEON_MC_FB_LOCATION		0x0148
#define RADEON_MC_AGP_LOCATION		0x014c
#define RADEON_AGP_BASE_2		0x015c
#define RADEON_AGP_BASE			0x0170
#define RADEON_AIC_CNTL			0x01d0
#define  RADEON_PCIGART_TRANSLATE_EN	(1u << 0)
#define  RADEON_DIS_OUT_OF_PCI_GART_ACCESS (1u << 1)
#define RADEON_AIC_PT_BASE		0x01d8
#define RADEON_AIC_LO_ADDR		0x01dc
#define RADEON_AIC_HI_ADDR		0x01e0
#define RADEON_CP_RB_BASE		0x0700
#define RADEON_CP_RB_CNTL		0x0704
#define  RADEON_BUF_SWAP_32BIT		(2u << 16)
#define  RADEON_RB_NO_UPDATE		(1u << 27)
#define  RADEON_RB_RPTR_WR_ENA		(1u << 31)
#define RADEON_CP_RB_RPTR_ADDR		0x070c
#define RADEON_CP_RB_RPTR		0x0710
#define RADEON_CP_RB_WPTR		0x0714
#define RADEON_CP_RB_WPTR_DELAY		0x0718
#define RADEON_CP_RB_RPTR_WR		0x071c
#define RADEON_CP_IB_BASE		0x0738
#define RADEON_CP_CSQ_CNTL		0x0740
#define  RADEON_CSQ_PRIBM_INDBM		(4u << 28)
#define RADEON_CP_CSQ_MODE		0x0744
#define RADEON_SCRATCH_UMSK		0x0770
#define RADEON_SCRATCH_ADDR		0x0774
#define RADEON_CP_ME_RAM_ADDR		0x07d4
#define RADEON_CP_ME_RAM_DATAH		0x07dc
#define RADEON_CP_ME_RAM_DATAL		0x07e0
#define RADEON_SURFACE_CNTL		0x0b00
#define  RADEON_NONSURF_AP0_SWP_SHIFT	20
#define  RADEON_NONSURF_AP1_SWP_SHIFT	22
#define  RADEON_NONSURF_SWP_MASK	3u
#define  RADEON_NONSURF_SWP_32BPP	2u
#define RADEON_RBBM_STATUS		0x0e40
#define  RADEON_RBBM_ACTIVE		(1u << 31)
#define RADEON_SRC_PITCH_OFFSET		0x1428
#define RADEON_DST_PITCH_OFFSET		0x142c
#define RADEON_SCRATCH_REG0		0x15e0
#define R300_DST_PIPE_CONFIG		0x170c
#define  R300_PIPE_AUTO_CONFIG		(1u << 31)
#define RADEON_DSTCACHE_CTLSTAT		0x1714
#define  RADEON_RB2D_DC_FLUSH_ALL	0xfu
#define RADEON_WAIT_UNTIL		0x1720
#define  RADEON_WAIT_DMA_GUI_IDLE	(1u << 9)
#define  RADEON_WAIT_2D_IDLECLEAN	(1u << 16)
#define  RADEON_WAIT_3D_IDLECLEAN	(1u << 17)
#define  RADEON_WAIT_HOST_IDLECLEAN	(1u << 18)
#define RADEON_ISYNC_CNTL		0x1724
#define  RADEON_ISYNC_ALL		0x33u	/* ANY2D_IDLE3D, ANY3D_IDLE2D, WAIT_IDLEGUI, CPSCRATCH_IDLEGUI */

#define R300_GB_ENABLE			0x4008
#define R300_GB_MSPOS0			0x4010
#define R300_GB_MSPOS1			0x4014
#define R300_GB_TILE_CONFIG		0x4018
#define  R300_ENABLE_TILING		(1u << 0)
#define  R300_PIPE_COUNT_R300		(3u << 1)
#define  R300_TILE_SIZE_16		(1u << 4)
#define R300_GB_SELECT			0x401c
#define R300_GB_AA_CONFIG		0x4020
#define R300_GB_Z_PEQ_CONFIG		0x4028
#define R300_GA_ENHANCE			0x4274
#define R300_GA_POLY_MODE		0x4288
#define R300_GA_ROUND_MODE		0x428c
#define R300_SC_HYPERZ_EN		0x43a4
#define R300_RE_SCISSORS_TL		0x43e0
#define R300_RE_SCISSORS_BR		0x43e4
#define R300_TX_OFFSET_0		0x4540
#define R300_RB3D_CCTL			0x4e00
#define R300_RB3D_COLOROFFSET0		0x4e28
#define R300_RB3D_COLORPITCH0		0x4e38
#define R300_RB3D_DSTCACHE_CTLSTAT	0x4e4c
#define  R300_RB3D_DC_FLUSH		(2u << 0)
#define  R300_RB3D_DC_FREE		(2u << 2)
#define R300_RB3D_AARESOLVE_OFFSET	0x4e80
#define R300_ZB_ZCACHE_CTLSTAT		0x4f18
#define  R300_ZC_FLUSH			(1u << 0)
#define  R300_ZC_FREE			(1u << 1)
#define R300_ZB_BW_CNTL			0x4f1c
#define  R300_HYPERZ_BITS		0x1du	/* HIZ, FAST_FILL, RD_COMP and WR_COMP enable */
#define R300_ZB_DEPTHOFFSET		0x4f20
#define R300_ZB_MASK_OFFSET		0x4f30
#define R300_ZB_ZMASK_PITCH		0x4f34
#define R300_ZB_HIZ_OFFSET		0x4f44
#define R300_ZB_HIZ_PITCH		0x4f54
#define R300_ZB_ZPASS_ADDR		0x4f5c

/*
 * The exchange of bytes the 2D engine applies to a source in system memory: 0 none, 2 of a 32-bit word. Not in Linux's headers;
 * Apple's driver writes 0 before it copies byte arrays and 2 before big-endian pixels.
 */
#define R300_2D_SOURCE_SWAP		0x15d4

/* 2D packets: the DP_GUI_MASTER_CNTL word */
#define RADEON_GMC_SRC_PITCH_OFFSET_CNTL (1u << 0)
#define RADEON_GMC_DST_PITCH_OFFSET_CNTL (1u << 1)
#define RADEON_GMC_SRC_CLIPPING		(1u << 2)
#define RADEON_GMC_DST_CLIPPING		(1u << 3)
#define RADEON_GMC_BRUSH_SOLID_COLOR	(13u << 4)
#define RADEON_GMC_BRUSH_NONE		(15u << 4)
#define RADEON_GMC_DST_8BPP_CI		(2u << 8)
#define RADEON_GMC_DST_16BPP		(4u << 8)
#define RADEON_GMC_DST_32BPP		(6u << 8)
#define RADEON_GMC_SRC_DATATYPE_COLOR	(3u << 12)
#define RADEON_ROP3_S			0x00cc0000u
#define RADEON_ROP3_P			0x00f00000u
#define RADEON_DP_SRC_SOURCE_MEMORY	(2u << 24)
#define RADEON_GMC_CLR_CMP_CNTL_DIS	(1u << 28)
#define RADEON_GMC_WR_MSK_DIS		(1u << 30)

/* packets of the command processor */
#define PACKET0(reg, words)	((((UInt32)(words) - 1) << 16) | ((UInt32)(reg) >> 2))
#define PACKET2			0x80000000u
#define PACKET3(op, words)	(0xc0000000u | (((UInt32)(words) - 1) << 16) | ((UInt32)(op) << 8))
#define PACKET_TYPE(h)		((h) >> 30)
#define PACKET_COUNT(h)		(((h) >> 16) & 0x3fff)
#define PACKET0_REG(h)		(((h) & 0x1fff) << 2)
#define PACKET0_ONE_REG(h)	(((h) >> 15) & 1)
#define PACKET3_OPCODE(h)	(((h) >> 8) & 0xff)
#define PACKET3_NOP		0x10
#define PACKET3_3D_DRAW_VBUF	0x28
#define PACKET3_3D_DRAW_IMMD	0x29
#define PACKET3_3D_DRAW_INDX	0x2a
#define PACKET3_3D_LOAD_VBPNTR	0x2f
#define PACKET3_3D_CLEAR_ZMASK	0x32
#define PACKET3_INDX_BUFFER	0x33
#define PACKET3_3D_DRAW_VBUF_2	0x34
#define PACKET3_3D_DRAW_IMMD_2	0x35
#define PACKET3_3D_DRAW_INDX_2	0x36
#define PACKET3_3D_CLEAR_HIZ	0x37
#define PACKET3_3D_CLEAR_CMASK	0x38
#define PACKET3_PAINT_MULTI	0x9a
#define PACKET3_BITBLT_MULTI	0x9b

#endif
