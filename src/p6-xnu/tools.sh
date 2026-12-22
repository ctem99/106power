#!/bin/bash
# P6: the tools that the makefiles of xnu-1228.15.4 call (makedefs/MakeInc.cmd) and this Mac lacks, put into
# work/p6-xnu/tools/ of the main checkout as those makefiles expect them under NEXT_ROOT. tools.tsv names each, its
# source and version. Those that xnu-1504.15.3 needs in another version or place lie under 1504/ in it; the others serve
# both.
#   package  taken from the 10A190 DVD, where they have an x86_64 slice, which macOS runs through Rosetta
#   source   built here for x86_64 from Apple's source: the DVD has them not at all or for i386 and ppc alone
#   wrapper  cc, c++, as and ld: Apple's gcc driver and the compilers and assembler of work/p2-kextbuild/, which
#            src/p2-kextbuild/toolchain.sh makes (that folder is linked to and never written), and ld64: the source and patches
#            of src/p2-kextbuild/ with ld64-short-difference.patch, without which it cannot link the kernel's commpage objects
#   library  libkld.a, which libsa of xnu-1228.15.4 links in and no Mac OS X carries: for ppc, with the compilers here and
#            the kernel headers that the tag's own makefiles install with these tools
# A build puts them in place of MakeInc.cmd's paths by the make variables of 1228.args (1504.args), one a line:
#   v=(); while read -r a; do v+=("$a"); done < <tools>/1228.args
#   LC_ALL=C PATH=<tools>/usr/bin:$PATH /usr/bin/make "${v[@]}" WERROR= TARGET_CONFIGS="RELEASE PPC DEFAULT" all
# LC_ALL=C since this Mac's sed stops at a byte that is no UTF-8 (osfmk/ppc/hw_vm.s); WERROR= since gcc 4.2 warns where the
# tag's own compiler did not (osfmk/ppc/trap.c line 953).
# doconf.csh alone starts a tool by a path no variable changes: /usr/bin/config (its CONFIG_DIR).
# Needs: macOS with Rosetta, the command line tools, hdiutil, xar, bsdtar, git, cmake, ninja; about 300 MB for a while in TMPDIR.
# Usage: src/p6-xnu/tools.sh   XNU_TOOLS_DIR=<folder> makes them there instead; XNU_TOOLS_JOBS compilers at once (default 4)
# Prints the folder; exits 0 when all is there (made again only when this script, tools.tsv or a patch has changed), else 1.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
R=/Volumes/osport/resources
dvd=$R/os/install/macosx/MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso
jobs=${XNU_TOOLS_JOBS:-4}

