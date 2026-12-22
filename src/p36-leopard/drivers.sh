#!/bin/bash
# P36: the driver package with which Leopard 10.5.8 starts from its disk on qemu powernv8: PowerDarwin's own package
# (tests/fast/boot.sh keeps it) with
#   src/p17-kexts/PowerNVPCI, PowerNVXICS       the PCI host bridge and the interrupt controller, built for ppc by
#                                               src/p2-kextbuild/kext.sh
#   AppleAHCIPort, IOAHCIFamily and its plug-in IOAHCIBlockStorage
#                                               Apple's, out of the 10.5.8 combo update, which is only read
# Usage: src/p36-leopard/drivers.sh [--without <kext>] <out> [<further kext> ...]
#   --without  leaves out one of the five, by its name, e.g. AppleAHCIPort
# What is built and unpacked is kept in work/p36/ of the main checkout: kexts-<sum of the sources>/ and combo-10.5.8/.
# Exits 0 when <out> is written; 1 when a step fails; 2 on a usage error.
set -euo pipefail

usage() { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
without=''
[ "${1:-}" != --without ] || { [ $# -ge 3 ] || usage; without=$2; shift 2; }
[ $# -ge 1 ] || usage
out=$1; shift
root=$(cd "$(dirname "$0")/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
keep=$main/work/p36
xnu=/Volumes/osport/resources/os/src/macosx/xnu
headers=/Volumes/osport/resources/os/src/macosx/PowerDarwin-roots-releases/roots-9L30/9J61_IOPCIFamily.hdrs.tar.gz
combo=/Volumes/osport/resources/os/install/macosx/MacOSX-10.5.8-Combo/MacOSXUpdCombo10.5.8.dmg
image=$main/work/p2-powerdarwin/PowerDarwin-9L30-1.img
fail() { echo "drivers: $*" >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36drv.XXXXXX")
cleanup() {
  ! grep -q "$tmp/mnt " <<< "$(mount)" || hdiutil detach -quiet "$tmp/mnt" || true
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
mkdir -p "$keep" "$tmp/mnt"

apple=$keep/combo-10.5.8/System/Library/Extensions
if [ ! -d "$apple" ]; then
  echo "drivers: unpacking the AHCI drivers of the 10.5.8 combo update" >&2
  hdiutil attach -quiet -readonly -nobrowse -noverify -mountpoint "$tmp/mnt" "$combo"
  mkdir "$tmp/pkg" "$tmp/files"
  (cd "$tmp/pkg" && xar -xf "$tmp/mnt/MacOSXUpdCombo10.5.8.pkg" MacOSXUpdCombo10.5.8.pkg/Payload)
  (cd "$tmp/files" && gzip -dc "$tmp/pkg/MacOSXUpdCombo10.5.8.pkg/Payload" | cpio -id --quiet './System/Library/Extensions/*AHCI*') 2>&1 | tail -3 >&2
  hdiutil detach -quiet "$tmp/mnt"
  mv "$tmp/files" "$keep/combo-10.5.8" 2>/dev/null || [ -d "$apple" ] || fail "cannot keep $apple"
fi

kexts=$root/src/p17-kexts
sum=$(cd "$kexts" && find PowerNVPCI PowerNVXICS -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-12)
own=$keep/kexts-$sum
if [ ! -d "$own" ]; then
  echo "drivers: building PowerNVPCI and PowerNVXICS" >&2
  framework=System/Library/Frameworks/Kernel.framework/Versions/A/Headers
  # 7-Zip leaves out a header that is a link out of the framework and says so by its status
  7zz x -y -bso0 -bsp0 "-o$tmp/image" "$image" "PowerDarwin/$framework" PowerDarwin/usr/include/architecture/byte_order.h > "$tmp/image.txt" 2>&1 || true
  mkdir -p "$tmp/Kernel.framework" "$tmp/hdrs" "$tmp/private/IOKit" "$tmp/private/ppc"
  mv "$tmp/image/PowerDarwin/$framework" "$tmp/Kernel.framework/Headers"
  cp "$tmp/image/PowerDarwin/usr/include/architecture/byte_order.h" "$tmp/Kernel.framework/Headers/architecture/byte_order.h"
  bsdtar -xf "$headers" -C "$tmp/hdrs"
  git -C "$xnu" show xnu-1228.15.4:iokit/IOKit/IOCPU.h > "$tmp/private/IOKit/IOCPU.h"
  git -C "$xnu" show xnu-1228.15.4:osfmk/ppc/machine_routines.h > "$tmp/private/ppc/machine_routines.h"
  kext() { # name, files
    local name=$1; shift
    "$root/src/p2-kextbuild/kext.sh" -j 3 -H "$tmp/Kernel.framework" -b 10.5.8 -o "$tmp/kexts" -s "$kexts/$name" -p "$kexts/$name/Info.plist" \
      -I "$tmp/private" -I "$tmp/hdrs/System/Library/Frameworks/Kernel.framework/Versions/A/Headers" "$@" > "$tmp/$name.txt" 2>&1 ||
      { tail -20 "$tmp/$name.txt" >&2; fail "$name does not build"; }
  }
  kext PowerNVPCI PowerNVPCI.cpp ci.s
  kext PowerNVXICS PowerNVXICS.cpp pir.s ../PowerNVPCI/ci.s
  mv "$tmp/kexts" "$own" 2>/dev/null || [ -d "$own" ] || fail "cannot keep $own"
fi

package=$main/work/fast/PowerDarwin-9L30-1.mkext
[ -s "$package" ] || fail "no $package: tests/fast/boot.sh makes it"
chosen=() found=''
for k in "$own/PowerNVPCI.kext" "$own/PowerNVXICS.kext" "$apple/AppleAHCIPort.kext" "$apple/IOAHCIFamily.kext" \
         "$apple/IOAHCIFamily.kext/Contents/PlugIns/IOAHCIBlockStorage.kext"; do
  if [ "$(basename "$k" .kext)" = "$without" ]; then found=1; else chosen+=("$k"); fi
done
[ -z "$without" ] || [ -n "$found" ] || usage
python3 -I "$root/src/p6-firmware/mkext.py" -o "$out" --from "$package" "${chosen[@]}" "$@"
