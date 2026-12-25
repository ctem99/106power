#!/bin/bash
# Builds ntfs, the file system of Windows NT and its successors, as a kext for the 64-bit PowerPC kernel. Its source is Apple's
# ntfs-65.5 (Mac OS X 10.6.8), folder kext (https://github.com/apple-oss-distributions/ntfs), with the patches in this folder.
# Leopard's own mount_ntfs and ntfs.util (ntfs-52) use it: they load it by its path with kextload, and their mount options
# (version 0.0) are taken by it. A disk they mount is read-only at first, as with their own kext, which could not write;
# sudo mount -u -o rw <folder> makes it writable.
#
# Usage: src/p17-kexts/ntfs/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets ntfs.kext and ntfs.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/ntfs-65.5/kext
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/ntfs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -R "$source" "$tmp/kext"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
cd "$tmp/kext"
# NAMEDSTREAMS is what its Xcode project gives; its conversions to 32 bits are of offsets in a record or a page and of counts NTFS bounds
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p Info.plist -M ntfs_module_start:ntfs_module_stop \
  -D NAMEDSTREAMS -C -Wall -C -Werror -o "$out" *.c
