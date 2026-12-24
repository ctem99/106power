#!/bin/bash
# Builds IONetworkingFamily, the network interfaces of Mac OS X (en0), for the 64-bit PowerPC kernel: Apple's tag
# IONetworkingFamily-65.2.1, the one of Mac OS X 10.6.8 and so of xnu-1504.15.3, from its repository
# (https://github.com/apple-oss-distributions/IONetworkingFamily). Its source needs no change.
#
# Usage: src/p17-kexts/IONetworkingFamily/build.sh -K <EXPORT_HDRS> -o <out folder> [-s <source folder>]
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets IONetworkingFamily.kext and IONetworkingFamily.build
#   -s   is made: the source stays there, its IOKit/network the headers for the drivers of network cards
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
family=/Volumes/osport/resources/os/src/macosx/IONetworkingFamily
tag=IONetworkingFamily-65.2.1
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out='' source=''
while getopts K:o:s: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; s) source=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/ionetworking.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
source=${source:-$tmp/source}
[ ! -e "$source" ] || { echo "IONetworkingFamily: $source is there already" >&2; exit 2; }
mkdir -p "$source/IOKit"
git -C "$family" archive "$tag" | bsdtar -xf - -C "$source"
ln -s .. "$source/IOKit/network"
# its name is one for people, "I/O Kit Networking Family"; that of the folder is needed
/usr/libexec/PlistBuddy -c 'Set :CFBundleName IONetworkingFamily' "$source/Info.plist"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$source/Info.plist" -I . -o "$out" \
  IOEthernetController.cpp IOEthernetInterface.cpp IOKernelDebugger.cpp IOMbufMemoryCursor.cpp IONetworkController.cpp \
  IONetworkData.cpp IONetworkInterface.cpp IONetworkMedium.cpp IONetworkStack.cpp IONetworkUserClient.cpp IOOutputQueue.cpp \
  IOPacketQueue.cpp
