#!/bin/bash
# Builds the platform's kernel extensions for the 64-bit kernel and packs them, with the kernel's own System.kext, as the driver
# package the kernel gets at its start: the platform expert (src/p17-kexts/AppleMacRISC4PE) and the drivers of a PowerNV machine, its
# interrupts, clock, power, firmware's events, NVRAM and sensors, IOPCIFamily (src/p17-kexts/IOPCIFamily) and the PCI host bridge,
# IOStorageFamily (src/p17-kexts/IOStorageFamily), the AHCI controller with its disks and IBM's SAS RAID adapter with its volumes, the SCSI family
# (src/p17-kexts/IOSCSIArchitectureModelFamily) with the CD and DVD drives on that controller, the file systems of their discs
# (src/p17-kexts/cd9660, and src/p17-kexts/cddafs for audio CDs), FAT (src/p17-kexts/msdosfs), NTFS (src/p17-kexts/ntfs), Windows
# shares (src/p17-kexts/smbfs), WebDAV folders (src/p17-kexts/webdav) and the automounter's file system (src/p17-kexts/autofs), the
# disks of disk images (src/p17-kexts/DiskImages), the read-ahead of a start (src/p17-kexts/BootCache), PPP with its tunnels PPPoE,
# L2TP and PPTP (src/p17-kexts/PPP), IOGraphicsFamily and IONDRVSupport (src/p17-kexts/IOGraphicsFamily) for the display the firmware
# set up, IOHIDFamily (src/p17-kexts/IOHIDFamily) for keyboards and mice, IOUSBFamily (src/p17-kexts/IOUSBFamily) with the OHCI
# and xHCI controllers they are on, USB disks (src/p17-kexts/IOUSBMassStorageClass), IONetworkingFamily
# (src/p17-kexts/IONetworkingFamily) with the drivers of two network cards, and the driver of the Radeon R7 430 (src/p4-r7430). They
# are built against the headers of the kernel they are for.
#
# Usage: src/p20-xnu/drivers.sh <build folder> <mach_kernel> <out folder>
#   <build folder>  what src/p20-xnu/build.sh printed: the kernel's source, and beside it what was built of it
#   <out folder>    is made; gets the kexts, NAME.build with each one's messages, a family's NAME.source, whose headers are those for the
#                   driver of a PCI device, a disk or a display, or of what carries SCSI commands (there in include/), and drivers.mkext
# Exits 0 with the path of drivers.mkext, 1 when a kext does not build or the package cannot be made, 2 on usage.
set -euo pipefail

[ $# -eq 3 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
root=$(cd "$(dirname "$0")/../.." && pwd)
source=$1/xnu-1504.15.3 kernel=$2 out=$3
headers=$source.obj/EXPORT_HDRS
for f in "$source/makedefs/MakeInc.def" "$headers/osfmk/ppc/machine_routines.h" "$kernel"; do
  [ -s "$f" ] || { echo "drivers: cannot read $f" >&2; exit 2; }
done
kexts=$root/src/p17-kexts
mkdir -p "$out"
families=(IOPCIFamily IOStorageFamily IOGraphicsFamily IOHIDFamily IOUSBFamily IOSCSIArchitectureModelFamily)

kext() { # name, files
  local name=$1; shift
  "$root/src/p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -C -Wall -C -Wshorten-64-to-32 -C -Werror -o "$out" \
    -s "$kexts/$name" -p "$kexts/$name/Info.plist" -I "$out/IOPCIFamily.source" \
    -I "$out/IOStorageFamily.source" "$@" \
    > "$out/$name.txt" 2>&1 || { tail -20 "$out/$name.txt" >&2; echo "drivers: $name does not build" >&2; exit 1; }
}
"$kexts/AppleMacRISC4PE/build.sh" -K "$headers" -o "$out" > "$out/AppleMacRISC4PE.txt" 2>&1 ||
  { tail -20 "$out/AppleMacRISC4PE.txt" >&2; echo 'drivers: AppleMacRISC4PE does not build' >&2; exit 1; }
# each is built once for these headers, and kept in the build folder's families/
state=$(cd "$headers" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256; cat "$root/src/p2-kextbuild/kext.sh")
for name in "${families[@]}"; do
  state=$(printf '%s' "$state"; cd "$kexts/$name" && shasum -a 256 -- *)      # what it needs of the families before it counts too
  sum=$(shasum -a 256 <<< "$state")
  kept=$1/families/$name-${sum:0:16}
  if [ ! -d "$kept" ]; then
    mkdir -p "$1/families"
    new=$(mktemp -d "$1/families/new.XXXXXX")
    needs=(-K "$headers")
    case $name in
      IOGraphicsFamily) needs+=(-I "$out/IOPCIFamily.source") ;;
      IOHIDFamily) needs+=(-I "$out/IOGraphicsFamily.source") ;;
      IOUSBFamily) needs+=(-P "$out/IOPCIFamily.source" -H "$out/IOHIDFamily.source") ;;
      IOSCSIArchitectureModelFamily) needs+=(-S "$out/IOStorageFamily.source") ;;
    esac
    "$kexts/$name/build.sh" "${needs[@]}" -o "$new" -s "$new/$name.source" > "$new/$name.txt" 2>&1 ||
      { tail -20 "$new/$name.txt" >&2; rm -rf "$new"; echo "drivers: $name does not build" >&2; exit 1; }
    mv "$new" "$kept" 2> /dev/null || true        # another run may have been first
    [ ! -d "$kept/${new##*/}" ] || rm -rf "${kept:?}/${new##*/}"
  fi
  rm -rf "${out:?}/$name.source"
  cp -R "$kept/." "$out/"
