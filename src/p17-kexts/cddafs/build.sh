#!/bin/bash
# Builds cddafs, the file system that shows the tracks of an audio CD as AIFF files, as a kext for the 64-bit PowerPC kernel. Its source
# is Apple's cddafs-243.0.2 (https://github.com/apple-oss-distributions/cddafs) with the patches in this folder.
# Leopard's own cddafs.util, which is mount_cddafs too (cddafs-230.0.5), mounts it.
#
# Usage: src/p17-kexts/cddafs/build.sh -K <EXPORT_HDRS> -S <storage headers> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -S   the folder with IOKit/storage/IOCDMedia.h: include/ of what src/p17-kexts/IOSCSIArchitectureModelFamily/build.sh -s made
#   -o   gets cddafs.kext and cddafs.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/cddafs-243.0.2
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' storage='' out=''
while getopts K:S:o: o; do
  case $o in K) headers=$OPTARG ;; S) storage=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -f "$storage/IOKit/storage/IOCDMedia.h" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cddafs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp "$source"/*.[ch] "$source"/*.cpp "$source/Info-cddafs.plist" "$source/cddafs.xcconfig" "$tmp/"
chmod -R u+w "$tmp"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
value() { sed -n "s/^$1 = //p" "$tmp/cddafs.xcconfig"; }      # the version is in the project's settings
version=$(value CDDAFS_VERSION) text=$(value CDDAFS_COPYRIGHT_INFO_STRING)
text=${text//\$CDDAFS_VERSION/$version}
sed -e "s/\\\$CDDAFS_COPYRIGHT_INFO_STRING/$text/" -e "s/\\\$CDDAFS_VERSION/$version/" "$tmp/Info-cddafs.plist" > "$tmp/Info.plist"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -I "$storage" -s "$tmp" -p "$tmp/Info.plist" \
  -M Apple_CDDA_FS_Module_Start:Apple_CDDA_FS_Module_Stop \
  -C -Wall -C -Wshorten-64-to-32 -C -Wno-format -C -Werror -o "$out" \
  AIFFSupport.c AppleCDDAFileSystemUtilities.cpp AppleCDDAFileSystemUtils.c AppleCDDAFileSystemVFSOps.c AppleCDDAFileSystemVNodeOps.c
