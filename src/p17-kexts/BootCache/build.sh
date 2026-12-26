#!/bin/bash
# Builds BootCache, which reads ahead at a start what the last start read from the disk, as a kext for the 64-bit PowerPC kernel. Its
# source is Apple's BootCache-64.2 (Mac OS X 10.6.8, https://github.com/apple-oss-distributions/BootCache), with the patches in this
# folder. The BootCacheControl of Leopard and that of Snow Leopard use it, which launchctl runs at each start: "start" hands the kext the
# list of the last start, /var/db/BootCache.playlist, "tag" marks the login window, and "stop" fetches the list for the next one.
#
# Usage: src/p17-kexts/BootCache/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets BootCache.kext and BootCache.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/BootCache-64.2
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/bootcache.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/kext"
cp "$source"/{BootCache.h,kext.c,kext_glue.cpp,Info-BootCache_kext.plist} "$tmp/kext/"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
cd "$tmp/kext"
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p Info-BootCache_kext.plist \
  -C -Wall -C -Wshorten-64-to-32 -C -Werror -o "$out" kext.c kext_glue.cpp
