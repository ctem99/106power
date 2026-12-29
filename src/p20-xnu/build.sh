#!/bin/bash
# P20: compiles tag xnu-1504.15.3 for 64-bit PowerPC on this Mac, or its common part for 32-bit: RELEASE PPC with -arch ppc64, by the tag's own makefiles,
# headers, MIG and config, with the tools of src/p6-xnu/tools.sh. On the tag's files come the project's own, src/p20-xnu/files/<path>,
# then files of a later xnu, src/p20-xnu/later.tsv (its head), then src/p20-xnu/patches/*.patch (patch -p1 -F0, in name order).
# With XNU_BUILD_KERNEL=1 all of it, linked into the kernel: .obj/RELEASE_PPC/mach_kernel, and mach_kernel.sys with its symbols.
# Without it osfmk, libkern, pexpert, iokit and libsa, and no kernel: osfmk/ppc and osfmk/chud/ppc, the machine's own part, are
# left out of the list of files (osfmk/conf/files.ppc) in the work copy, and with them assym.s, which is made from osfmk/ppc.
# XNU_BUILD_MACHINE=1 leaves in what a test links of them, the files of $machine below, and makes assym.s.
#
# Usage: src/p20-xnu/build.sh
#   XNU_BUILD_JOBS=<n>       compilers at once (default 4)
#   XNU_BUILD_PATCHES=<dir>  another folder than src/p20-xnu/patches
#   XNU_BUILD_DIR=<dir>      another folder than work/p20-xnu/common of the main checkout (common-<name> for a worktree)
#   XNU_BUILD_MACHINE=1      with the 64-bit files of osfmk/ppc; give it an XNU_BUILD_DIR of its own
#   XNU_BUILD_BSD=1          bsd and security too
#   XNU_BUILD_KERNEL=1       the whole kernel; give it an XNU_BUILD_DIR of its own
#   XNU_BUILD_ARCH=ppc       32-bit objects of the same source and the same lists, for the 32-bit kernel (plan: P38), into common32 beside
#                            common: with XNU_BUILD_BSD=1 or without, not with the machine's part, whose patches are for 64 bits only
#   XNU_BUILD_FRESH=1        compile everything anew: the objects of earlier runs in the folder are removed first
#   XNU_BUILD_KEEP=1         go on after a file that fails, to see all of them (still exits 1)
# In the folder: xnu-1504.15.3/ the patched source, .obj/ and .sym/ beside it (objects under .obj/RELEASE_PPC/<part>/RELEASE),
# build.log, places.txt: what the compiler says of 64-bit values in 32 bits and of pointers and integers of different sizes.
# A file whose content has not changed keeps its time, so that a second run compiles what a change concerns, and places.txt
# then speaks of these files only; a changed makefile, *.defs or conf file, and every new header, needs XNU_BUILD_FRESH=1.
# A folder may be a copy of another one (cp -c -R), which spares compiling all of it: it then builds its own source.
# Prints the folder and nothing else on stdout; exits 0 when all is compiled, 1 when a step fails, 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
xnu=/Volumes/osport/resources/os/src/macosx/xnu
tag=xnu-1504.15.3
jobs=${XNU_BUILD_JOBS:-4}
patches=${XNU_BUILD_PATCHES:-$here/patches}
bsd=${XNU_BUILD_KERNEL:-}${XNU_BUILD_BSD:-}
machine='start.s aligned_data.s ppc_init.c model_dep.c cpu.c cpu_table.c opal.c opal_asm.s memory_handover.c
  lowmem_vectors.s hw_exception.s Emulate.s Emulate64.s AltiAssist.s Firmware.s FirmwareC.c savearea.c savearea_asm.s
  cswtch.s pcb.c status.c trap.c interrupt.c machine_routines.c machine_routines_asm.s machine_task.c movc.s misc_asm.s
  facility.s cache.s bits.s bcopy.s bzero.s _setjmp.s hw_lock.s locks_ppc.c atomic_switch.s rtclock.c etimer.c pms.c pmsCPU.c
  PseudoKernel.c PPCcalls.c conf.c hw_vm.s skiplists.s
  pmap.c mappings.c ppc_vm_init.c io_map.c memory_free.c'
