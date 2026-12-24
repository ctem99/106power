#!/bin/bash
# Builds IOUSBFamily, the USB of Mac OS X, for the 64-bit PowerPC kernel: Apple's tag IOUSBFamily-424.4.1, the one of Mac OS X 10.6.8
# and so of xnu-1504.15.3, from its repository (https://github.com/apple-oss-distributions/IOUSBFamily), with this folder's patches; and
# of the kexts in it those a keyboard or a mouse on an OHCI controller needs: AppleUSBOHCI, AppleUSBHub, IOUSBCompositeDriver,
# IOUSBHIDDriver, IOUSBUserClient and the property list IOUSBHIDDriverSafeBoot.
#
# Usage: src/p17-kexts/IOUSBFamily/build.sh -K <EXPORT_HDRS> -P <IOPCIFamily's source> -H <IOHIDFamily's source> -o <out folder>
#          [-s <source folder>]
#   -K       the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -P, -H   the sources src/p17-kexts/IOPCIFamily/build.sh -s and src/p17-kexts/IOHIDFamily/build.sh -s left
#   -o       gets the kexts and a folder <name>.build for each
#   -s       is made: the patched source stays there; its IOKit/usb are the headers for a device's driver
# Exits 0 with the paths of the kexts, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
family=/Volumes/osport/resources/os/src/macosx/IOUSBFamily
tag=IOUSBFamily-424.4.1
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' pci='' hid='' out='' source=''
while getopts K:P:H:o:s: o; do
  case $o in K) headers=$OPTARG ;; P) pci=$OPTARG ;; H) hid=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -d "$pci/IOKit/pci" ] && [ -d "$hid/IOKit/hid" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/iousb.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
source=${source:-$tmp/source}
[ ! -e "$source" ] || { echo "IOUSBFamily: $source is there already" >&2; exit 2; }
mkdir -p "$source"
git -C "$family" archive "$tag" | bsdtar -xf - -C "$source"
for p in "$here"/*.patch; do
  [ -e "$p" ] || continue
  patch -s -p1 -F0 -d "$source" < "$p" || { echo "IOUSBFamily: $p does not apply" >&2; exit 1; }
done
# the headers by the names they are included with
mkdir -p "$source/IOKit/usb"
for h in "$source"/{IOUSBFamily,IOUSBUserClient,IOUSBCompositeDriver,IOUSBHIDDriver}/Headers/*.h; do
  ln -s "../../${h#"$source/"}" "$source/IOKit/usb/$(basename "$h")"
done

cd "$source"
list() { # name of the list, the kext's folder; into $tmp/<name>.plist: the versions stand in IOUSBFamilyInfoPlist.pch
  sed 's/^[[:space:]]*#/#/' IOUSBFamilyInfoPlist.pch > "$tmp/names.h"
  cc -E -P -w -traditional-cpp -x c -include "$tmp/names.h" "$2/$1.plist" | sed '/^[[:space:]]*$/d' > "$tmp/$1.plist"
  /usr/libexec/PlistBuddy -c "Set :CFBundleName $1" "$tmp/$1.plist"
}
kext() { # name, more folders of headers
  local name=$1 include=()
  shift
  for i in "$name/Headers" IOUSBFamily/Headers IOUSBUserClient/Headers "$@"; do include+=(-I "$i"); done
  list "$name" "$name"
  "$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$tmp/$name.plist" -j 3 -I . "${include[@]}" -I "$pci" \
    -I "$hid" -o "$out" "${files[@]}"
}
files=(IOUSBFamily/Classes/*.cpp IOUSBUserClient/Classes/IOUSB{Interface,Device}UserClient.cpp)
kext IOUSBFamily
files=(IOUSBUserClient/Classes/IOUSBUserClientInit.cpp)
kext IOUSBUserClient
for k in AppleUSBOHCI AppleUSBHub IOUSBCompositeDriver IOUSBHIDDriver; do
  files=("$k"/Classes/*.cpp)
  kext "$k" AppleUSBEHCI/Headers AppleUSBOHCI/Headers
done
list IOUSBHIDDriverSafeBoot IOUSBHIDDriver
mkdir -p "$out/IOUSBHIDDriverSafeBoot.kext/Contents"
cp "$tmp/IOUSBHIDDriverSafeBoot.plist" "$out/IOUSBHIDDriverSafeBoot.kext/Contents/Info.plist"
echo "$out/IOUSBHIDDriverSafeBoot.kext"
