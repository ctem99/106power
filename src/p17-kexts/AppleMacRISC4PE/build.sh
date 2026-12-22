#!/bin/bash
# P17: builds Apple's platform driver, AppleMacRISC4PE, changed for POWER8 under OPAL (README.md here).
#
# Usage: src/p17-kexts/AppleMacRISC4PE/build.sh -H HEADERS -o OUT [-j N]
#        src/p17-kexts/AppleMacRISC4PE/build.sh -6 -o OUT
#   -H HEADERS  the Kernel.framework headers of the system it is for, as src/p2-kextbuild/kext.sh takes them
#   -o OUT      gets AppleMacRISC4PE.kext and AppleMacRISC4PE.build, or with -6 MacRISC4PE.o and MacRISC4CPU.o
#   -j N        compile jobs at once (default 2: there are two files)
#   -6          a trial compile for ppc64 against xnu-1504.15.3's headers as the 10A190 DVD's 10.6 SDK has
#               them; any warning fails it, that of a 64-bit value put into 32 bits (-Wshorten-64-to-32) among them. It is no
#               kext: kext.sh links for ppc only. The SDK's headers know ppc by __ppc__ alone, so that is defined too, and
#               for mach/ppc/vm_types.h, which asks __ppc__ for the size of an address, the tag's is taken with __LP64__ asked
# The source is the tag's, out of Apple's repository in R at each build, with patches/*.patch in name order. IOKit/IOCPU.h and
# ppc/machine_routines.h with ml_processor_register are private headers of the kernel, in no Kernel.framework: they come from
# the xnu tag. -6 needs the assembler for ppc64 of src/p6-xnu/tools.sh.
# Exits 0 with the path of what was made, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
sources=/Volumes/osport/resources/os/src/macosx
tag=AppleMacRISC4PE-204.0.9
files=(MacRISC4PE.cpp MacRISC4CPU.cpp)

usage() { echo "build: $*" >&2; sed -n '4,5s/^# //p' "$0" >&2; exit 2; }
fail() { echo "build: $*" >&2; exit 1; }

headers='' out='' jobs=2 wide=
while getopts :H:o:j:6 o; do
  case $o in H) headers=$OPTARG ;; o) out=$OPTARG ;; j) jobs=$OPTARG ;; 6) wide=1 ;; *) usage "option -$OPTARG" ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -n "$out" ] || usage "-o is needed, and no more arguments"
[ -n "$wide" ] || [ -n "$headers" ] || usage "-H is needed"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/macrisc4pe.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$out" "$tmp/source" "$tmp/include/IOKit" "$tmp/include/ppc" "$tmp/include/mach/ppc"
out=$(cd "$out" && pwd)

git -C "$sources/AppleMacRISC4PE" archive "$tag" | tar -xf - -C "$tmp/source" || fail "no $tag in $sources/AppleMacRISC4PE"
for p in "$here"/patches/*.patch; do
  (cd "$tmp/source" && patch -s -p1 -F0) < "$p" || fail "$(basename "$p") does not apply"
done

if [ -n "$wide" ]; then xnu='xnu-1504.15.3'; else xnu='xnu-1228.15.4'; fi
from_xnu() { git -C "$sources/xnu" show "$xnu:$1"; }
from_xnu iokit/IOKit/IOCPU.h > "$tmp/include/IOKit/IOCPU.h"
from_xnu osfmk/ppc/machine_routines.h > "$tmp/include/ppc/machine_routines.h"

if [ -z "$wide" ]; then
  "$root/src/p2-kextbuild/kext.sh" -j "$jobs" -s "$tmp/source" -p "$here/Info.plist" -H "$headers" -b 10.5.8 -o "$out" \
    -I "$tmp/include" "${files[@]}"
  exit
fi

tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
cc1plus=$tools/gcc/usr/libexec/gcc/powerpc-apple-darwin10/4.2.1/cc1plus
sdk=$tools/sdk/10A190/System/Library/Frameworks/Kernel.framework/Versions/A/Headers
as=$main/work/p6-xnu/tools/usr/libexec/gcc/darwin/ppc64/as
[ -x "$cc1plus" ] && [ -d "$sdk" ] || fail "no $cc1plus or $sdk: src/p2-kextbuild/toolchain.sh makes them"
[ -x "$as" ] || fail "no $as: src/p6-xnu/tools.sh makes it"
from_xnu osfmk/mach/ppc/vm_types.h > "$tmp/vm_types.h"
sed 's/^#if defined(__ppc__)$/#if defined(__ppc__) \&\& !defined(__LP64__)/' "$tmp/vm_types.h" > "$tmp/include/mach/ppc/vm_types.h"
! cmp -s "$tmp/vm_types.h" "$tmp/include/mach/ppc/vm_types.h" || fail "$xnu's vm_types.h asks for __ppc__ in another way"
for f in "${files[@]}"; do
  name=${f%.cpp}
  rm -f "$out/$name.o"
  arch -x86_64 "$cc1plus" -quiet -m64 -nostdinc -I"$tmp/include" -isystem "$sdk" -I"$sdk/IOKit" -D__ppc__ \
    -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -D__MACH__ -D__APPLE__ -D__STATIC__ -D__private_extern__=extern \
    -mkernel -Os -mmacosx-version-min=10.6 -Wall -Wshorten-64-to-32 -Werror "$tmp/source/$f" -o "$tmp/$name.s" \
    || fail "$f for ppc64"
  arch -x86_64 "$as" -arch ppc64 -static -o "$out/$name.o" "$tmp/$name.s" || fail "$name.s for ppc64"
  echo "$out/$name.o"
done
