#!/bin/bash
# Builds IOGraphicsFamily, the displays of Mac OS X, and IONDRVSupport, its driver for a display the firmware set up, for the 64-bit
# PowerPC kernel: Apple's tag IOGraphics-392.1, the one of Mac OS X 10.6.8 and so of xnu-1504.15.3, from its repository
# (https://github.com/apple-oss-distributions/IOGraphics), with this folder's patches.
#
# Usage: src/p17-kexts/IOGraphicsFamily/build.sh -K <EXPORT_HDRS> -I <IOPCIFamily's source> -o <out folder> [-s <source folder>]
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -I   the source src/p17-kexts/IOPCIFamily/build.sh -s left
#   -o   gets IOGraphicsFamily.kext, IONDRVSupport.kext and a .build of each
#   -s   is made: the patched source stays there, its IOGraphicsFamily and IONDRVSupport hold the headers for a display's driver
# Exits 0 with the paths of the kexts, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
family=/Volumes/osport/resources/os/src/macosx/IOGraphics
tag=IOGraphics-392.1
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' pci='' out='' source=''
while getopts K:I:o:s: o; do
  case $o in K) headers=$OPTARG ;; I) pci=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -d "$pci/IOKit/pci" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/iographics.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
source=${source:-$tmp/source}
[ ! -e "$source" ] || { echo "IOGraphicsFamily: $source is there already" >&2; exit 2; }
mkdir -p "$source"
git -C "$family" archive "$tag" | bsdtar -xf - -C "$source"
for p in "$here"/*.patch; do
  [ -e "$p" ] || continue
  patch -s -p1 -F0 -d "$source" < "$p" || { echo "IOGraphicsFamily: $p does not apply" >&2; exit 1; }
done

kext() { # name, files
  local name=$1; shift
  # the names in the lists are ones for people; those of the folders are needed
  /usr/libexec/PlistBuddy -c "Set :CFBundleName $name" "$source/Info-$name.plist"
  "$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$source/Info-$name.plist" -j 3 \
    -I "$source/IOGraphicsFamily" -I "$source/IONDRVSupport" -I "$pci" -o "$out" "$@"
}
cd "$source"
kext IOGraphicsFamily IOGraphicsFamily/*.cpp
kext IONDRVSupport IONDRVSupport/*.cpp IONDRVSupport/*.c
