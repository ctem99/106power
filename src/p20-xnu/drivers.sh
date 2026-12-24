#!/bin/bash
# Builds the platform's kernel extensions for the 64-bit kernel and packs them, with the kernel's own System.kext, as the driver
# package the kernel gets at its start: the platform expert (src/p17-kexts/AppleMacRISC4PE) and the drivers of a PowerNV machine, its
# interrupts, clock, power and NVRAM, IOPCIFamily (src/p17-kexts/IOPCIFamily) and the PCI host bridge, IOStorageFamily
# (src/p17-kexts/IOStorageFamily) and the AHCI controller with its disks, the SCSI family (src/p17-kexts/IOSCSIArchitectureModelFamily)
# with the CD and DVD drives on that controller, and the file system of their discs (src/p17-kexts/cd9660). They are built against the
# headers of the very kernel they are for.
#
# Usage: src/p20-xnu/drivers.sh <build folder> <mach_kernel> <out folder>
#   <build folder>  what src/p20-xnu/build.sh printed: the kernel's source, and beside it what was built of it
#   <out folder>    is made; gets the kexts, NAME.build with each one's messages, IOPCIFamily.source and IOStorageFamily.source, whose
#                   IOKit/pci and IOKit/storage are the headers for the driver of a PCI device or a disk, IOSCSI.source, whose
#                   include/IOKit/scsi are those for a driver that carries SCSI commands, and drivers.mkext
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
rm -rf "${out:?}/IOPCIFamily.source" "$out/IOStorageFamily.source" "$out/IOSCSI.source"

kext() { # name, files
  local name=$1; shift
  "$root/src/p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -C -Wall -C -Wshorten-64-to-32 -C -Werror -o "$out" \
    -s "$kexts/$name" -p "$kexts/$name/Info.plist" -I "$out/IOPCIFamily.source" \
    -I "$out/IOStorageFamily.source" "$@" \
    > "$out/$name.txt" 2>&1 || { tail -20 "$out/$name.txt" >&2; echo "drivers: $name does not build" >&2; exit 1; }
}
"$kexts/AppleMacRISC4PE/build.sh" -K "$headers" -o "$out" > "$out/AppleMacRISC4PE.txt" 2>&1 ||
  { tail -20 "$out/AppleMacRISC4PE.txt" >&2; echo 'drivers: AppleMacRISC4PE does not build' >&2; exit 1; }
for name in IOPCIFamily IOStorageFamily; do
  "$kexts/$name/build.sh" -K "$headers" -o "$out" -s "$out/$name.source" > "$out/$name.txt" 2>&1 ||
    { tail -20 "$out/$name.txt" >&2; echo "drivers: $name does not build" >&2; exit 1; }
done
kext PowerNVPCI PowerNVPCI.cpp PowerNVDMA.cpp ci.s
kext PowerNVAHCI PowerNVAHCI.cpp
# its calls that the later headers name as deprecated are the ones the earlier kernel, which it is also built for, has
kext PowerNVXICS -C -Wno-deprecated-declarations PowerNVXICS.cpp pir.s ../PowerNVPCI/ci.s
kext PowerNVClock PowerNVClock.cpp opalclock.cpp
kext PowerNVPower PowerNVPower.cpp
kext PowerNVNVRAM PowerNVNVRAM.cpp opalnvram.cpp
"$kexts/IOSCSIArchitectureModelFamily/build.sh" -K "$headers" -S "$out/IOStorageFamily.source" -o "$out" -s "$out/IOSCSI.source" \
  > "$out/IOSCSI.txt" 2>&1 || { tail -20 "$out/IOSCSI.txt" >&2; echo 'drivers: the SCSI family does not build' >&2; exit 1; }
kext PowerNVATAPI -I "$out/IOSCSI.source/include" PowerNVATAPI.cpp
"$kexts/cd9660/build.sh" -K "$headers" -o "$out" > "$out/cd9660.txt" 2>&1 ||
  { tail -20 "$out/cd9660.txt" >&2; echo 'drivers: cd9660 does not build' >&2; exit 1; }
python3 -I "$root/src/p20-xnu/system_kext.py" -o "$out" "$source" "$kernel" > "$out/System.txt"
packed=("$out"/System.kext)
for name in AppleMacRISC4PE PowerNVXICS PowerNVClock PowerNVPower PowerNVNVRAM IOPCIFamily PowerNVPCI IOStorageFamily PowerNVAHCI; do
  packed+=("$out/$name.kext")
done
for name in IOCDStorageFamily IODVDStorageFamily IOSCSIArchitectureModelFamily IOSCSIBlockCommandsDevice IOSCSIMultimediaCommandsDevice \
    IOSCSIReducedBlockCommandsDevice SCSITaskUserClient PowerNVATAPI cd9660; do
  packed+=("$out/$name.kext")
done
# the network: its family and the driver of a card
rm -rf "$out/IONetworkingFamily.source"
"$kexts/IONetworkingFamily/build.sh" -K "$headers" -o "$out" -s "$out/IONetworkingFamily.source" > "$out/IONetworkingFamily.txt" 2>&1 ||
  { tail -20 "$out/IONetworkingFamily.txt" >&2; echo 'drivers: IONetworkingFamily does not build' >&2; exit 1; }
kext PowerNVE1000e -I "$out/IONetworkingFamily.source" PowerNVE1000e.cpp
packed+=("$out/IONetworkingFamily.kext" "$out/PowerNVE1000e.kext")
python3 -I "$root/src/p6-firmware/mkext.py" -o "$out/drivers.mkext" --arch ppc64 "${packed[@]}" "$out"/System.kext/PlugIns/*.kext > "$out/package.txt"
echo "$out/drivers.mkext"