done
kext PowerNVPCI PowerNVPCI.cpp PowerNVDMA.cpp ci.s
kext PowerNVAHCI PowerNVAHCI.cpp
kext PowerNVIPR PowerNVIPR.cpp
# its calls that the later headers name as deprecated are the ones the earlier kernel, which it is also built for, has
kext PowerNVXICS -C -Wno-deprecated-declarations PowerNVXICS.cpp pir.s ../PowerNVPCI/ci.s
kext PowerNVClock PowerNVClock.cpp opalclock.cpp
kext PowerNVPower PowerNVPower.cpp
kext PowerNVEvents -I "$out/IOHIDFamily.source" -I "$out/IOHIDFamily.source/IOHIDSystem" PowerNVEvents.cpp
kext PowerNVNVRAM PowerNVNVRAM.cpp opalnvram.cpp
kext PowerNVSensors PowerNVSensors.cpp
kext DiskImages DiskImages.cpp
kext PowerNVATAPI -I "$out/IOSCSIArchitectureModelFamily.source/include" PowerNVATAPI.cpp
"$kexts/IOUSBMassStorageClass/build.sh" -K "$headers" -U "$out/IOUSBFamily.source" -S "$out/IOSCSIArchitectureModelFamily.source/include" -o "$out" \
  > "$out/IOUSBMassStorageClass.txt" 2>&1 ||
  { tail -20 "$out/IOUSBMassStorageClass.txt" >&2; echo 'drivers: IOUSBMassStorageClass does not build' >&2; exit 1; }
"$kexts/cd9660/build.sh" -K "$headers" -o "$out" > "$out/cd9660.txt" 2>&1 ||
  { tail -20 "$out/cd9660.txt" >&2; echo 'drivers: cd9660 does not build' >&2; exit 1; }
"$kexts/autofs/build.sh" -K "$headers" -o "$out" > "$out/autofs.txt" 2>&1 ||
  { tail -20 "$out/autofs.txt" >&2; echo 'drivers: autofs does not build' >&2; exit 1; }
"$kexts/msdosfs/build.sh" -K "$headers" -o "$out" > "$out/msdosfs.txt" 2>&1 ||
  { tail -20 "$out/msdosfs.txt" >&2; echo 'drivers: msdosfs does not build' >&2; exit 1; }
"$kexts/ntfs/build.sh" -K "$headers" -o "$out" > "$out/ntfs.txt" 2>&1 ||
  { tail -20 "$out/ntfs.txt" >&2; echo 'drivers: ntfs does not build' >&2; exit 1; }
"$kexts/smbfs/build.sh" -K "$headers" -o "$out" > "$out/smbfs.txt" 2>&1 ||
  { tail -20 "$out/smbfs.txt" >&2; echo 'drivers: smbfs does not build' >&2; exit 1; }
