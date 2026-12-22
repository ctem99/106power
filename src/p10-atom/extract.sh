#!/bin/bash
# extract.sh <linux source tree> <out>: takes from Linux's radeon driver what atomrun is built of, into <out>.
# Whole files: atom.c (the interpreter) and its headers; only their #include lines are changed, so that kernel.h of this
# folder stands in for the kernel's. Parts of files, cut out between two named lines into driver.inc: the callers of the
# ROM's tables (atombios_crtc.c), the computation of the pixel clock's dividers (radeon_display.c) and their limits
# (radeon_clocks.c, into limits.inc), the ROM's clock and
# spread-spectrum tables and the scratch registers (radeon_atombios.c), and the definitions they use. A line that is not
# found, or found twice, ends it with an error. The files are AMD's under the MIT licence; none of them is kept here.
set -euo pipefail
r=$1/drivers/gpu/drm/radeon; o=$2
mkdir -p "$o"
for f in atom.c atom.h atom-names.h atom-bits.h atom-types.h atombios.h ObjectID.h radeon_family.h radeon_reg.h \
	r300_reg.h r500_reg.h r600_reg.h evergreen_reg.h ni_reg.h si_reg.h cik_reg.h pptable.h; do
  sed -e 's|^#include <.*>|/* & */|' -e 's|^#include "radeon.h"|/* & */|' "$r/$f" > "$o/$f"
done
cut_() { # file, pattern of the first line, pattern of the line after the last
  echo "/* $1 */"
  awk -v a="$2" -v z="$3" '
    !on && $0 ~ a { if (n++) exit 3; on = 1; print; next }
    on && $0 ~ z { on = 0; ends++ }
    on { print }
    END { if (n != 1 || on || ends != 1) exit 3 }' "$r/$1" ||
    { echo "extract: $1: not one part from \"$2\" to \"$3\"" >&2; exit 1; }
}
{
  cut_ radeon.h '^#define ASIC_IS_AVIVO' '^#define ASIC_IS_LOMBOK|^$'
  cut_ radeon_mode.h '^#define ENCODER_MODE_IS_DP' '^$'
  cut_ radeon_mode.h '^/[*] pll flags [*]/' '^struct radeon_i2c_chan'
  cut_ radeon_mode.h '^struct radeon_atom_ss \{' '^$'
} > "$o/defs.inc"
cut_ radeon_clocks.c '^\t/[*] pixel clocks [*]/' '^\t/[*] system clock [*]/' > "$o/limits.inc"
{
  cut_ radeon_atombios.c '^union firmware_info \{' '^union igp_info'
  cut_ radeon_atombios.c '^bool radeon_atom_get_clock_info' '^bool radeon_atombios_sideport_present'
  cut_ radeon_atombios.c '^union asic_ss_info \{' '^union lvds_info'
  cut_ radeon_atombios.c '^void radeon_atom_initialize_bios_scratch_regs' '^void radeon_save_bios_scratch_regs'
  cut_ radeon_display.c '^static void avivo_reduce_ratio' '^/[*] pre-avivo [*]/'
  cut_ atombios_crtc.c '^static void atombios_overscan_setup' '^static int dce4_crtc_do_set_base'
  cut_ atombios_crtc.c '^static u32 radeon_get_pll_use_mask' '^static void atombios_crtc_disable'
} > "$o/driver.inc"
# the names of the ROM's tables in the order of their numbers, as atombios.h has them; those of atom-names.h are older
cut_ atombios.h '^typedef struct _ATOM_MASTER_LIST_OF_COMMAND_TABLES' '^}ATOM_MASTER_LIST_OF_COMMAND_TABLES' |
  awk '$1 == "USHORT" { sub(/;.*/, "", $2); printf "\"%s\",\n", $2 }' > "$o/names.inc"
