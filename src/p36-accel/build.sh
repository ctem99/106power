#!/bin/bash
# The accelerator for a Radeon behind Mac OS X's own frame buffer driver: OUT/RadeonAccel.kext and its 2D plug-in
# OUT/RadeonAccelGA.plugin. Both belong in /System/Library/Extensions, owned by root:wheel. The kext is for one kernel:
#
# build.sh OUT                the 32-bit PowerPC one of 10.5.8 and the 10.5 releases before it
# build.sh -K DRIVERS OUT     the 64-bit PowerPC one; DRIVERS: the out folder of src/p20-xnu/drivers.sh, with KERNEL_HEADERS the
#                             EXPORT_HDRS of the same kernel
# OUT is a folder outside the sources; ACCEL_SDK: Apple's 10.5 SDK, default src/p2-kextbuild/sdk.sh's
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
main=$(cd "$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
sdk=${ACCEL_SDK:-$("$repo/src/p2-kextbuild/sdk.sh")}
usage() { sed -n 's/^# build.sh/usage: build.sh/p' "$0" >&2; exit 2; }
drivers=''
if [ "${1:-}" = -K ]; then
  [ $# = 3 ] || usage
  drivers=$2
  shift 2
  for d in "${KERNEL_HEADERS:-}/osfmk" "$drivers/IOPCIFamily.source/IOKit/pci" "$drivers/IOGraphicsFamily.source/IOGraphicsFamily"; do
    [ -d "$d" ] || { echo "p36-accel: no folder $d" >&2; exit 2; }
  done
fi
[ $# = 1 ] || usage
mkdir -p "$1/made"
out=$(cd "$1" && pwd)
python3 "$here/registers.py" "$here/r300-registers.txt" "$out/made/r300_checked.h"
sources=("$here"/*.cpp)
if [ -n "$drivers" ]; then
  # a value cut to 32 bits ends the build
  for_kernel=(-a ppc64 -K "$KERNEL_HEADERS" -I "$drivers/IOPCIFamily.source" -I "$drivers/IOGraphicsFamily.source/IOGraphicsFamily"
    -C -Wall -C -Wshorten-64-to-32 -C -Werror)
else
  for_kernel=(-H "$sdk" -b 10.5.8)
fi
"$repo/src/p2-kextbuild/kext.sh" "${for_kernel[@]}" -s "$here" -p "$here/Info.plist" -j "${JOBS:-3}" -I "$out/made" -o "$out" \
  "${sources[@]##*/}"
plugin=$out/RadeonAccelGA.plugin/Contents
mkdir -p "$plugin/MacOS"
cp "$here/ga/Info.plist" "$plugin/Info.plist"
"$here/user.sh" "$plugin/MacOS/RadeonAccelGA" bundle "$here/ga/RadeonAccelGA.c"
