#!/bin/bash
# Makes what the first start (first.sh) needs beside the kernel and the firmware layer, for one kernel: its drivers, and the memory disk
# with the programs of checks.tsv. Both are kept in the main checkout's work/p7/ and made anew when something they are made of has changed.
# Usage: src/p7-first/parts.sh <build folder of src/p20-xnu/build.sh> [bare | text | card | sas | net | usb | whole | wired]
#   bare   as text, without the PCI host bridges: no card is touched by the kernel
#   text   the machine itself: processors, interrupts, clock, power, NVRAM, sensors, PCI. No driver of a disk, USB, network, screen or
#          file system: the start runs from memory, and what is not there cannot write
#   card   the same with the driver of the Radeon R7 430 and the graphics family (default)
#   sas    the same with IBM's SAS RAID adapter and the disk family: the volumes are read-only unless the boot-arg ipr_write names one
#   net    sas with the BCM5719's driver and the network family; the memory disk's program net uses it
#   usb    text with the drivers of a USB 3 controller, of hubs, keyboards and mice, and none of a disk; the memory disk's program usb names
#          what is there
#   whole  all that src/p20-xnu/drivers.sh packs but the BCM5719's driver, for a system with a disk: disks can be written then
#   wired  all of them
# Prints two lines, the path of the driver package and that of the disk. Exits 0; 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -ge 1 ] && [ $# -le 2 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
set=${2:-card} build=$1 kernel=$1/xnu-1504.15.3.obj/RELEASE_PPC/mach_kernel headers=$1/xnu-1504.15.3.obj/EXPORT_HDRS
assym=$1/xnu-1504.15.3.obj/RELEASE_PPC/osfmk/RELEASE/assym.s
first=$main/work/p6-root/root-commands.img
work=$main/work/p7
fail() { echo "parts: $*" >&2; exit 1; }
for f in "$kernel" "$headers/osfmk/ppc/machine_routines.h" "$assym" "$first"; do [ -s "$f" ] || { echo "parts: cannot read $f" >&2; exit 2; }; done
mkdir -p "$work"
sum() { shasum -a 256 | cut -c1-16; }
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/p7parts.XXXXXX")" && pwd -P)
cleanup() {
  if grep -qF " on $tmp/mnt " <<< "$(mount)"; then
    hdiutil detach -quiet "$tmp/mnt" || hdiutil detach -quiet -force "$tmp/mnt" || { echo "parts: still mounted: $tmp/mnt" >&2; return; }
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

kept=(AppleMacRISC4PE PowerNVXICS PowerNVClock PowerNVPower PowerNVNVRAM PowerNVSensors IOPCIFamily PowerNVPCI)
case $set in
  bare) kept=(${kept[@]/PowerNVPCI/}) ;;
  text) ;;
  card) kept+=(IOGraphicsFamily IONDRVSupport RadeonOland) ;;
  sas) kept+=(IOGraphicsFamily IONDRVSupport RadeonOland IOStorageFamily PowerNVIPR) ;;
  net) kept+=(IOGraphicsFamily IONDRVSupport RadeonOland IOStorageFamily PowerNVIPR IONetworkingFamily PowerNVBCM5719) ;;
  usb) kept+=(IOGraphicsFamily IOHIDFamily IOHIDSystem IOHIDUserClient IOHIDEventDriver IOHIDEventDriverSafeBoot IOUSBFamily IOUSBUserClient
    AppleUSBXHCI AppleUSBHub IOUSBCompositeDriver IOUSBHIDDriver IOUSBHIDDriverSafeBoot) ;;
  whole | wired) kept=() ;;
  *) echo "parts: no set $set" >&2; exit 2 ;;
esac
key=$({ shasum -a 256 < "$kernel"; cd "$root" && git ls-files -z -co --exclude-standard -- src/p17-kexts src/p4-r7430 src/p20-xnu/drivers.sh \
  src/p20-xnu/system_kext.py src/p2-kextbuild src/p6-firmware/mkext.py | sort -z | xargs -0 shasum -a 256; } | sum)
