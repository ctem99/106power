/*
 * What the files taken from Firebrand's library name and this driver does not have: the stages after the display, and the chips of
 * other families. A stage says so and ends; the driver matches Oland alone and asks for no stage past the display, so nothing
 * here runs but what says that there is no power management and no sound. A stage that is brought in takes its lines away from here
 * and adds the library's files to build.sh.
 *
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#include "frb_dce12.h"
#include "frb_display.h"
#include "frb_psp.h"
#include "frb_soc15.h"
#include "frb_ucode.h"
#include "frb_uvd.h"

/* the memory's and the display's speeds are asked for only where power management runs */
#define SPEED(name)     uint32_t name(struct frb_device *adev, int low) { (void)adev; (void)low; return 0; }
#define STAGE(name)     int name(struct frb_device *adev) { frb_err(adev, #name " is not in this driver"); return -ENOSYS; }
#define NOTHING(name)   void name(struct frb_device *adev) { (void)adev; }
#define NO(name)        int name(struct frb_device *adev) { (void)adev; return 0; }
#define NO_GATING(name) void name(struct frb_device *adev, int gate) { (void)adev; (void)gate; }

/* the engines of this family and its power management */
STAGE(frb_gfx_v6_0_init)
STAGE(frb_si_dma_init)
STAGE(frb_uvd_v3_1_init)
STAGE(frb_pm_hw_init)
NO(frb_pm_enabled)
SPEED(frb_pm_get_sclk)
SPEED(frb_pm_get_mclk)
void frb_pm_compute_clocks(struct frb_device *adev, const struct amd_pp_display_configuration *cfg) { (void)adev; (void)cfg; }
NO_GATING(frb_gfx_v6_0_set_clockgating_state)
NO_GATING(frb_si_dma_set_clockgating_state)
int frb_gfx_v6_0_get_register_value(struct frb_device *adev, uint32_t se_num, uint32_t sh_num, uint32_t reg_offset,
				    uint32_t *value)
{
	return -ENOSYS;
}

/* sound over DisplayPort, which the driver does not ask for */
const struct frb_audio_regs frb_audio_regs_dce6;
void frb_audio_hw_init(struct frb_device *adev, struct frb_display *d) { (void)adev; (void)d; }
void frb_audio_fini(struct frb_device *adev, struct frb_display *d) { (void)adev; (void)d; }
void frb_audio_dp_enable(struct frb_device *adev, struct frb_display *d, int dig_encoder, bool enable) { (void)adev; }
int frb_audio_dp_mode_set(struct frb_device *adev, struct frb_display *d, uint8_t crtc_id, int dig_encoder,
			  const struct frb_mode *mode, const uint8_t *edid, size_t edid_len)
{
	return -ENOSYS;
}

/* other families */
void frb_soc15_flush_hdp(struct frb_device *adev) { (void)adev; }
int frb_dce12_dpcd_read(struct frb_device *adev, const struct frb_connector *c, uint32_t addr, uint8_t *buf, uint32_t size)
{
	return -ENOSYS;
}

int frb_dce12_dpcd_write(struct frb_device *adev, const struct frb_connector *c, uint32_t addr, const uint8_t *buf, uint32_t size)
{
	return -ENOSYS;
}

void frb_gmc_v9_0_flush_gpu_tlb(struct frb_device *adev, uint32_t vmid, uint32_t vmhub, uint32_t flush_type) { (void)adev; }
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
