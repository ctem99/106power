#!/bin/bash
# driverrun.sh OUT [ppc64 SYSROOT]: builds driverrun in OUT, for this machine or big-endian for ppc64 Linux (qemu-ppc64).
# It takes the C code of the driver Firebrand (commit 8e91246; FIREBRAND=<its tree>) into OUT/firebrand and marks there each
# register access and each call of a ROM table with its file and line; the code itself stays as it is. The big-endian
# build needs a C library for ppc64 Linux: SYSROOT is the unpacked Debian package libc6-dev-ppc64-cross.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
[ $# -ge 1 ] || { sed -n '2,5p' "$0" >&2; exit 2; }
mkdir -p "$1"; out=$(cd "$1" && pwd); target=${2:-}
FIREBRAND=${FIREBRAND:-/Volumes/osport/resources/soft/macosx/ppc/firebrand}
LINUX=${LINUX:-/Volumes/osport/resources/os/src/linux/linux}
CROSS=${CROSS:-/Volumes/osport/common/gcc-ppc64-arm64/bin/powerpc64-linux-gnu-gcc}
if [ ! -e "$out/firebrand/done" ]; then
  mkdir -p "$out/firebrand"
  cp -R "$FIREBRAND/amdgpu" "$FIREBRAND/shared" "$out/firebrand/"; chmod -R u+w "$out/firebrand"
  "$here/extract.sh" "$LINUX" "$out/linux"
  python3 - "$out/firebrand" <<'P'
import os, sys
os.chdir(sys.argv[1])
def change(path, *pairs):
    s = open(path).read()
    for old, new in pairs:
        if s.count(old) != 1: sys.exit(f"driverrun: {path}: not once: {old[:60]}")
        s = s.replace(old, new)
    open(path, "w").write(s)
rr, wr = "#define RREG32", "#define WREG32"
change("amdgpu/frb_device.h",
  (rr + "(reg)\t\tfrb_rreg(adev, (reg))", "void at_line(const char *, int);\n#define HERE at_line(__FILE__, __LINE__)\n"
                                         + rr + "(reg) (HERE, frb_rreg(adev, (reg)))"),
  (wr + "(reg, v)\t\tfrb_wreg(adev, (reg), (v))", wr + "(reg, v) do { uint32_t v_ = (v); HERE; frb_wreg(adev, (reg), v_); } while (0)"),
  (rr + "_NO_KIQ(reg)\tfrb_rreg(adev, (reg))", rr + "_NO_KIQ(reg) (HERE, frb_rreg(adev, (reg)))"),
  (wr + "_NO_KIQ(reg, v)\tfrb_wreg(adev, (reg), (v))", wr + "_NO_KIQ(reg, v) (HERE, frb_wreg(adev, (reg), (v)))"))
call = "int frb_ps_exec(struct frb_device *adev, int index, struct frb_ps *ps)"
change("amdgpu/frb_display.h", (call + ";", call + ";\nvoid at_call(const char *, int, int);\n"
  "#define frb_ps_exec(a, i, p) (at_call(__FILE__, __LINE__, (i)), (frb_ps_exec)((a), (i), (p)))"))
change("amdgpu/frb_atombios_conn.c", (call, call.replace("frb_ps_exec", "(frb_ps_exec)")))
change("shared/atom/atom.c",
  ("\tdebug_depth++;\n\twhile (1) {\n", "\ttable_begins(index, base);\n\tdebug_depth++;\n\twhile (1) {\n\t\ttable_at(ptr);\n"),
  ("free:\n", "free:\n\ttable_ends();\n"))
s = open("shared/atom/atom.c").read()
open("shared/atom/atom.c", "w").write("void table_begins(int, int); void table_at(int); void table_ends(void);\n" + s)
P
  # the sources of the kext's Makefile; the video decoder's parser comes from another project and is not needed
  sed -n '/^LIB_SRCS/,/^LIB_OBJS/p' "$FIREBRAND/kext/Firebrand/Makefile" | tr ' \t' '\n\n' |
    grep '\.c$' | grep -v h264 > "$out/firebrand/sources"
  touch "$out/firebrand/done"
fi
flags="-O1 -w -I$out/firebrand -I$out/firebrand/amdgpu -I$out/linux"
if [ "$target" = ppc64 ]; then
  lib=$3/usr/powerpc64-linux-gnu
  export C="$CROSS -mcpu=power8 -mabi=elfv1 -isystem $lib/include $flags" O=$out/ppc64
  link="-static -nostdlib $lib/lib/crt1.o $lib/lib/crti.o" last="-Wl,--start-group $lib/lib/libc.a -lgcc -Wl,--end-group $lib/lib/crtn.o"
else export C="${CC:-cc} $flags" O=$out/host; link= last=; fi
mkdir -p "$O"; cd "$out/firebrand"
xargs -P 3 -I{} sh -c 'o=$O/$(basename {} .c).o; [ "$o" -nt {} ] || $C -std=gnu99 -c -o "$o" {}' < sources
$C -std=gnu11 -c -o "$O/driverrun.o" "$here/driverrun.c"
$C $link -o "$out/driverrun${target:+.ppc64}" "$O"/*.o $last
