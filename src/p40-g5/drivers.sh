#!/bin/bash
# Builds the driver package of a Power Mac G5 for the 64-bit kernel: Extensions.mkext, which BootX loads.
#
# Usage: src/p40-g5/drivers.sh <build folder> <mach_kernel> <out folder>
#   <build folder>  the output of src/p20-xnu/build.sh: the source of the kernel, beside it the build
#   <out folder>    gets families/ (src/p20-xnu/drivers.sh: System.kext, the families, and the drivers of a PowerNV machine, which the
#                   package leaves out), kexts/ (src/p40-g5/build.sh), Extensions.mkext and package.txt with its list
# The package holds System.kext, the PCI, storage, graphics, HID and USB families with their drivers, and the kexts of
# src/p40-g5/kexts.
# Exits 0 with the path of Extensions.mkext, 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -eq 3 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
build=$1 kernel=$2
mkdir -p "$3"
out=$(cd "$3" && pwd)
"$root/src/p20-xnu/drivers.sh" "$build" "$kernel" "$out/families" > "$out/families.txt" 2>&1 ||
  { tail -20 "$out/families.txt" >&2; echo 'drivers: the families are not built' >&2; exit 1; }
"$here/build.sh" -K "$build/xnu-1504.15.3.obj/EXPORT_HDRS" -F "$out/families" -o "$out/kexts" > "$out/kexts.txt" 2>&1 ||
  { tail -20 "$out/kexts.txt" >&2; echo 'drivers: the kexts of the G5 are not built' >&2; exit 1; }
packed=("$out"/families/System.kext "$out"/families/System.kext/PlugIns/*.kext)
for name in IOPCIFamily IOStorageFamily IOGraphicsFamily IONDRVSupport IOHIDFamily IOHIDSystem IOHIDUserClient IOHIDEventDriver \
  IOHIDEventDriverSafeBoot IOUSBFamily IOUSBUserClient AppleUSBOHCI AppleUSBHub IOUSBCompositeDriver IOUSBHIDDriver \
  IOUSBHIDDriverSafeBoot; do
  packed+=("$out/families/$name.kext")
done
while read -r key name; do [ "$key" != kext ] || packed+=("$out/kexts/$name.kext"); done < "$here/kexts"
python3 -I "$root/src/p6-firmware/mkext.py" -o "$out/Extensions.mkext" --arch ppc64 "${packed[@]}" > "$out/package.txt"
echo "$out/Extensions.mkext"
