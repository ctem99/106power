#!/bin/bash
# The trial of Apple's kernel file for little-endian PowerPC: a few files of xnu's osfmk, compiled by Homebrew's clang into
# 64-bit ELF objects and laid out as one Mach-O file by layout.py and machofile.py. The kernel is not whole and is not
# run: names the few files need of the others all lead to trial_absent, and the arm64 headers and options stand in for a
# machine layer that is not written yet.
#
# Usage: src/p29-xnu/kernfile/build.sh
#   P29_KERNFILE_DIR=<dir>   another folder than work/p29-xnu/kernfile of the main checkout
#   P29_JOBS=<n>             compilers at once (default 4)
# In the folder: xnu/ the source with patches/*.patch, obj/ (option headers, objects), gen/ (generated headers),
# kernel.ld, absent.txt (the names that lead to trial_absent), kernel.elf, kernel.macho, build.log.
# Prints the folder and nothing else on stdout; exits 0 when the file is made, 1 when a step fails.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(cd "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
source=/Volumes/osport/resources/os/src/macosx/xnu
tag=xnu-12377.121.6
work=${P29_KERNFILE_DIR:-$main/work/p29-xnu/kernfile}
jobs=${P29_JOBS:-4}
files='static_if_common kalloc zalloc startup btlog remote_time'
address=0xc000000000000000      # the trial's; the kernel's own is chosen with its memory map
case $(uname -m) in
  arm64) llvm=/opt/homebrew/opt/llvm/bin; ld=/Volumes/osport/common/binutils-ppc64-arm64/bin/powerpc64-linux-gnu-ld ;;
  *) llvm=/usr/local/opt/llvm/bin; ld=/Volumes/osport/common/binutils-ppc64/bin/powerpc64-linux-gnu-ld ;;
esac

mkdir -p "$work"
exec 3>&1 >"$work/build.log" 2>&1
trap 'echo "build.sh: failed, see $work/build.log" >&3; tail -5 "$work/build.log" >&3' ERR
cd "$work"

