#!/bin/bash
# P36: the driver package with which Leopard 10.5.8 starts from its disk on qemu powernv8: PowerDarwin's own package
# (tests/fast/boot.sh keeps it) with
#   src/p17-kexts/PowerNVPCI, PowerNVXICS, PowerNVClock, PowerNVPower, PowerNVNVRAM
#                                               the PCI host bridge, the interrupt controller, OPAL's clock, its power switch and its NVRAM,
#                                               built for ppc by src/p2-kextbuild/kext.sh
#   AppleAHCIPort, IOAHCIFamily and its plug-in IOAHCIBlockStorage
#                                               Apple's, out of the 10.5.8 combo update, which is only read
# With --desktop, the package for the system's own programs: the installed system's Extensions.mkext, which has the AHCI drivers,
# and out of its Extensions folder IOGraphicsFamily and IONDRVSupport, which draw on the firmware's boot display; with
#   PowerNVPCI, PowerNVXICS, PowerNVClock, PowerNVPower, PowerNVNVRAM
#                                               as above
#   src/p17-kexts/AppleMacRISC4PE               in place of Apple's, which waits for a KeyLargo without end and keeps IOKit busy
# kextd loads further kexts from the disk, and refuses them when a family in the kernel is of another build than the disk's.
# Usage: src/p36-leopard/drivers.sh [--desktop] [--without <kext>] <out> [<further kext> ...]
#   --without  leaves out one of the kexts named above, by its name, e.g. AppleAHCIPort; not one of an Extensions.mkext
# What is built and unpacked is kept in work/p36/ of the main checkout: kexts-<sum of the sources>/, pe-<sum of the sources>/,
# combo-10.5.8/ and installed-<size and time of the image>/. None of it goes into git.
# Exits 0 when <out> is written; 1 when a step fails; 2 on a usage error.
set -euo pipefail

