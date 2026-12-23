#!/bin/bash
# P2: builds BootX, the booter Open Firmware starts, from Apple's BootX-81 brought to Mac OS X 10.6 for PowerPC. It is meant
# for 10A190, whose DVD has none; 10A96 has its own.
#
# Usage: src/p2-snowleopard/bootx.sh [-o OUT]
#   -o OUT   gets the files (default: work/p2-snowleopard/BootX of the main checkout)
# Leaves in OUT
#   bootx.bootinfo  what goes to /System/Library/CoreServices/BootX and /usr/standalone/ppc: a "<CHRP-BOOT>" header and
#   bootx.xcoff     the booter as XCOFF, for a partition of its own
#   unpatched/      the same two of the tag without a patch
#   compare.txt     unpatched/ beside the BootX of the 10.5.4 DVD and that of 10A96, by bootx_compare.py
#   commands.txt, messages.txt, sources.txt   the commands, what they said, and where each source came from
# The tag is taken from Apple's repository at each build (git archive) and patches/bootx/*.patch are applied in name order;
# one that needs fuzz or an offset fails. Files, flags and their order are those of the tag's makefiles; the compiler,
# assembler and linker those of src/p2-kextbuild/toolchain.sh. The tag's own macho-to-xcoff makes the XCOFF file (built for
# this Mac with xcoff_host.h, and the PowerPC thread state of cctools), its bootinfo.hdr is the header.
# The tag includes three headers that the 10.6 SDK lacks: IOHibernatePrivate.h of xnu, bootfiles.h of IOKitUser and
# AppleRAIDUserLib.h of AppleRAID (there is a published one only in apple.powerpc.darwin10).
# Prints the sha256 of the four files. Exits 0 when they are built and the unpatched one is like those two by
# bootx_compare.py, 1 when a step fails, 2 on usage. Half a minute.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
tools=$main/work/p2-kextbuild
sources=/Volumes/osport/resources/os/src/macosx
cctools=/Volumes/osport/resources/sdk/macosx/cctools
gcc=$tools/gcc/usr
cc1=$gcc/libexec/gcc/powerpc-apple-darwin10/4.2.1/cc1
as=$gcc/libexec/gcc/darwin/ppc/as
libgcc=$gcc/lib/gcc/powerpc-apple-darwin10/4.2.1
sdk=$tools/sdk/10A190
media=$tools/media

usage() { echo "bootx: $*" >&2; sed -n '5s/^# //p' "$0" >&2; exit 2; }
fail() { echo "bootx: $*" >&2; exit 1; }

out=$main/work/p2-snowleopard/BootX
while getopts :o: o; do
  case $o in o) out=$OPTARG ;; *) usage "option -$OPTARG" ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] || usage "$1"
for f in "$cc1" "$as" "$tools/ld64/ld64" "$libgcc/libcc_kext.a" "$sdk/usr/include/mach-o/loader.h" "$media"/{10.5.4,10A96}/usr/standalone/ppc/bootx.bootinfo; do
  [ -r "$f" ] || fail "cannot read $f (src/p2-kextbuild/toolchain.sh makes the tools)"
done
mkdir -p "$out"
out=$(cd "$out" && pwd)

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-bootx.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT
new=$tmp/new
mkdir -p "$new/unpatched" "$tmp/include/IOKit/storage/RAID" "$tmp/host/mach/ppc"
run() { echo "$*" | sed "s|$tmp|TMP|g" >> "$new/commands.txt"; "$@" >> "$new/messages.txt" 2>&1 || { tail -5 "$new/messages.txt" >&2; fail "failed: $*"; }; }

# take REPOSITORY REVISION PATH FILE: one file of a repository, and its line in sources.txt
take() {
  local commit
  commit=$(git -C "$1" rev-parse -q --verify "$2^{commit}") || fail "no $2 in $1"
  git -C "$1" show "$commit:$3" > "$4" || fail "no $3 in $2 of $1"
  echo "$1 $2 $commit $3" >> "$new/sources.txt"
}
take "$sources/xnu" xnu-1228.15.4 iokit/IOKit/IOHibernatePrivate.h "$tmp/include/IOKit/IOHibernatePrivate.h"
take "$sources/IOKitUser" IOKitUser-388.2.1 kext.subproj/bootfiles.h "$tmp/include/bootfiles.h"
take "$sources/apple.powerpc.darwin10" 75d0b0d8f7aeae488f0a2a4c400d1d8ff0a1b025 \
  src/releases/10.6.8/AppleRAID-4.0.6/AppleRAIDUserLib.h "$tmp/include/IOKit/storage/RAID/AppleRAIDUserLib.h"
for f in thread_status.h _structs.h; do take "$cctools" cctools-1035.1.102 "include/mach/ppc/$f" "$tmp/host/mach/ppc/$f"; done
echo "$sources/BootX BootX-81 $(git -C "$sources/BootX" rev-parse 'BootX-81^{commit}')" >> "$new/sources.txt"