fail() { echo "build: $*" >&2; exit 1; }
if [ $# -ne 0 ] || ! [[ $jobs =~ ^[1-9][0-9]*$ ]]; then echo "usage: $0" >&2; exit 2; fi
export LC_ALL=C

main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
arch=${XNU_BUILD_ARCH:-ppc64}
name=common
case $arch in
  ppc64) ;;
  ppc) name=common32; [ -z "${XNU_BUILD_KERNEL:-}${XNU_BUILD_MACHINE:-}" ] || fail "osfmk/ppc is for 64 bits only: XNU_BUILD_ARCH=ppc without XNU_BUILD_KERNEL and XNU_BUILD_MACHINE" ;;
  *) echo "build: XNU_BUILD_ARCH is ppc64 or ppc" >&2; exit 2 ;;
esac
[ "$root" = "$main" ] || name=$name-$(basename "$root")
dir=${XNU_BUILD_DIR:-$main/work/p20-xnu/$name}
tools=$("$root/src/p6-xnu/tools.sh") || fail "no tools (src/p6-xnu/tools.sh)"
mkdir -p "$dir"
dir=$(cd "$dir" && pwd)
src=$dir/$tag obj=$dir/$tag.obj sym=$dir/$tag.sym
exec 9> "$dir/lock"
/usr/bin/lockf -s -t 0 9 || { echo "build: waiting for the run that builds in $dir" >&2; /usr/bin/lockf -s 9; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p20-xnu.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT

# the source as it is to be
mkdir "$tmp/x" "$tmp/t"
git -C "$xnu" archive "$tag" | /usr/bin/bsdtar -xf - -C "$tmp/x"
# whole files: a change to a file of the tag is a patch, never a file
(cd "$here/files" && find . -type f ! -name '.*') > "$tmp/own"
while IFS= read -r f; do
  [ ! -e "$tmp/x/$f" ] || fail "src/p20-xnu/files/${f#./} is a file of $tag: it takes a patch"
  mkdir -p "$(dirname "$tmp/x/$f")"
  cat "$here/files/$f" > "$tmp/x/$f"
done < "$tmp/own"
while IFS=$'\t' read -r from later to; do
  case $from in '' | '#'*) continue ;; esac
  to=${to:-$from}
  mkdir -p "$(dirname "$tmp/x/$to")"
  git -C "$xnu" show "$later:$from" > "$tmp/x/$to" || fail "later.tsv: no $from in $later"
done < "$here/later.tsv"
for p in "$patches"/*.patch; do
  [ -e "$p" ] || fail "no patches in $patches"
  /usr/bin/patch -s -N -E -p1 -F0 -d "$tmp/x" < "$p" > "$tmp/patch.txt" 2>&1 || fail "$p does not apply: $(paste -sd ' ' - < "$tmp/patch.txt")"
done
find "$tmp/x" -name '*.orig' -delete
# config is where the tools are
sed -i '' "s|^set CONFIG_DIR=/usr/bin\$|set CONFIG_DIR=$tools/usr/bin|" "$tmp"/x/*/conf/tools/doconf/doconf.csh
if [ $arch = ppc ]; then  # what patch 0101 changed for 64 bits, back as the tag has it
  sed -i '' -e 's/^\(ARCH_FLAGS_PPC[[:space:]]*= -arch ppc\)64$/\1/' -e '/^export CFLAGS_PPC/,/[^\\]$/{s/ -D__ppc__//;s/ -DLP64//;s/-Wshorten-64-to-32 //;}' \
    -e '/^export CFLAGS_[A-Z]*PPC[[:space:]]*=/s/-mcpu=970/-mcpu=750 -mmultiple/' "$tmp/x/makedefs/MakeInc.def"
  ! grep -E '^(ARCH_FLAGS_PPC|export CFLAGS_[A-Z]*PPC).*(ppc64|LP64|970)' "$tmp/x/makedefs/MakeInc.def" >&2 || fail "makedefs/MakeInc.def still names 64 bits"
