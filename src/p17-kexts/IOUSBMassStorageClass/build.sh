#!/bin/bash
# Builds IOUSBMassStorageClass, the USB disks and sticks of Mac OS X, for the 64-bit PowerPC kernel: Apple's tag
# IOUSBMassStorageClass-265.0.4, of Mac OS X 10.6.8 and so of xnu-1504.15.3 and IOStorageFamily, from its repository
# (https://github.com/apple-oss-distributions/IOUSBMassStorageClass), with this folder's patches for the SCSI family it stands on
# (src/p17-kexts/IOSCSIArchitectureModelFamily, of Mac OS X 10.3.9).
#
# Usage: src/p17-kexts/IOUSBMassStorageClass/build.sh -K <EXPORT_HDRS> -U <IOUSBFamily's source> -S <the SCSI family's include> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -U   the source src/p17-kexts/IOUSBFamily/build.sh -s left
#   -S   the folder include/ in the source src/p17-kexts/IOSCSIArchitectureModelFamily/build.sh -s left
#   -o   gets IOUSBMassStorageClass.kext and IOUSBMassStorageClass.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
name=IOUSBMassStorageClass version=265.0.4
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' usb='' scsi='' out=''
while getopts K:U:S:o: o; do
  case $o in K) headers=$OPTARG ;; U) usb=$OPTARG ;; S) scsi=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -d "$usb/IOKit/usb" ] && [ -d "$scsi/IOKit/scsi" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/umass.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
git -C "/Volumes/osport/resources/os/src/macosx/$name" archive "$name-$version" | bsdtar -xf - -C "$tmp"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p" || { echo "$name: $p does not apply" >&2; exit 1; }
done
# the variables of its Xcode project
sed -e "s/[\$][({]EXECUTABLE_NAME[)}]/$name/" -e "s/[\$][({]MODULE_VERSION[)}]/$version/" "$tmp/Info-$name.plist" > "$tmp/Info.plist"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$tmp" -p "$tmp/Info.plist" -j 3 -I . -I "$scsi" -I "$usb" \
  -I "$usb/IOUSBFamily/Headers" -o "$out" IOUFIStorageServices.cpp IOUSBMassStorageClass.cpp IOUSBMassStorageUFISubclass.cpp \
  USBMassStorageClassBulkOnly.cpp USBMassStorageClassCBI.cpp
