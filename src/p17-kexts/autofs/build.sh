#!/bin/bash
# Builds autofs, the file system through which the automounter mounts a map's folders on their first use, as a kext for the 64-bit
# PowerPC kernel. Its source is Apple's autofs-154, folders kext, headers and mig (https://github.com/apple-oss-distributions/autofs),
# unchanged; mig makes the calls to automountd of mig/autofs_prot.defs.
# Leopard's own automount, automountd and autofsd (autofs-109.8) use it: the arguments of a mount, the ioctls and the messages to
# automountd that 32-bit programs of autofs-109.8 know are among those of autofs-154.
#
# Usage: src/p17-kexts/autofs/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets autofs.kext and autofs.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C         # the source has bytes that are no UTF-8

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/autofs-154
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
headers=$(cd "$headers" && pwd)
mkdir -p "$out"; out=$(cd "$out" && pwd)
tools=$("$here/../../p6-xnu/tools.sh")
tmp=$(mktemp -d "${TMPDIR:-/tmp}/autofs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -R "$source/kext" "$source/headers" "$source/mig" "$tmp/"
chmod -R u+w "$tmp"
cd "$tmp/kext"
PATH=$tools/usr/bin:$PATH "$tools/1504/usr/bin/mig" -arch ppc64 -DKERNEL -D__MigKernelSpecificCode -I../headers -I../mig -I"$headers/osfmk" -I"$headers/bsd" \
  -user autofs_protUser.c -header autofs_protUser.h -server /dev/null -sheader /dev/null ../mig/autofs_prot.defs
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p Info.plist -M auto_module_start:auto_module_stop \
  -I ../headers -I ../mig -D __MigKernelSpecificCode -D __MigTypeCheck=1 -C -Wall -C -Wshorten-64-to-32 -C -Wno-format \
  -C -Wno-unknown-pragmas -C -Wno-deprecated-declarations -C -Werror -o "$out" auto_subr.c auto_vfsops.c auto_vnops.c autofs_protUser.c
