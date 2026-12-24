#!/bin/bash
# Builds IOHIDFamily, the keyboards and pointing devices of Mac OS X, for the 64-bit PowerPC kernel: Apple's tag IOHIDFamily-315.7.16,
# the one of Mac OS X 10.6.8 and so of xnu-1504.15.3, from its repository
# (https://github.com/apple-oss-distributions/IOHIDFamily), with this folder's patches; and the kexts beside it that are a property
# list alone, which say what a device is matched with: IOHIDSystem, IOHIDEventDriver, IOHIDEventDriverSafeBoot and IOHIDUserClient.
#
# Usage: src/p17-kexts/IOHIDFamily/build.sh -K <EXPORT_HDRS> -I <IOGraphicsFamily's source> -o <out folder> [-s <source folder>]
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -I   the source src/p17-kexts/IOGraphicsFamily/build.sh -s left
#   -o   gets the kexts and IOHIDFamily.build
#   -s   is made: the patched source stays there; its IOKit/hid and IOKit/hidsystem are the headers for a device's driver
# Exits 0 with the paths of the kexts, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
family=/Volumes/osport/resources/os/src/macosx/IOHIDFamily
tag=IOHIDFamily-315.7.16
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' graphics='' out='' source=''
while getopts K:I:o:s: o; do
  case $o in K) headers=$OPTARG ;; I) graphics=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -d "$graphics/IOGraphicsFamily/IOKit/graphics" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/iohid.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
source=${source:-$tmp/source}
[ ! -e "$source" ] || { echo "IOHIDFamily: $source is there already" >&2; exit 2; }
mkdir -p "$source"
git -C "$family" archive "$tag" | bsdtar -xf - -C "$source"
for p in "$here"/*.patch; do
  [ -e "$p" ] || continue
  patch -s -p1 -F0 -d "$source" < "$p" || { echo "IOHIDFamily: $p does not apply" >&2; exit 1; }
done
# the headers by the names they are included with
mkdir "$source/IOKit"
ln -s ../IOHIDFamily "$source/IOKit/hid"
ln -s ../IOHIDFamily "$source/IOKit/hidevent"
ln -s ../IOHIDSystem/IOKit/hidsystem "$source/IOKit/hidsystem"

cd "$source"
version=$(sed -n 's/^IOHIDFAMILY_VERSION *= *//p' IOHIDFamily/IOHIDFamily-Version.xcconfig)
[ -n "$version" ] || { echo 'IOHIDFamily: no version in its project' >&2; exit 1; }
list() { # the list as the project has it, name; into $tmp/<name>.plist
  sed -e "s/[$][({]IOHIDFAMILY_VERSION[)}]/$version/g" \
    -e "s/[$][({]IOHIDFAMILY_COPYRIGHT[)}]/Copyright © 2000-2010 Apple Inc. All rights reserved./g" "$1" > "$tmp/$2.plist"
  /usr/libexec/PlistBuddy -c "Set :CFBundleName $2" "$tmp/$2.plist"
}
list IOHIDFamily/Info-IOHIDFamily.plist IOHIDFamily
family=()
for f in IOHIDLibUserClient IOHIDDevice IOHIDEventQueue IOHIDElementPrivate IOHIDInterface IOHIDEventService IOHIDEventDriver \
  AppleEmbeddedKeyboard IOHIDEventRepairDriver IOHIDFamilyPrivate IOHIDEvent IOHIDConsumer IOHIDKeyboard IOHIDPointing \
  IOHIDEventServiceQueue; do family+=("IOHIDFamily/$f.cpp"); done
for f in IOHIDevice IOHIDIO IOHIDPrivate IOHIDPointingDevice IOHIDKeyboardDevice IOHIDSystem IOHIKeyboard IOHIKeyboardMapper IOHIPointing \
  IOHITablet IOHITabletPointer IOHIDDeviceShim IOHIDUserClient; do family+=("IOHIDSystem/$f.cpp"); done
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$tmp/IOHIDFamily.plist" -j 3 -I . -I IOHIDFamily \
  -I IOHIDSystem -I IOHIDSystem/IOKit/hidsystem -I IOHIDSystem/IOHIDDescriptorParser -I "$graphics/IOGraphicsFamily" -o "$out" \
  "${family[@]}" IOHIDFamily/Cosmo_USB2ADB.c IOHIDSystem/IOHIDDescriptorParser/*.c
for f in IOHIDSystem/Info-IOHIDSystem.plist IOHIDFamily/Info-IOHIDEventDriver{,SafeBoot}.plist IOHIDFamily/Info-IOHIDUserClient.plist; do
  name=$(basename "${f#*Info-}" .plist)
  list "$f" "$name"
  mkdir -p "$out/$name.kext/Contents"
  cp "$tmp/$name.plist" "$out/$name.kext/Contents/Info.plist"
  echo "$out/$name.kext"
done
