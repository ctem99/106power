#!/bin/bash
# Builds the SCSI family for the 64-bit PowerPC kernel, and the families of CDs and DVDs it stands on: the drives that take SCSI
# commands, a CD in one as a disk (/dev/disk1), and the way of a program to a drive (SCSITaskUserClient). Apple's tags, from the
# repositories at https://github.com/apple-oss-distributions:
#   IOSCSIArchitectureModelFamily-139.0.2  the last one published, of Mac OS X 10.3.9, with the patches in this folder
#   IOCDStorageFamily-47.1, IODVDStorageFamily-30  those of Mac OS X 10.6.8, unchanged
#
# Usage: src/p17-kexts/IOSCSIArchitectureModelFamily/build.sh -K <EXPORT_HDRS> -S <IOStorageFamily's source folder> -o <out folder>
#          -s <source folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -S   what src/p17-kexts/IOStorageFamily/build.sh made with its -s
#   -o   gets, each with its NAME.build, IOCDStorageFamily.kext, IODVDStorageFamily.kext, IOSCSIArchitectureModelFamily.kext,
#        IOSCSIBlockCommandsDevice.kext, IOSCSIMultimediaCommandsDevice.kext, IOSCSIReducedBlockCommandsDevice.kext and
#        SCSITaskUserClient.kext
#   -s   is made: the source stays there, its include/IOKit/scsi the headers for a driver that brings the family its commands
# Exits 0 with the paths of the kexts, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C         # the source has bytes that are no UTF-8

here=$(cd "$(dirname "$0")" && pwd)
sources=/Volumes/osport/resources/os/src/macosx
scsi=IOSCSIArchitectureModelFamily
usage() { sed -n '/^# Usage: /,/^#   -K/{/^#   -K/d;s/^# Usage: /usage: /;s/^# //;p;}' "$here/build.sh" >&2; exit 2; }
headers='' storage='' out='' source=''
while getopts K:S:o:s: o; do
  case $o in K) headers=$OPTARG ;; S) storage=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -s "$storage/IOBlockStorageDevice.h" ] && [ -n "$out" ] && [ -n "$source" ] || usage
[ ! -e "$source" ] || { echo "$scsi: $source is there already" >&2; exit 2; }
mkdir -p "$out" "$source/include/IOKit/storage" "$source/include/IOKit/scsi"
source=$(cd "$source" && pwd) storage=$(cd "$storage" && pwd)
for tag in IOCDStorageFamily-47.1 IODVDStorageFamily-30 $scsi-139.0.2; do
  name=${tag%-*}
  mkdir "$source/$name"
  git -C "$sources/$name" archive "$tag" | bsdtar -xf - -C "$source/$name"
done
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$source/$scsi" < "$p"
done
ln -s "$storage"/*.h "$source"/IOCDStorageFamily/*.h "$source"/IODVDStorageFamily/*.h "$source/include/IOKit/storage/"
# every one of the tag's: one that is missing would come from the later system's headers the compiler finds behind these
ln -s "$source/$scsi"/IOSCSI*/*.h "$source/$scsi"/UserClient/*.h "$source/$scsi"/UserClientLib/*.h "$source/include/IOKit/scsi/"

kext() { # name, its folder, its property list, options and files
  local name=$1 folder=$2 plist=$3; shift 3
  "$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$folder" -p "$plist" -I "$source/include" -C -Wall \
    -C -Wshorten-64-to-32 -C -Wno-deprecated-declarations -C -Wno-format -C -Wno-multichar -C -Wno-unknown-pragmas \
    -C -Wno-write-strings -o "$out" "$@"
}
for name in IOCDStorageFamily IODVDStorageFamily; do
  # its name is one for people; that of the folder is needed
  /usr/libexec/PlistBuddy -c "Set :CFBundleName $name" "$source/$name/Info.plist"
  (cd "$source/$name" && kext $name . Info.plist -I . *.cpp)
done
cd "$source/$scsi"
for part in $scsi:IOSCSIArchitectureModel IOSCSIBlockCommandsDevice:IOSCSIBlockCommands \
    IOSCSIMultimediaCommandsDevice:IOSCSIMultimediaCommands IOSCSIReducedBlockCommandsDevice:IOSCSIReducedBlockCommands \
    SCSITaskUserClient:UserClient; do
  kext "${part%:*}" "$PWD" "$PWD/$scsi.pbproj/project.pbxproj:${part%:*}" -I . -I IOSCSIArchitectureModel -I UserClientLib \
    -I UserClient -I IOSCSIBlockCommands "${part#*:}"/*.cpp
done