"$kexts/webdav/build.sh" -K "$headers" -o "$out" > "$out/webdav_fs.txt" 2>&1 ||
  { tail -20 "$out/webdav_fs.txt" >&2; echo 'drivers: webdav_fs does not build' >&2; exit 1; }
"$kexts/BootCache/build.sh" -K "$headers" -o "$out" > "$out/BootCache.txt" 2>&1 ||
  { tail -20 "$out/BootCache.txt" >&2; echo 'drivers: BootCache does not build' >&2; exit 1; }
"$kexts/PPP/build.sh" -K "$headers" -o "$out" > "$out/PPP.txt" 2>&1 ||
  { tail -20 "$out/PPP.txt" >&2; echo 'drivers: PPP does not build' >&2; exit 1; }
"$kexts/cddafs/build.sh" -K "$headers" -S "$out/IOSCSIArchitectureModelFamily.source/include" -o "$out" > "$out/cddafs.txt" 2>&1 ||
  { tail -20 "$out/cddafs.txt" >&2; echo 'drivers: cddafs does not build' >&2; exit 1; }
python3 -I "$root/src/p20-xnu/system_kext.py" -o "$out" "$source" "$kernel" > "$out/System.txt"
packed=("$out"/System.kext)
for name in AppleMacRISC4PE PowerNVXICS PowerNVClock PowerNVPower PowerNVEvents PowerNVNVRAM PowerNVSensors IOPCIFamily PowerNVPCI IOStorageFamily PowerNVAHCI PowerNVIPR \
  IOGraphicsFamily IONDRVSupport IOHIDFamily IOHIDSystem IOHIDUserClient IOHIDEventDriver IOHIDEventDriverSafeBoot IOUSBFamily \
  IOUSBUserClient AppleUSBOHCI AppleUSBXHCI AppleUSBHub IOUSBCompositeDriver IOUSBHIDDriver IOUSBHIDDriverSafeBoot; do
  packed+=("$out/$name.kext")
done
for name in IOCDStorageFamily IODVDStorageFamily IOSCSIArchitectureModelFamily IOSCSIBlockCommandsDevice IOSCSIMultimediaCommandsDevice \
    IOSCSIReducedBlockCommandsDevice SCSITaskUserClient IOUSBMassStorageClass PowerNVATAPI DiskImages cd9660 autofs msdosfs ntfs smbfs webdav_fs \
    cddafs BootCache PPP L2TP.ppp/Contents/PlugIns/L2TP PPPoE.ppp/Contents/PlugIns/PPPoE PPTP.ppp/Contents/PlugIns/PPTP; do
  packed+=("$out/$name.kext")
done
# the network: its family and the drivers of two cards
rm -rf "$out/IONetworkingFamily.source"
"$kexts/IONetworkingFamily/build.sh" -K "$headers" -o "$out" -s "$out/IONetworkingFamily.source" > "$out/IONetworkingFamily.txt" 2>&1 ||
  { tail -20 "$out/IONetworkingFamily.txt" >&2; echo 'drivers: IONetworkingFamily does not build' >&2; exit 1; }
kext PowerNVE1000e -I "$out/IONetworkingFamily.source" PowerNVE1000e.cpp
kext PowerNVBCM5719 -I "$out/IONetworkingFamily.source" PowerNVBCM5719.cpp
packed+=("$out/IONetworkingFamily.kext" "$out/PowerNVE1000e.kext" "$out/PowerNVBCM5719.kext")
# the driver of the Radeon R7 430, with its screen
KERNEL_HEADERS=$headers "$root/src/p4-r7430/build.sh" -K "$out" "$out" > "$out/RadeonOland.txt" 2>&1 ||
  { tail -20 "$out/RadeonOland.txt" >&2; echo 'drivers: RadeonOland does not build' >&2; exit 1; }
packed+=("$out/RadeonOland.kext")
python3 -I "$root/src/p6-firmware/mkext.py" -o "$out/drivers.mkext" --arch ppc64 "${packed[@]}" "$out"/System.kext/PlugIns/*.kext > "$out/package.txt"
echo "$out/drivers.mkext"