# The source, taken anew when the tag or a patch has changed
key=$( { git -C "$source" rev-parse "$tag^{commit}"; cat "$here"/patches/*.patch "$here/build.sh"; } | shasum -a 256 | cut -d' ' -f1)
if [ "$(cat xnu.key 2>/dev/null || true)" != "$key" ]; then
  rm -rf xnu obj gen xnu.key
  mkdir -p xnu obj gen
  git -C "$source" archive "$tag" osfmk bsd libkern iokit pexpert EXTERNAL_HEADERS security san config SETUP | tar -xf - -C xnu
  for p in "$here"/patches/*.patch; do patch -d xnu -p1 -F0 <"$p"; done

  # Option headers, by the source's own config tool for the arm64 virtual machine's kernel
  export OBJROOT=$work/obj SRCROOT=$work/xnu
  t=obj/SETUP/config; s=xnu/SETUP/config; mkdir -p "$t"
  bison -y -d -o $t/parser.c $s/parser.y
  flex --header-file=$t/lexer.yy.h -o $t/lexer.yy.c $s/lexer.l
  cc -w -O0 -DYY_NO_INPUT -I$s -I$t -o $t/config $s/{externs,main,mkheaders,mkioconf,mkmakefile,openp,searchp}.c \
    $t/lexer.yy.c $t/parser.c
  b=$work/obj/osfmk/RELEASE; mkdir -p "$b"
  (cd "$b" && SOURCE=$work/xnu/osfmk/conf TARGET=$b csh -f "$work/xnu/SETUP/config/doconf" -c -cpu arm64 -soc vmapple \
    -platform MacOSX -d "$b" -s "$work/xnu/osfmk/conf" -m "$work/xnu/config" RELEASE)
  python3 - "$b/Makefile" >gen/defines.rsp <<'P'
import shlex, sys
line = next(l for l in open(sys.argv[1]) if l.startswith('export CONFIG_DEFINES'))
for d in shlex.split(line.split('=', 1)[1]):
    print('"%s"' % d.replace('"', '\\"'))
P
  echo '#define CONFIG_DTRACE 0' >"$b/config_dtrace.h"          # its probes are written in arm64 instructions

  # Headers made by MIG, the list of osfmk/mach/Makefile
  mkdir -p gen/mach gen/san gen/libkern
  for h in $(sed -n '/^MIG_UUHDRS/,/^$/p;/^MIG_KUHDRS/,/^$/p' xnu/osfmk/mach/Makefile | grep -o '[a-z_0-9]*\.h' | sort -u); do
    n=${h%.h}
    [ -f "xnu/osfmk/mach/$n.defs" ] || continue
    (cd gen/mach && mig -DMACH_KERNEL_PRIVATE -DKERNEL_SERVER=1 -DKERNEL_USER=1 -DKERNEL -DKERNEL_PRIVATE \
      -DXNU_KERNEL_PRIVATE -D__arm64__ -DLP64 -novouchers -I../../xnu/osfmk -I../../xnu/bsd -user /dev/null \
      -server "${n}_server.c" -sheader "${n}_server.h" -header "$h" "../../xnu/osfmk/mach/$n.defs")
  done
  for h in xnu/san/memory/*.h xnu/san/coverage/*.h; do ln -s "../../$h" gen/san/; done
  # The version header; the source as published names no version, so this one is only a filler
  cp xnu/libkern/libkern/version.h.template gen/libkern/version.h
  echo 25.0.0 >gen/xnuVersion
  (cd gen/libkern && OBJROOT=.. KERNEL_BUILD_DATE=trial KERNEL_BUILD_OBJROOT=trial perl ../../xnu/config/newvers.pl version.h)
  echo "$key" >xnu.key
fi

# The flags: DEFINES, CFLAGS_GEN and CFLAGS_ARM64 of makedefs/MakeInc.def as far as they concern these files; what the
# source asks of Apple's compiler by name (__APPLE__, __MACHO__) is given, and the ELF target's own names are taken away.
cat >gen/flags.rsp <<F
--target=powerpc64le-unknown-linux-gnu -mcpu=pwr8 -msoft-float -mno-altivec -mno-vsx -mlong-double-64
-std=gnu11 -O2 -ffreestanding -fno-builtin -fno-common -fblocks -fsigned-char -fno-pic -mcmodel=medium
-fno-stack-protector -fno-asynchronous-unwind-tables -nostdlibinc
-Wno-unknown-warning-option -Wno-attributes -Wno-unknown-pragmas
-U__linux__ -U__linux -Ulinux -U__gnu_linux__ -U__ELF__ -D__APPLE__=1 -D__APPLE_CC__=6000 -D__MACHO__=1
-DAPPLE -DKERNEL -DKERNEL_PRIVATE -DXNU_KERNEL_PRIVATE -DPRIVATE -DMACH_KERNEL_PRIVATE -DLP64 -DPAGE_SIZE_FIXED
-Dvolatile=__volatile -DXNU_KERN_EVENT_DATA_IS_VLA
-Darm64 -DARM64 -D__ARM64__ -D__arm64__=1 -DARM_LARGE_MEMORY=1 -DARM64_BOARD_CONFIG_VMAPPLE
-DVM_KERNEL_LINK_ADDRESS=$address
@gen/defines.rsp
-include $here/include/ppc64le_trial.h -include obj/osfmk/RELEASE/meta_features.h
-I$here/include -Igen -Iobj/osfmk/RELEASE -Ixnu/osfmk -Ixnu/bsd -Ixnu/libkern -Ixnu/iokit -Ixnu/pexpert
-Ixnu/EXTERNAL_HEADERS -Ixnu/security -Ixnu -Ixnu/san -Ixnu/osfmk/libsa
F
mkdir -p obj/kern; rm -f obj/kern/*.o
printf '%s\n' $files | xargs -P "$jobs" -I{} "$llvm/clang" @gen/flags.rsp -c xnu/osfmk/kern/{}.c -o obj/kern/{}.o
"$llvm/clang" --target=powerpc64le-unknown-linux-gnu -mcpu=pwr8 -c "$here/start.S" -o obj/kern/start.o

objects=obj/kern/start.o
for f in $files; do objects="$objects obj/kern/$f.o"; done
python3 "$here/layout.py" "$llvm/llvm-readelf" "$llvm/llvm-nm" $address kernel.ld $objects
"$llvm/llvm-nm" -u -j $objects | grep -v ':$' | sort -u >wanted.txt
"$llvm/llvm-nm" -U -j $objects | grep -v ':$' | sort -u >defined.txt
comm -23 wanted.txt defined.txt \
  | grep -v -e '^$' -e '^\.TOC\.$' -e '^section\$' -e '^segment\$' -e '^_mh_execute_header$' >absent.txt
sed 's/.*/--defsym=&=trial_absent/' absent.txt >absent.rsp
"$ld" -m elf64lppc -static -nostdlib --no-gc-sections \
  --no-warn-rwx-segments -T kernel.ld -o kernel.elf @absent.rsp $objects
python3 "$here/machofile.py" kernel.elf kernel.macho
trap - ERR
echo "$work" >&3
