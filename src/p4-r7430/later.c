/*
 * What the files taken from Firebrand's library name and this driver does not have: the stages after the posting, and the chips of
 * other families. A stage says so and ends; the driver matches Oland alone and asks for no stage past the posting, so nothing
 * here runs. A stage that is brought in takes its lines away from here and adds the library's files to build.sh.
 *
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#include "frb_display.h"
#include "frb_psp.h"
#include "frb_soc15.h"
#include "frb_ucode.h"
#include "frb_uvd.h"

#define STAGE(name)     int name(struct frb_device *adev) { frb_err(adev, #name " is not in this driver"); return -ENOSYS; }
#define NOTHING(name)   void name(struct frb_device *adev) { (void)adev; }
#define NO(name)        int name(struct frb_device *adev) { (void)adev; return 0; }
#define NO_GATING(name) void name(struct frb_device *adev, int gate) { (void)adev; (void)gate; }

/* the memory controller, the display, the engines of this family */
STAGE(frb_gmc_v6_0_sw_init)
STAGE(frb_gmc_v6_0_hw_init)
STAGE(frb_display_init)
STAGE(frb_gfx_v6_0_init)
STAGE(frb_si_dma_init)
STAGE(frb_uvd_v3_1_init)
STAGE(frb_pm_hw_init)
NO(frb_pm_enabled)
NOTHING(frb_display_dpm_changed)
NO_GATING(frb_gmc_v6_0_set_clockgating_state)
NO_GATING(frb_gfx_v6_0_set_clockgating_state)
NO_GATING(frb_si_dma_set_clockgating_state)
const struct frb_display_funcs frb_dce_v6_0_funcs;

int frb_fw_smc_name(char *buf, uint32_t n, enum amd_asic_type t, uint16_t device, uint8_t revision, int soft_key)
{
	return -ENOSYS;
}

int frb_ucode_parse(struct frb_device *adev, const char *name, const struct frb_fw *fw, struct frb_ucode *u)
{
	return -ENOSYS;
}

int frb_gfx_v6_0_get_register_value(struct frb_device *adev, uint32_t se_num, uint32_t sh_num, uint32_t reg_offset,
				    uint32_t *value)
{
	return -ENOSYS;
}

/* other families */
const struct frb_asic_funcs frb_cik_asic_funcs, frb_vi_asic_funcs, frb_soc15_asic_funcs;
STAGE(frb_atomfirmware_allocate_fb_scratch)
STAGE(frb_atomfirmware_get_clock_info)
STAGE(frb_soc15_common_hw_init)
STAGE(frb_soc15_stage_smu)
STAGE(frb_gmc_v9_0_sw_init)
STAGE(frb_gmc_v9_0_hw_init)
STAGE(frb_gfx_v9_0_init)
STAGE(frb_sdma_v4_0_init)
STAGE(frb_uvd_v7_0_init)
NO(frb_psp_v11_0_sos_alive)
NO(frb_sdma_v4_0_up)
NOTHING(frb_atomfirmware_scratch_regs_init)
NOTHING(frb_atomfirmware_survey)
NOTHING(frb_sdma_v4_0_late_init)
NO_GATING(frb_soc15_common_set_clockgating_state)
NO_GATING(frb_gmc_v9_0_set_clockgating_state)
NO_GATING(frb_gfx_v9_0_set_clockgating_state)
NO_GATING(frb_sdma_v4_0_set_clockgating_state)