fail() { echo "tools: $*" >&2; exit 1; }
[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
for t in hdiutil xar bsdtar git cc ar patch shasum arch sed cmake ninja; do command -v "$t" > /dev/null || fail "no $t"; done
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
kext=$main/work/p2-kextbuild
[ -f "$kext/versions.txt" ] || fail "no tools in $kext: run src/p2-kextbuild/toolchain.sh"
dir=${XNU_TOOLS_DIR:-$main/work/p6-xnu/tools}
mkdir -p "$(dirname "$dir")"
dir=$(cd "$(dirname "$dir")" && pwd)/$(basename "$dir")
ld64_patches=("$root"/src/p2-kextbuild/ld64-*.patch "$here/ld64-short-difference.patch")
stamp=$(cd "$here" && shasum -a 256 tools.sh tools.tsv ./*.patch; cat "${ld64_patches[@]}" | shasum -a 256; echo "$dir $kext")
current() { [ "$(cat "$dir/stamp" 2> /dev/null)" = "$stamp" ]; }
if current; then echo "$dir"; exit 0; fi
if [ -e "$dir" ] && [ ! -f "$dir/stamp" ]; then fail "$dir is not from tools.sh"; fi

# One run at a time makes them; another waits. A lock whose process is gone is taken over.
lock=$dir.lock
until mkdir "$lock" 2> /dev/null; do
  holder=$(cat "$lock/pid" 2> /dev/null || true)
  if [ -n "$holder" ] && ! kill -0 "$holder" 2> /dev/null; then rm -rf "${lock:?}"; continue; fi
  sleep 2
done
echo $$ > "$lock/pid"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6-xnu-tools.XXXXXX")
new=$dir.new.$$               # on the target's volume, so that it is moved into place whole
mnt=
finish() {
  if [ -n "$mnt" ]; then hdiutil detach "$mnt" > /dev/null 2>&1 || echo "tools: $mnt is still attached" >&2; fi
  rm -rf "${tmp:?}" "${new:?}" "${lock:?}"
}
trap finish EXIT
set -E
trap 'echo "tools: stopped at line $LINENO: $BASH_COMMAND" >&2' ERR       # no silent end
trap 'exit 1' INT TERM
if current; then echo "$dir"; exit 0; fi
mkdir "$new"
log=$dir.log
: > "$log"
quietly() { echo "+ $*" >> "$log"; "$@" >> "$log" 2>&1 || fail "$(basename "$1"): $log"; }

# what the DVD holds: package, sha256 of the package (read 2026-12-21 from the image whose sha256 its _SOURCE.md has)
packages=$tmp/dvd
mkdir "$packages" "$tmp/mnt"
hdiutil attach -readonly -nobrowse -noverify -noautofsck -shadow "$tmp/shadow" -mountpoint "$tmp/mnt" "$dvd" \
  > "$tmp/attach.txt" 2>&1 || fail "attach: $(tail -1 "$tmp/attach.txt")"
mnt=$tmp/mnt
package() {      # package FILE SHA256 PATTERN...
  local file=$1 sum=$2 have
  shift 2
  have=$(shasum -a 256 "$file" | cut -d' ' -f1)
  [ "$have" = "$sum" ] || fail "$file has sha256 $have"
  xar -xf "$file" -C "$tmp" Payload
  bsdtar -xf "$tmp/Payload" -C "$packages" "$@"
  rm "$tmp/Payload"
  chmod -R u+rwX "$packages"
}
xcode="$mnt/Optional Installs.localized/Xcode Tools/Packages"
package "$xcode/gcc4.2.pkg" 82c037af3f747408ed1ba30a726cbe95e3a654ab970bff4b644730193bec4d9b './usr/bin/*'
package "$xcode/DeveloperToolsCLI.pkg" 16d67d2e471c524d3f653f9d537123cd9419897a645f157df1d351d70148f4c9 \
  './usr/bin/*' './usr/libexec/gcc/darwin/ppc64/*' './usr/share/bison/*'
package "$mnt/System/Installation/Packages/BSD.pkg" cfa708a706904b7e180c3bba82a34e78031f63c066099e5216bf2033bc3cd250 \
  ./usr/bin/lipo ./usr/bin/md
[ "$(shasum -a 256 "$mnt/usr/bin/gnutar" | cut -d' ' -f1)" = c094e12faa7fda1da5bca183bd7ee1b942fef4cdf99c994b54ce58f663e8514e ] \
  || fail "the DVD's gnutar is another"
cp "$mnt/usr/bin/gnutar" "$packages/usr/bin/gnutar"
hdiutil detach "$mnt" > /dev/null 2>&1 || fail "$mnt does not detach"
mnt=
while IFS=$'\t' read -r tool kind _; do
  if [ "$kind" = package ]; then
    mkdir -p "$new/$(dirname "$tool")"
    cp "$packages/$tool" "$new/$tool"
    case $(file -b "$new/$tool") in *x86_64*|*script*) ;; *) fail "$tool has no x86_64 slice" ;; esac
  fi
done < "$here/tools.tsv"

# source_of NAME REPOSITORY TAG PATH...: the paths of the tag, in $tmp/NAME
source_of() {
  local name=$1 repository=$2 tag=$3
  shift 3
  mkdir -p "$tmp/$name"
  git -C "$repository" archive "$tag" "$@" | bsdtar -xf - -C "$tmp/$name"
}
sdk=$R/sdk/macosx
os=$R/os/src/macosx
fork=$sdk/llvm-powerpc-apple-darwin/extern
source_of boot-60.1 "$sdk/bootstrap_cmds" bootstrap_cmds-60.1 migcom.tproj
source_of boot-72 "$sdk/bootstrap_cmds" bootstrap_cmds-72 migcom.tproj config.tproj relpath.tproj decomment.tproj
source_of dtrace "$sdk/dtrace" dtrace-78 head sys libelf libdwarf tools/ctfconvert darwin_shim.c
source_of iberty "$sdk/gcc" gcc-5646 include libiberty
source_of cctools "$fork/cctools" 7a7b7f4 include libstuff misc/seg_hack.c port
source_of setsegname "$os/xnu" xnu-1699.32.7 SETUP/setsegname
source_of kst-117.4 "$os/kext_tools" kext_tools-117.4 kextsymboltool.c
source_of kst-180.2.1 "$os/kext_tools" kext_tools-180.2.1 kextsymboltool.c
source_of iokituser "$os/IOKitUser" IOKitUser-388.53.30 kext.subproj/KXKextManager.h
source_of ld64 "$fork/ld64" 8875eb2d150ae0074c2d1a852da7500aec23eff5      # the commit of src/p2-kextbuild/toolchain.sh
source_of kld "$sdk/cctools" cctools-667.3 ld libstuff libmacho include
source_of xnu "$os/xnu" xnu-1228.15.4
for p in "${ld64_patches[@]}"; do patch -s -d "$tmp/ld64" -p1 < "$p"; done
patch -s -d "$tmp/boot-60.1" -p1 < "$here/migcom-60.1-x86_64.patch"
patch -s -d "$tmp/boot-72" -p1 < "$here/migcom-72-x86_64.patch"
patch -s -d "$tmp/dtrace" -p1 < "$here/ctf-segment-address.patch"

# Old C: what clang now takes for an error is let through (no prototype, no return type); -std=gnu89 and -fcommon as gcc 4.2 had it
cflags=(-arch x86_64 -O2 -mmacosx-version-min=10.15 -std=gnu89 -fcommon -w)
bin=$new/usr/local/bin
mkdir -p "$bin" "$new/usr/libexec" "$new/1504/usr/bin" "$new/1504/usr/libexec" "$new/1504/usr/local/bin"

export M4=$packages/usr/bin/gm4 BISON_PKGDATADIR=$packages/usr/share/bison    # this Mac's bison comes with Xcode alone
grammar() {      # grammar FOLDER LEXER [flex option]: the C files of its .l and its parser.y
  (cd "$1" && quietly "$packages/usr/bin/flex" ${3:+"$3"} -o "$2.c" "$2.l" \
    && quietly "$packages/usr/bin/bison" -y -d -o parser.c parser.y)
}
for v in 60.1 72; do
  d=$tmp/boot-$v/migcom.tproj
  case $v in 60.1) to=$new ;; 72) to=$new/1504 ;; esac
  rm "$d/handler.c"           # not in Apple's Makefile either
  grammar "$d" lexxer
  echo "char *MigGenerationDate = \"by src/p6-xnu/tools.sh\"; char *MigMoreData = \"bootstrap_cmds-$v\";" > "$d/ident.c"
  quietly cc "${cflags[@]}" -I"$d" -o "$to/usr/libexec/migcom" "$d"/*.c
done
install -m 755 "$tmp/boot-60.1/migcom.tproj/mig.sh" "$new/usr/bin/mig"
sed "s|^  xcrunPath=\"/usr/bin/xcrun\"|  xcrunPath=\"$dir/1504/usr/bin/xcrun\"|" "$tmp/boot-72/migcom.tproj/mig.sh" \
  > "$new/1504/usr/bin/mig"
grep -qF "$dir/1504/usr/bin/xcrun" "$new/1504/usr/bin/mig" || fail "mig.sh of bootstrap_cmds-72 names no xcrun"
chmod 755 "$new/1504/usr/bin/mig"

d=$tmp/boot-72
grammar "$d/config.tproj" lexer -l
quietly cc "${cflags[@]}" -DCMU -DLOCALARCHITECTURE -I"$d/config.tproj" -o "$new/usr/bin/config" "$d"/config.tproj/*.c
for t in relpath decomment; do quietly cc "${cflags[@]}" -o "$bin/$t" "$d/$t.tproj/$t.c"; done

# cctools takes its Mach-O and thread state headers from the DVD's SDK: this Mac's no longer have them
d=$tmp/cctools
stuff=()
for f in "$d"/libstuff/*.c; do case $f in */lto.c) ;; *) stuff+=("$f") ;; esac; done
[ -d "$kext/sdk/10A190" ] || fail "no 10A190 SDK in $kext: run src/p2-kextbuild/toolchain.sh"
# objects FOLDER COMPILER OPTION... -- FILE...: each file's object, into the folder
objects() {
  local out=$1 compiler=$2 options=()
  shift 2
  while [ "$1" != -- ]; do options+=("$1"); shift; done
  shift
  mkdir "$out"
  echo "+ $compiler ${options[*]} -c ($# files, into $out)" >> "$log"
  (cd "$out" && printf '%s\0' "$@" | xargs -0 -n 12 -P "$jobs" "$compiler" "${options[@]}" -c) >> "$log" 2>&1 || fail "$compiler: $log"
}
objects "$tmp/o-seg_hack" cc "${cflags[@]}" -mmacosx-version-min=10.6 -isysroot "$kext/sdk/10A190" -DDYLD_BOOL=bool \
  -I"$d/include" -I"$d/port/darwin" -include "$d/port/darwin/cctools-compat.h" -- \
  "${stuff[@]}" "$d/misc/seg_hack.c" "$d/port/common/map_fd.c" "$d/port/common/vers.c"