all=$work/drivers-$key
drivers=$all-$set-$(cat "$here"/PowerNVLook/* "$here/parts.sh" | sum).mkext
if [ ! -s "$drivers" ]; then
  if [ ! -s "$all/drivers.mkext" ]; then
    echo "parts: building the kernel's drivers into $all, some minutes" >&2
    "$root/src/p20-xnu/drivers.sh" "$build" "$kernel" "$all" > "$tmp/drivers.txt" 2>&1 || { tail -20 "$tmp/drivers.txt" >&2; fail 'the drivers do not build'; }
  fi
  offset=$(awk '$2 == "pfHID0" { print $3 }' "$assym")
  "$root/src/p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -C -Wall -C -Werror -D "PF_HID0=${offset:?}" -o "$tmp" -s "$here/PowerNVLook" \
    -p "$here/PowerNVLook/Info.plist" PowerNVLook.cpp > "$tmp/look.txt" 2>&1 || { tail -20 "$tmp/look.txt" >&2; fail 'PowerNVLook does not build'; }
  if [ "$set" = wired ]; then
    packed=(--from "$all/drivers.mkext")
  elif [ "$set" = whole ]; then
    packed=(--from "$all/drivers.mkext" --without org.106power.driver.PowerNVBCM5719)
  else
    packed=("$all/System.kext")
    for name in "${kept[@]}"; do packed+=("$all/$name.kext"); done
    packed+=("$all"/System.kext/PlugIns/*.kext)
  fi
  python3 -I "$root/src/p6-firmware/mkext.py" -o "$tmp/drivers.mkext" --arch ppc64 "${packed[@]}" "$tmp/PowerNVLook.kext" \
    > "$tmp/package.txt" || fail 'no driver package'
  mv "$tmp/drivers.mkext" "$drivers"
fi

# The memory disk: that of src/p6-root/mkroot.sh --commands without its list of commands, so that the shell comes at once, and with the programs
programs=("$root"/src/p6-root/{vectors/denormal,vectors/traps,dcbz/dcbz,dcbz/dcbz64,state/state,state/state64,remap/remap}.c "$here"/programs/*.c)
key=$(shasum -a 256 "$first" "${programs[@]}" "$here/parts.sh" | cut -d' ' -f1 | sum)
disk=$work/disk-$key.img
if [ ! -s "$disk" ]; then
  sdk=$("$root/src/p2-kextbuild/sdk.sh") || fail 'no SDK'
  tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
  gcc=$tools/gcc/usr/libexec/gcc lib=usr/lib/gcc/powerpc-apple-darwin9/4.0.1
  mkdir "$tmp/bin" "$tmp/mnt"
  for source in "${programs[@]}"; do
    name=$(basename "$source" .c)
    # the first line may have words for the linker: "/* gcc: -framework ... */"
    read -ra more <<< "$(sed -n '1s,^/\* gcc: \(.*\) \*/$,\1,p' "$source")"
    case $name in
      *64) arch=ppc64 code=(-m64 -fPIC) libs="$sdk/$lib/ppc64" shared=() ;;
      *) arch=ppc code=(-mdynamic-no-pic) libs="$sdk/$lib" shared=(-lgcc_s.10.5) ;;
    esac
    arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/cc1obj" -quiet -nostdinc -isystem "$sdk/$lib/include" -isystem "$sdk/usr/include" \
      -D__APPLE__ -D__MACH__ -O2 -Wall -mmacosx-version-min=10.5 "${code[@]}" -std=gnu99 -iframework "$sdk/System/Library/Frameworks" "$source" -o "$tmp/$name.s" &&
      arch -x86_64 "$gcc/darwin/$arch/as" -arch $arch -force_cpusubtype_ALL -o "$tmp/$name.o" "$tmp/$name.s" &&
      arch -x86_64 "$tools/ld64/ld64" -arch $arch -dynamic -macosx_version_min 10.5 -syslibroot "$sdk" -o "$tmp/bin/$name" \
        "$sdk/usr/lib/crt1.10.5.o" "$tmp/$name.o" ${more[@]+"${more[@]}"} "-L$libs" ${shared[@]+"${shared[@]}"} -lgcc -lSystem || fail "$name does not build"
  done
  cp "$first" "$tmp/disk.img"
  chmod 644 "$tmp/disk.img"
  hdiutil attach -quiet -nobrowse -owners off -imagekey diskimage-class=CRawDiskImage -mountpoint "$tmp/mnt" "$tmp/disk.img"
  rm "$tmp/mnt/private/var/root/.profile" "$tmp/mnt/private/var/root/commands"
  cp "$tmp/bin"/* "$tmp/mnt/usr/local/bin/"
  chmod 755 "$tmp/mnt/usr/local/bin"/*
  rm -rf "$tmp/mnt/.fseventsd" "$tmp/mnt/.Trashes" "$tmp/mnt/.Spotlight-V100"
  hdiutil detach -quiet "$tmp/mnt"
  chmod 444 "$tmp/disk.img"
  mv "$tmp/disk.img" "$disk"
fi
echo "$drivers"
echo "$disk"
