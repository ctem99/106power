#!/bin/bash
# Builds smbfs, the file system of Windows shares, as a kext for the 64-bit PowerPC kernel. Its source is Apple's smb-348.7 (Mac OS X
# 10.5.8), folder kernel (https://github.com/apple-oss-distributions/smb), with the patches in this folder.
# Leopard's own mount_smbfs, smbutil, load_smbfs and the Finder use it. The kext of 10.6 (smb-431.11) is not taken: its requests to
# /dev/nsmb have another version, other structures and another order, which only 10.6's own programs speak.
#
# Usage: src/p17-kexts/smbfs/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel it is for, of a build of src/p20-xnu/build.sh
#   -o   gets smbfs.kext and smbfs.build
# Exits 0 with the path of the kext, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/PowerDarwin-roots-releases/sources-9L30/smb-348.7.tar.gz
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/smbfs.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/kext"
/usr/bin/bsdtar -xf "$source" -C "$tmp/kext" --strip-components 1
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
cd "$tmp/kext"
# the files and names its Xcode project gives; four places compute a value they do not use, and IOCreateThread is an old name
"$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p Info-smbfs_kext.plist -M smbfs_module_start:smbfs_module_stop \
  -I kernel -I kernel/sys5 -I kernel/mysys -I kernel/fs -D PRIVATE -D __APPLE_API_UNSTABLE -D NAMEDSTREAMS \
  -C -Wall -C -Werror -C -Wno-unused-value -C -Wno-deprecated-declarations -o "$out" \
  kernel/fs/smbfs/smbfs_{io,node,smb,subr,vfsops,vnops}.c \
  kernel/mysys/libkern/iconv{,_ces,_test,_xlat,_ces_if,_converter_if,_codepage,_utf8}.c \
  kernel/netsmb/{md4c,smb_compat4,smb_conn,smb_crypt,smb_dev,smb_gss,smb_iod,smb_rq,smb_smb,smb_subr,smb_trantcp,smb_usr}.c \
  kernel/netsmb/smb_sleephandler.cpp kernel/sys5/kern/subr_{kobj,mchain}.c
