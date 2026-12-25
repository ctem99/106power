#!/bin/bash
# Builds webdav_fs, the file system of WebDAV folders, as a kext for the 64-bit PowerPC kernel. Its source is Apple's webdavfs-293.2 (Mac
# OS X 10.6.8), folder webdav_fs.kextproj/webdav_fs.kmodproj (https://github.com/apple-oss-distributions/webdavfs), with the patches in
# this folder. Leopard's own mount_webdav, webdavfs_agent (webdavfs-252.8) and the Finder use it: the agent speaks with the server, the
# kext with the agent.
#
# Usage: src/p17-kexts/webdav/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets webdav_fs.kext and webdav_fs.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/webdavfs-293.2
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/webdav.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -R "$source/webdav_fs.kextproj/webdav_fs.kmodproj" "$tmp/kext"
cp "$source/Info-webdav_fs_Kernel_Extension.plist" "$tmp/kext/Info.plist"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
cd "$tmp/kext"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p Info.plist -M webdav_fs_module_start:webdav_fs_module_stop \
  -C -Wall -C -Werror -o "$out" *.c
