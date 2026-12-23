#!/bin/bash
# The accelerator for a Radeon behind Leopard's own frame buffer driver, 32-bit PowerPC, for 10.5.8 and the 10.5 releases
# before it: OUT/RadeonAccel.kext and its 2D plug-in OUT/RadeonAccelGA.plugin. Both belong in /System/Library/Extensions, owned by
# root:wheel.
#
# build.sh OUT          a folder outside the sources; ACCEL_SDK: Apple's 10.5 SDK, default work/p36/MacOSX10.5.sdk of the checkout
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
main=$(cd "$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
sdk=${ACCEL_SDK:-$main/work/p36/MacOSX10.5.sdk}
[ $# = 1 ] || { sed -n '6p' "$0" >&2; exit 2; }
mkdir -p "$1/made"
out=$(cd "$1" && pwd)
python3 "$here/registers.py" "$here/r300-registers.txt" "$out/made/r300_checked.h"
sources=("$here"/*.cpp)
"$repo/src/p2-kextbuild/kext.sh" -s "$here" -p "$here/Info.plist" -H "$sdk" -b 10.5.8 -j "${JOBS:-3}" -I "$out/made" -o "$out" \
  "${sources[@]##*/}"
plugin=$out/RadeonAccelGA.plugin/Contents
mkdir -p "$plugin/MacOS"
cp "$here/ga/Info.plist" "$plugin/Info.plist"
"$here/user.sh" "$plugin/MacOS/RadeonAccelGA" bundle "$here/ga/RadeonAccelGA.c"