fi
if [ -z "${XNU_BUILD_KERNEL:-}" ]; then  # no kernel is linked; the machine's part is left out
  sed -i '' 's/^do_build_all: do_build_mach_kernel$/do_build_all:/' "$tmp/x/makedefs/MakeInc.rule"
  awk -v kept="${XNU_BUILD_MACHINE:+${machine//$'\n'/ }}" '
    BEGIN { n = split(kept, f); for (i = 1; i <= n; i++) keep["osfmk/ppc/" f[i]] = 1 }
    !/^osfmk\/(chud\/)?ppc\// || $1 in keep' "$tmp/x/osfmk/conf/files.ppc" > "$tmp/files.ppc"
  cat "$tmp/files.ppc" > "$tmp/x/osfmk/conf/files.ppc"
  [ -n "${XNU_BUILD_MACHINE:-}" ] || sed -i '' -e 's/^\(\$(COMPONENT)\.o: \$(LDOBJS)\) assym\.s$/\1/' -e '/^\${SOBJS}: assym\.s$/d' "$tmp/x/osfmk/conf/Makefile.template"
fi
[ -z "${XNU_BUILD_FRESH:-}" ] || rm -rf "${obj:?}" "${sym:?}"
mkdir -p "$src" "$obj" "$sym"
# a folder copied from another one: the makefiles and lists made there name the other one's source and objects
was=$(sed -n 's/^SOURCE_DIR=//p' "$obj/RELEASE_PPC/osfmk/RELEASE/Makefile" 2> /dev/null | head -1) || was=
if [ -n "$was" ] && [ "$was" != "$src" ]; then
  was=${was%/*}
  echo "build: $dir is a copy of $was; what was made there is brought to name this folder" >&2
  { /usr/bin/grep -rlIF -- "$was/" "$obj" "$sym" || true; } | while IFS= read -r f; do  # each keeps its date: nothing is compiled for it
    sed "s|${was//./\\.}/|$dir/|g" "$f" > "$tmp/named"
    touch -r "$f" "$tmp/named"
    cat "$tmp/named" > "$f"
    touch -r "$tmp/named" "$f"
  done
fi
/usr/bin/rsync -rlc --delete "$tmp/x/" "$src/"

args=()
while read -r a; do args+=("$a"); done < "$tools/1504.args"
rm -f "$dir/places.txt"
rc=0
for target in exporthdrs all; do
  # nothing of the caller's environment reaches the makefiles; WERROR: gcc's warnings go to places.txt
  (cd "$src" && env -i HOME="$HOME" TMPDIR="$tmp/t" LC_ALL=C TZ=UTC MACOSX_DEPLOYMENT_TARGET=10.6 \
    PATH="$tools/usr/bin:/usr/bin:/bin:/usr/sbin:/sbin" SRCROOT="$src" OBJROOT="$obj" SYMROOT="$sym" DSTROOT="$dir/dst" \
    /usr/bin/make ${XNU_BUILD_KEEP:+-k} "${args[@]}" WERROR= MAKEJOBS="--jobs=$jobs" TARGET_CONFIGS="RELEASE PPC DEFAULT" \
    $([ $target = exporthdrs ] || echo CONFIG_SUBDIRS= CONFIG_SUBDIRS_PPC=) ALL_SUBDIRS="$([ $target = exporthdrs ] && echo iokit osfmk bsd pexpert libkern libsa security || echo osfmk libkern pexpert iokit libsa ${bsd:+bsd security})" \
    $target) > "$dir/$target.log" 2>&1 || { rc=1; [ -n "${XNU_BUILD_KEEP:-}" ] || break; }
done
cat "$dir/exporthdrs.log" "$dir/all.log" > "$dir/build.log" 2> /dev/null || true
grep -hE 'shortens 64-bit|cast (from|to) (pointer|integer).*different size|loses precision|makes (pointer|integer) from|shift count >= width|overflow in implicit' \
  "$dir/build.log" | sort -u > "$dir/places.txt" || true
if [ $rc -ne 0 ]; then
  grep -E '(: error|: undefined|not defined|No such file|No rule to make|\*\*\*)' "$dir/build.log" | head -20 >&2 || true
  fail "make failed: $dir/build.log"
fi
echo "$dir"