usage() { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
without='' desktop=''
[ "${1:-}" != --desktop ] || { desktop=1; shift; }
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
installed=$main/work/p2-guests/leopard-10.5.8.qcow2
fail() { echo "drivers: $*" >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36drv.XXXXXX")
cleanup() {
  ! grep -q "$tmp/mnt " <<< "$(mount)" || hdiutil detach -quiet "$tmp/mnt" || true
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
mkdir -p "$keep" "$tmp/mnt"

kernel_headers() { # makes $tmp/Kernel.framework
  local framework=System/Library/Frameworks/Kernel.framework/Versions/A/Headers
  [ ! -d "$tmp/Kernel.framework" ] || return 0
  # 7-Zip leaves out a header that is a link out of the framework and says so by its status
  7zz x -y -bso0 -bsp0 "-o$tmp/image" "$image" "PowerDarwin/$framework" PowerDarwin/usr/include/architecture/byte_order.h > "$tmp/image.txt" 2>&1 || true
  mkdir -p "$tmp/Kernel.framework"
  mv "$tmp/image/PowerDarwin/$framework" "$tmp/Kernel.framework/Headers"
  cp "$tmp/image/PowerDarwin/usr/include/architecture/byte_order.h" "$tmp/Kernel.framework/Headers/architecture/byte_order.h"
}

apple=$keep/combo-10.5.8/System/Library/Extensions
if [ -z "$desktop" ] && [ ! -d "$apple" ]; then
  echo "drivers: unpacking the AHCI drivers of the 10.5.8 combo update" >&2
  hdiutil attach -quiet -readonly -nobrowse -noverify -mountpoint "$tmp/mnt" "$combo"
  mkdir "$tmp/pkg" "$tmp/files"
  (cd "$tmp/pkg" && xar -xf "$tmp/mnt/MacOSXUpdCombo10.5.8.pkg" MacOSXUpdCombo10.5.8.pkg/Payload)
  (cd "$tmp/files" && gzip -dc "$tmp/pkg/MacOSXUpdCombo10.5.8.pkg/Payload" | cpio -id --quiet './System/Library/Extensions/*AHCI*') 2>&1 | tail -3 >&2
  hdiutil detach -quiet "$tmp/mnt"
  mv "$tmp/files" "$keep/combo-10.5.8" 2>/dev/null || [ -d "$apple" ] || fail "cannot keep $apple"
fi

kexts=$root/src/p17-kexts
sum=$(cd "$kexts" && find PowerNVPCI PowerNVXICS PowerNVClock PowerNVPower PowerNVNVRAM -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-12)
own=$keep/kexts-$sum
if [ ! -d "$own" ]; then
  echo "drivers: building PowerNVPCI, PowerNVXICS, PowerNVClock, PowerNVPower and PowerNVNVRAM" >&2
  kernel_headers
  mkdir -p "$tmp/hdrs" "$tmp/private/IOKit" "$tmp/private/ppc"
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
  kext PowerNVClock PowerNVClock.cpp opalclock.cpp
  kext PowerNVPower PowerNVPower.cpp
  kext PowerNVNVRAM PowerNVNVRAM.cpp opalnvram.cpp
  mv "$tmp/kexts" "$own" 2>/dev/null || [ -d "$own" ] || fail "cannot keep $own"
fi

if [ -n "$desktop" ]; then
  [ -s "$installed" ] || fail "no $installed: src/p2-guests/leopard.sh makes it"
  system=$keep/installed-$(/usr/bin/stat -f %z-%m "$installed")
  extensions=$system/System/Library/Extensions
  if [ ! -d "$system" ]; then
    echo "drivers: unpacking the drivers of the installed system" >&2
    e=Leopard/System/Library/Extensions
    7zz x -y -bso0 -bsp0 "-o$tmp/system" "$installed" "$e.mkext" "$e/IOGraphicsFamily.kext" "$e/IONDRVSupport.kext" > "$tmp/system.txt" 2>&1 ||
      { tail -5 "$tmp/system.txt" >&2; fail "cannot unpack $installed"; }
    mv "$tmp/system/Leopard" "$system" 2>/dev/null || [ -d "$system" ] || fail "cannot keep $system"
  fi
  sum=$(cd "$kexts" && find AppleMacRISC4PE -type f ! -name README.md -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-12)
  pe=$keep/pe-$sum
  if [ ! -d "$pe" ]; then
    echo "drivers: building AppleMacRISC4PE" >&2
    kernel_headers
    "$kexts/AppleMacRISC4PE/build.sh" -H "$tmp/Kernel.framework" -o "$tmp/pe" > "$tmp/pe.txt" 2>&1 ||
      { tail -20 "$tmp/pe.txt" >&2; fail "AppleMacRISC4PE does not build"; }
    mv "$tmp/pe" "$pe" 2>/dev/null || [ -d "$pe" ] || fail "cannot keep $pe"
  fi
  package=$extensions.mkext
  kexts=("$own/PowerNVPCI.kext" "$own/PowerNVXICS.kext" "$own/PowerNVClock.kext" "$own/PowerNVPower.kext" "$own/PowerNVNVRAM.kext" "$pe/AppleMacRISC4PE.kext"
         "$extensions/IOGraphicsFamily.kext" "$extensions/IONDRVSupport.kext")
else
  package=$main/work/fast/PowerDarwin-9L30-1.mkext
  [ -s "$package" ] || fail "no $package: tests/fast/boot.sh makes it"
  kexts=("$own/PowerNVPCI.kext" "$own/PowerNVXICS.kext" "$own/PowerNVClock.kext" "$own/PowerNVPower.kext" "$own/PowerNVNVRAM.kext" "$apple/AppleAHCIPort.kext"
         "$apple/IOAHCIFamily.kext" "$apple/IOAHCIFamily.kext/Contents/PlugIns/IOAHCIBlockStorage.kext")
fi
chosen=() found=''
for k in "${kexts[@]}"; do
  if [ "$(basename "$k" .kext)" = "$without" ]; then found=1; else chosen+=("$k"); fi
done
[ -z "$without" ] || [ -n "$found" ] || usage
python3 -I "$root/src/p6-firmware/mkext.py" -o "$out" --from "$package" "${chosen[@]}" "$@"
