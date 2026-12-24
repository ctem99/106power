#!/bin/bash
# Builds cd9660, the file system of CDs and DVDs (ISO 9660 with Rock Ridge and Joliet names, and the tracks of Video and XA discs), as
# a kext for the 64-bit PowerPC kernel. Its source is bsd/isofs of Apple's tag xnu-1228.15.4, where it is a part of the kernel
# (https://github.com/apple-oss-distributions/xnu), with the patches in this folder; cd9660_module.c registers it with the kernel.
# Leopard's own mount_cd9660 mounts it.
#
# Usage: src/p17-kexts/cd9660/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets cd9660.kext and cd9660.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C         # the source has bytes that are no UTF-8

here=$(cd "$(dirname "$0")" && pwd)
xnu=/Volumes/osport/resources/os/src/macosx/xnu
tag=xnu-1228.15.4
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cd9660.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
git -C "$xnu" archive "$tag" bsd/isofs | bsdtar -xf - -C "$tmp"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
cp "$here/cd9660_module.c" "$tmp/bsd/isofs/cd9660/"
cd "$tmp/bsd/isofs/cd9660"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p "$here/Info.plist" -M cd9660_module_start:cd9660_module_stop \
  -I "$tmp/bsd" -D FIFO=1 -C -Wall -C -Wshorten-64-to-32 -C -Wno-format -C -Wno-pointer-sign -C -Werror -o "$out" *.c