quietly cc -arch x86_64 -mmacosx-version-min=10.15 -o "$bin/seg_hack" "$tmp"/o-seg_hack/*.o
quietly cc "${cflags[@]}" -o "$bin/setsegname" "$tmp/setsegname/SETUP/setsegname/setsegname.c"

mkdir -p "$tmp/headers/IOKit/kext" "$tmp/headers/mach-o"
cp "$tmp/iokituser/kext.subproj/KXKextManager.h" "$tmp/headers/IOKit/kext/"
: > "$tmp/headers/mach-o/kld.h"       # included, nothing of it used; no SDK has it now
quietly cc "${cflags[@]}" -I"$tmp/headers" -framework CoreFoundation -lc++abi \
  -o "$bin/kextsymboltool" "$tmp/kst-117.4/kextsymboltool.c"
quietly cc "${cflags[@]}" -lc++abi -o "$new/1504/usr/local/bin/kextsymboltool" "$tmp/kst-180.2.1/kextsymboltool.c"

# the sources of each program, its defines and libraries: dtrace.xcodeproj of the tag
d=$tmp/dtrace
c=$d/tools/ctfconvert
options=("${cflags[@]}" -D_INT64_TYPE -D_LONGLONG_TYPE -D_ILP32 -I"$d/head" -I"$d/sys" -I"$d/libelf" -I"$d/libdwarf"
  -I"$d/libdwarf/cmplrs" -I"$c")
rm "$d/libelf/lintsup.c" "$d/libdwarf/malloc_check.c"       # in no target
objects "$tmp/o-elf" cc "${options[@]}" -- "$d"/libelf/*.c
objects "$tmp/o-dwarf" cc "${options[@]}" -- "$d"/libdwarf/*.c
objects "$tmp/o-ctf" cc "${options[@]}" -- "$c"/*.c "$d/darwin_shim.c"
objects "$tmp/o-iberty" cc "${cflags[@]}" -DHAVE_STDLIB_H -DHAVE_STRING_H -DHAVE_ALLOCA_H -I"$tmp/iberty/include" -- \
  "$tmp"/iberty/libiberty/{cplus-dem,cp-demangle,xmalloc,xstrdup,safe-ctype}.c
quietly ar rcs "$tmp/lib.a" "$tmp"/o-elf/*.o "$tmp"/o-dwarf/*.o "$tmp"/o-iberty/*.o
program() {      # program NAME OBJECT...
  local name=$1 o list=()
  shift
  for o in "$@" darwin_shim alist ctf fifo hash iidesc input list memory output stack strtab symbol tdata traverse util; do
    list+=("$tmp/o-ctf/$o.o")
  done
  quietly cc -arch x86_64 -mmacosx-version-min=10.15 -o "$bin/$name" "${list[@]}" "$tmp/lib.a" -lz -lc++abi
}
program ctfconvert ctfconvert stabs merge st_parse st_bugs dwarf
program ctfmerge ctfmerge merge utils dwarf st_bugs st_parse stabs barrier
program ctfdump dump utils

quietly cmake -S "$tmp/ld64" -B "$tmp/ld64-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DCCTOOLS_INCLUDE="$fork/cctools/include" -DLLVM_SOURCE_INCLUDE="$fork/llvm-project/llvm/include"
quietly ninja -C "$tmp/ld64-build" -j "$jobs"
cp "$tmp/ld64-build/ld64" "$new/usr/libexec/ld64"

# wrappers and links
wrapper() { cat > "$new/$1"; chmod 755 "$new/$1"; }
for t in cc:gcc c++:g++; do
  wrapper "usr/bin/${t%:*}" <<END
#!/bin/sh
# Apple's ${t#*:} 4.2.1 for PowerPC (src/p6-xnu/tools.sh)
# For 10.5 and later gcc 4.2 guards the stack unless told not to; xnu-1228.15.4, made for gcc 4.0, has no ___stack_chk_fail
# and does not tell it (xnu-1504.15.3 does), so it is told here; a -fstack-protector given still holds
export MACOSX_DEPLOYMENT_TARGET="\${MACOSX_DEPLOYMENT_TARGET:-10.5}"
case " \$* " in *" -arch "*) ;; *) set -- -arch ppc "\$@" ;; esac
exec arch -x86_64 "$dir/usr/bin/${t#*:}-4.2" -fno-stack-protector "\$@"
END
done
wrapper usr/bin/as <<END
#!/bin/sh
# the assembler of the -arch given, ppc or ppc64 (src/p6-xnu/tools.sh)
arch=ppc last=
for a in "\$@"; do [ "\$last" != -arch ] || arch=\$a; last=\$a; done
case " \$* " in *" -arch "*) ;; *) set -- -arch ppc "\$@" ;; esac
exec arch -x86_64 "$dir/usr/libexec/gcc/darwin/\$arch/as" "\$@"
END
wrapper usr/bin/ld <<END
#!/bin/sh
# the project's ld64 (src/p6-xnu/tools.sh); for -static on ppc it would start ld_classic, which has no x86_64 slice, unless told
export LD_NO_CLASSIC_LINKER_STATIC=1
case " \$* " in *" -arch "*) ;; *) set -- -arch ppc "\$@" ;; esac
exec "$dir/usr/libexec/ld64" "\$@"
END
wrapper 1504/usr/bin/xcrun <<END
#!/bin/sh
# what the makefiles of xnu-1504.15.3 ask of xcrun, answered with the tools of src/p6-xnu/tools.sh
find=
while :; do
  case \$1 in
    -sdk) shift 2 ;;
    -find) find=yes; shift ;;
    -verbose|-log) shift ;;
    *) break ;;
  esac
done
tool=\$1
[ -n "\$tool" ] || { echo "usage: xcrun [-verbose] [-log] [-sdk SDK] [-find] TOOL [ARGUMENT ...]" >&2; exit 2; }
shift
# -sdk may follow the tool's name after -find, as mig has it
for d in 1504/usr/bin 1504/usr/local/bin usr/bin usr/local/bin; do
  if [ -x "$dir/\$d/\$tool" ]; then
    if [ -n "\$find" ]; then echo "$dir/\$d/\$tool"; exit 0; fi
    exec "$dir/\$d/\$tool" "\$@"
  fi
done
echo "xcrun: no \$tool in $dir" >&2
exit 1
END
ln -s cc "$new/usr/bin/gcc"
ln -s c++ "$new/usr/bin/g++"
gcc=powerpc-apple-darwin10/4.2.1
mkdir -p "$new/usr/libexec/gcc/$gcc" "$new/usr/lib"
ln -s "$kext/gcc/usr/libexec/gcc/darwin/ppc" "$new/usr/libexec/gcc/darwin/ppc"
for t in cc1 cc1plus collect2; do ln -s "$kext/gcc/usr/libexec/gcc/$gcc/$t" "$new/usr/libexec/gcc/$gcc/$t"; done
ln -s ../../../../bin/as "$new/usr/libexec/gcc/$gcc/as"
ln -s ../../../../bin/ld "$new/usr/libexec/gcc/$gcc/ld"
ln -s "$kext/gcc/usr/lib/gcc" "$new/usr/lib/gcc"

# the variables of each tag's makedefs/MakeInc.cmd that name a tool this Mac lacks or has in another version
cat > "$new/1228.args" <<END
NEXT_ROOT=$dir
CC=$dir/usr/bin/cc
CXX=$dir/usr/bin/c++
MD=$dir/usr/bin/md
TAR=$dir/usr/bin/gnutar
STRIP=$dir/usr/bin/strip
LIPO=$dir/usr/bin/lipo
UNIFDEF=$dir/usr/bin/unifdef
DECOMMENT=$dir/usr/local/bin/decomment
DSYMUTIL=$dir/usr/bin/dsymutil
CTFCONVERT=$dir/usr/local/bin/ctfconvert
CTFMERGE=$dir/usr/local/bin/ctfmerge
CTFSCRUB=$dir/usr/local/bin/ctfdump -r
KEXT_CREATE_SYMBOL_SET=$dir/usr/local/bin/kextsymboltool
LIBKLD_PATH=$dir/usr/local/lib/libkld.a
END
cat > "$new/1504.args" <<END
XCRUN=$dir/1504/usr/bin/xcrun
MD=$dir/usr/bin/md
TAR=$dir/usr/bin/gnutar
DECOMMENT=$dir/usr/local/bin/decomment
END

# From here on the tools are used, which they are in their own place alone; without its stamp the folder is made again.
echo unfinished > "$new/stamp"
rm -rf "${dir:?}"
mv "$new" "$dir"

# libkld.a as Apple's makefiles make it (cctools-667.3, ld/Makefile, target libkld.a, and the static_kld ones of libstuff and
# libmacho). Beside the headers it names there it takes some for i386 from xnu's source: these makefiles install ppc's alone.
export LC_ALL=C             # Apple's sources are not all UTF-8, and this Mac's sed stops at such a byte
args=()
while read -r a; do args+=("$a"); done < "$dir/1228.args"
mkdir "$tmp/obj" "$tmp/sym" "$tmp/dst"
(cd "$tmp/xnu" && PATH=$dir/usr/bin:$PATH SRCROOT=$tmp/xnu OBJROOT=$tmp/obj SYMROOT=$tmp/sym DSTROOT=$tmp/dst \
  quietly /usr/bin/make "${args[@]}" MAKEJOBS="--jobs=$jobs" TARGET_CONFIGS="RELEASE PPC DEFAULT" installhdrs)
h=$tmp/dst/System/Library/Frameworks/Kernel.framework
d=$tmp/kld
mkdir "$tmp/architecture"
cp -R "$kext/sdk/10A190/usr/include/architecture" "$tmp/architecture/"
kern=(-O -g -I"$d/ld" -I"$d/include" -static -DRLD -fno-builtin -finline -fno-keep-inline-functions -fsigned-bitfields
  -force_cpusubtype_ALL -msoft-float -nostdinc -I"$h/PrivateHeaders/libsa" -I"$h/PrivateHeaders" -I"$h/Headers/libsa"
  -I"$h/Headers/bsd" -I"$h/Headers" -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -DLIBSA_PRIVATE -w
  -idirafter "$tmp/architecture" -idirafter "$tmp/xnu/osfmk" -idirafter "$tmp/xnu/bsd")
for part in ld:-DKLD libstuff:-DSA_RLD libmacho:-DSA_RLD; do
  files=()                    # the CFILES of its Makefile
  for f in $(sed -nE '/^CFILES *=/,/[^\\]$/{s/^CFILES *=//;s/\\$//;p;}' "$d/${part%:*}/Makefile"); do files+=("$d/${part%:*}/$f"); done
  objects "$tmp/k-${part%:*}" "$dir/usr/bin/cc" "${kern[@]}" "${part#*:}" -- "${files[@]}"
done
for part in libstuff libmacho; do quietly "$dir/usr/bin/libtool" -static -o "$tmp/$part.a" "$tmp/k-$part"/*.o; done
quietly "$dir/usr/bin/ld" -r -o "$tmp/kld.o" "$tmp"/k-ld/*.o "$tmp/libstuff.a" "$tmp/libmacho.a"
quietly "$packages/usr/bin/nmedit" -p "$tmp/kld.o"
quietly "$dir/usr/local/bin/seg_hack" __KLD "$tmp/kld.o" -o "$tmp/libkld.o"
mkdir "$dir/usr/local/lib"
quietly "$dir/usr/bin/libtool" -static -o "$dir/usr/local/lib/libkld.a" "$tmp/libkld.o"

# all that tools.tsv names is there, and nothing beside it
(cd "$dir" && find . ! -type d ! -path ./stamp | sed 's|^\./||' | sort) > "$tmp/have"
sed 1d "$here/tools.tsv" | cut -f 1 | sort > "$tmp/named"
diff "$tmp/named" "$tmp/have" >&2 || fail "tools.tsv and what was made differ (< named, > made)"
echo "$stamp" > "$dir/stamp"
rm -f "$log"
echo "$dir"
