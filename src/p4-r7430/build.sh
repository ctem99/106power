#!/bin/bash
# The driver of the Radeon R7 430, OUT/RadeonOland.kext, for one kernel:
#
# build.sh OUT                the 32-bit PowerPC one of 10.5.8 and the 10.5 releases before it
# build.sh -K DRIVERS OUT     the 64-bit PowerPC one; DRIVERS: the out folder of src/p20-xnu/drivers.sh (its IOPCIFamily.source is
#                             read), with KERNEL_HEADERS the EXPORT_HDRS of the same kernel
#
# The part that knows the card is Firebrand's hardware library (R/soft/macosx/ppc/firebrand, https://github.com/jbettcher-wg/firebrand,
# MIT, with parts of Linux's amdgpu under the same licence), taken from its commit below and compiled as it is; its licences go into
# the kext's Resources. The rest is here: RadeonOland.cpp, and later.c for what the library names and the driver does not have yet.
# OUT is a folder outside the sources. FIREBRAND: another clone of it. ACCEL_SDK: Apple's 10.5 SDK, default
# src/p2-kextbuild/sdk.sh's. Exits 0 with the path of the kext, 1 when it does not build, 2 on usage.
set -euo pipefail

commit=8e912467f52328e5f64fee481fbf0699e4f454b1
firebrand=${FIREBRAND:-/Volumes/osport/resources/soft/macosx/ppc/firebrand}
library=(shared/atom/atom.c amdgpu/frb_atombios.c amdgpu/frb_device.c amdgpu/frb_drv.c amdgpu/frb_si.c)

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
usage() { sed -n 's/^# build.sh/usage: build.sh/p' "$0" >&2; exit 2; }
drivers=''
if [ "${1:-}" = -K ]; then
  [ $# = 3 ] || usage
  drivers=$2
  shift 2
  for d in "${KERNEL_HEADERS:-}/osfmk" "$drivers/IOPCIFamily.source/IOKit/pci"; do
    [ -d "$d" ] || { echo "p4-r7430: no folder $d" >&2; exit 2; }
  done
fi
[ $# = 1 ] || usage
git -C "$firebrand" cat-file -e "$commit^{commit}" 2> /dev/null || { echo "p4-r7430: no commit $commit in $firebrand" >&2; exit 1; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
source=$out/RadeonOland.source
rm -rf "$source"
mkdir "$source"
git -C "$firebrand" archive "$commit" shared amdgpu kext/Firebrand/compat LICENSE LICENSES NOTICE | tar -C "$source" -xf -
cp "$here"/*.cpp "$here"/*.c "$here"/*.h "$source/"
mv "$source/LICENSE" "$source/LICENSE.Firebrand"
if [ -n "$drivers" ]; then
  for_kernel=(-a ppc64 -K "$KERNEL_HEADERS" -I "$drivers/IOPCIFamily.source")
else
  for_kernel=(-H "${ACCEL_SDK:-$("$root/src/p2-kextbuild/sdk.sh")}" -b 10.5.8)
fi
"$root/src/p2-kextbuild/kext.sh" "${for_kernel[@]}" -s "$source" -p "$here/Info.plist" -j "${JOBS:-3}" -o "$out" \
  -I "$source/kext/Firebrand/compat" -I "$source/shared" -I "$source/amdgpu" -C -Wall -C -Wno-unused -C -Wno-sign-compare \
  -r LICENSE.Firebrand -r LICENSES -r NOTICE RadeonOland.cpp later.c "${library[@]}"
