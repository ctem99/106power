#!/bin/bash
# Builds IOStorageFamily, the disks, partitions and disk devices (/dev/disk0) of Mac OS X, for the 64-bit PowerPC kernel: Apple's tag
# IOStorageFamily-116.1.41, the one of Mac OS X 10.6.8 and so of xnu-1504.15.3, from its repository
# (https://github.com/apple-oss-distributions/IOStorageFamily). Its source needs no change.
#
# Usage: src/p17-kexts/IOStorageFamily/build.sh -K <EXPORT_HDRS> -o <out folder> [-s <source folder>]
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets IOStorageFamily.kext and IOStorageFamily.build
#   -s   is made: the source stays there, its IOKit/storage the headers for the drivers of disks
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
family=/Volumes/osport/resources/os/src/macosx/IOStorageFamily
tag=IOStorageFamily-116.1.41
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out='' source=''
while getopts K:o:s: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/iostorage.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
source=${source:-$tmp/source}
[ ! -e "$source" ] || { echo "IOStorageFamily: $source is there already" >&2; exit 2; }
mkdir -p "$source/IOKit"
git -C "$family" archive "$tag" | bsdtar -xf - -C "$source"
ln -s .. "$source/IOKit/storage"
# Xcode's preprocessor goes over it there: the one condition in it is true for a Mac
sed -i '' '/^#/d' "$source/Info.plist"
# its name is one for people, "I/O Kit Storage Family"; that of the folder is needed
/usr/libexec/PlistBuddy -c 'Set :CFBundleName IOStorageFamily' "$source/Info.plist"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$source/Info.plist" -I . -o "$out" \
  IOAppleLabelScheme.cpp IOApplePartitionScheme.cpp IOBlockStorageDevice.cpp IOBlockStorageDriver.cpp IOFDiskPartitionScheme.cpp \
  IOFilterScheme.cpp IOGUIDPartitionScheme.cpp IOMedia.cpp IOMediaBSDClient.cpp IOPartitionScheme.cpp IOStorage.cpp
