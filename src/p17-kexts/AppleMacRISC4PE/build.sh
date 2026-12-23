#!/bin/bash
# P17: builds Apple's platform driver, AppleMacRISC4PE, changed for POWER8 under OPAL (README.md here).
#
# Usage: src/p17-kexts/AppleMacRISC4PE/build.sh -H HEADERS -o OUT [-j N]
#        src/p17-kexts/AppleMacRISC4PE/build.sh -K HEADERS -o OUT [-j N]
#   -H HEADERS  for ppc: the Kernel.framework headers of the system it is for, as src/p2-kextbuild/kext.sh takes them
#   -K HEADERS  for ppc64: the EXPORT_HDRS folder of the kernel it is for, built by src/p20-xnu/build.sh. A warning fails the
#               build, that of a 64-bit value put into 32 bits (-Wshorten-64-to-32) among them
#   -o OUT      gets AppleMacRISC4PE.kext and AppleMacRISC4PE.build
#   -j N        compile jobs at once (default 2: there are two files)
# The source is the tag's, out of Apple's repository in R at each build, with patches/*.patch in name order. IOKit/IOCPU.h and
# ppc/machine_routines.h with ml_processor_register are private headers of the kernel, in no Kernel.framework: for ppc they come
# from the xnu tag, for ppc64 out of HEADERS.
# Exits 0 with the path of what was made, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
sources=/Volumes/osport/resources/os/src/macosx
tag=AppleMacRISC4PE-204.0.9
files=(MacRISC4PE.cpp MacRISC4CPU.cpp)

usage() { echo "build: $*" >&2; sed -n '4,5s/^# //p' "$0" >&2; exit 2; }
fail() { echo "build: $*" >&2; exit 1; }

headers='' kernel='' out='' jobs=2
while getopts :H:K:o:j: o; do
  case $o in H) headers=$OPTARG ;; o) out=$OPTARG ;; j) jobs=$OPTARG ;; K) kernel=$OPTARG ;; *) usage "option -$OPTARG" ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -n "$out" ] || usage "-o is needed, and no more arguments"
[ -n "$headers$kernel" ] && { [ -z "$headers" ] || [ -z "$kernel" ]; } || usage "one of -H and -K is needed"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/macrisc4pe.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$out" "$tmp/source" "$tmp/include/IOKit" "$tmp/include/ppc"
out=$(cd "$out" && pwd)

git -C "$sources/AppleMacRISC4PE" archive "$tag" | tar -xf - -C "$tmp/source" || fail "no $tag in $sources/AppleMacRISC4PE"
for p in "$here"/patches/*.patch; do
  (cd "$tmp/source" && patch -s -p1 -F0) < "$p" || fail "$(basename "$p") does not apply"
done

build=("$root/src/p2-kextbuild/kext.sh" -j "$jobs" -s "$tmp/source" -p "$here/Info.plist" -o "$out")
if [ -n "$kernel" ]; then
  "${build[@]}" -a ppc64 -K "$kernel" -C -Wall -C -Wshorten-64-to-32 -C -Werror "${files[@]}"
  exit
fi
from_xnu() { git -C "$sources/xnu" show "xnu-1228.15.4:$1"; }
from_xnu iokit/IOKit/IOCPU.h > "$tmp/include/IOKit/IOCPU.h"
from_xnu osfmk/ppc/machine_routines.h > "$tmp/include/ppc/machine_routines.h"
"${build[@]}" -H "$headers" -b 10.5.8 -I "$tmp/include" "${files[@]}"