# the files in the order of the makefiles: bootx.tproj/Makefile SUBPROJECTS, then CFILES of each
files=(sl/{main,macho,device_tree,display,drivers,elf,lzss,aescrypt,aeskey,aestab,bmdecompress,plist,raid}
  ci/{ci,ci_io,Control2,MAC-PARTS,sl_words}
  fs/{cache,ext2fs,ext2fs_bswap,fs,hfs,HFSCompare,net,ufs,ufs_byteorder,md5c}
  libclite/{bsearch,bswap,mem,prf,printf,sprintf,string,strtol,zalloc})

# build SOURCE FOLDER: the tag in SOURCE built into FOLDER
build() {
  local f dir name o=$1.o objects=()
  mkdir "$o"
  [ "$(cd "$1/bootx.tproj" && ls {sl,ci,fs,libclite}.subproj/*.c | wc -l)" -eq ${#files[@]} ] || fail "the tag has other files than are built"
  for f in "${files[@]}"; do
    dir=$1/bootx.tproj/${f%%/*}.subproj name=${f#*/}
    # Makefile.preamble: -Os -Wall -Wno-format; bootx.tproj/Makefile: -static -msoft-float. cc1 has no -static: the gcc
    # driver takes it as "no -fPIC".
    run arch -x86_64 "$cc1" -quiet -nostdinc -I"$1/bootx.tproj/include.subproj" -I"$dir" -I"$tmp/include" \
      -isystem "$libgcc/include" -isystem "$sdk/usr/include" \
      -F"$sdk/System/Library/Frameworks" -msoft-float -Os -Wall -Wno-format "$dir/$name.c" -o "$o/$name.s"
    run arch -x86_64 "$as" -arch ppc -static -force_cpusubtype_ALL -o "$o/$name.o" "$o/$name.s"
    objects+=("$o/$name.o")
  done
  # bootx.tproj/Makefile: -nostdlib -e _StartTVector -seg1addr 06600000, -lcc_kext. -new_linker: ld64 leaves a static file
  # to Apple's older linker otherwise; -pagezero_size 0: nothing goes before __TEXT, as with that one
  run arch -x86_64 "$tools/ld64/ld64" -new_linker -arch ppc -static -macosx_version_min 10.5 -pagezero_size 0 -no_uuid \
    -e _StartTVector -seg1addr 06600000 "${objects[@]}" "$libgcc/libcc_kext.a" -o "$o/bootx.macho"
  run "$tmp/macho-to-xcoff" "$o/bootx.macho" "$2/bootx.xcoff"
  cat "$1/bootx.tproj/bootinfo.hdr" "$2/bootx.xcoff" > "$2/bootx.bootinfo"
}

mkdir "$tmp/tag"
git -C "$sources/BootX" archive BootX-81 | tar -xf - -C "$tmp/tag" || fail "BootX-81 is not exported"
cp -R "$tmp/tag" "$tmp/patched"
run cc -w -std=gnu89 -I"$tmp/host" -include "$here/xcoff_host.h" -o "$tmp/macho-to-xcoff" "$tmp/tag/macho-to-xcoff.tproj/macho-to-xcoff.c"

build "$tmp/tag" "$new/unpatched"
for b in 10.5.4 10A96; do
  echo "beside $b" >> "$new/compare.txt"
  python3 -I "$here/bootx_compare.py" "$media/$b/usr/standalone/ppc/bootx.bootinfo" "$new/unpatched/bootx.bootinfo" >> "$new/compare.txt" ||
    { cat "$new/compare.txt" >&2; fail "BootX-81 as built here is not like the one of $b"; }
done

for p in "$here"/patches/bootx/*.patch; do
  [ -f "$p" ] || fail "no patches in $here/patches/bootx"
  patch --verbose -d "$tmp/patched" -p1 -F0 < "$p" > "$tmp/patch.txt" 2>&1 ||
    { grep -v '^|' "$tmp/patch.txt" >&2; fail "$p does not apply"; }
  grep '^Hunk ' "$tmp/patch.txt" > "$tmp/hunks.txt" || fail "$p changes nothing"
  if grep -vE '^Hunk #[0-9]+ succeeded at [0-9]+\.$' "$tmp/hunks.txt" >&2; then fail "$p does not apply as it is"; fi
  echo "src/p2-snowleopard/patches/bootx/$(basename "$p") sha256 $(shasum -a 256 < "$p" | cut -d' ' -f1)" >> "$new/sources.txt"
done
build "$tmp/patched" "$new"

rm -rf "${out:?}/unpatched"
cp -R "$new/." "$out/"
cd "$out"
shasum -a 256 bootx.bootinfo bootx.xcoff unpatched/bootx.bootinfo unpatched/bootx.xcoff
