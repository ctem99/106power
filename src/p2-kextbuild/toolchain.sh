#!/bin/bash
# P2: the tools that build PowerPC kernel extensions on this Mac, put into work/p2-kextbuild/ of the main checkout
# (git-ignored, so a worktree's own ignored files do not take them along). Only what is missing there is made.
#   gcc/           the ppc side of Apple gcc 4.2.1 (gcc4.2.pkg): cc1, cc1plus, libcc_kext.a; and the assemblers for
#                  ppc and ppc64, darwin/ppc/as and darwin/ppc64/as (DeveloperToolsCLI.pkg), all with an x86_64 slice,
#                  which macOS runs through Rosetta
#   sdk/<build>/   MacOSX10.6.sdk of the build's DVD (MacOSX10.6.pkg): the Kernel.framework headers
#   ld64/ld64      ld64-127.2 for x86_64, from the commit below of the ppc linker source and the patches beside this file:
#                  ld64-version-min.patch (a field's name in the headers) and ld64-long-branch.patch: with -r it keeps a long
#                  call as Apple's kexts have it, PPC_RELOC_JBSR on a branch to a stub, where it stopped at an external one
#   kmod/          xnu's start and stop routines of a kext (libkern/kmod, tag below)
#   media/         the four systems as `parts.py unpack` leaves them, for parts.py link
#   versions.txt   what each came from, and what cc1, cc1plus, as and ld64 say their version is
#   versions64.txt the same for the ppc64 assembler; apart, since src/p6-xnu/build.sh builds its 32-bit kernels anew
#                  whenever versions.txt changes
# Packages: gcc4.2.pkg and DeveloperToolsCLI.pkg of the 10A190 DVD, "Optional Installs.localized/Xcode Tools/Packages". The
# DVD's own ld has no x86_64 slice (only i386 and ppc), hence ld64. kmod/ is built like the kext's own files.
# The DVDs are attached read-only, with a shadow file (a second attach is refused without one), in a temp folder.
# Needs: macOS with Rosetta, hdiutil, xar, bsdtar, git, cmake, ninja, clang++, python3; about 2 GB beside the result.
# Usage: src/p2-kextbuild/toolchain.sh [BUILD ...]   BUILD: 10A96, 10A190, whose SDKs are wanted (default: both)
#   KEXTBUILD_DIR=<folder> makes them there instead. Prints the folder; exits 0 when all is there, 1 on a failure, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
R=/Volumes/osport/resources
packages="Optional Installs.localized/Xcode Tools/Packages"
fork=$R/sdk/macosx/llvm-powerpc-apple-darwin/extern
ld64_commit=8875eb2d150ae0074c2d1a852da7500aec23eff5
xnu_tag=xnu-1228.15.4
jobs=4

fail() { echo "toolchain: $*" >&2; exit 1; }
image() {
  case $1 in
    10A96)  echo "$R/os/install/macosx/MacOSX-10.6-10A96/10.6_snowleopard_DP_10A96_clientdvd.iso" ;;
    10A190) echo "$R/os/install/macosx/MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso" ;;
    *) return 1 ;;
  esac
}
# sha256 of the packages, read from the DVDs whose images have the sha256 of their _SOURCE.md (2026-12-21)
package_sum() {
  case $1 in
    10A190/gcc4.2)            echo 82c037af3f747408ed1ba30a726cbe95e3a654ab970bff4b644730193bec4d9b ;;
    10A190/DeveloperToolsCLI) echo 16d67d2e471c524d3f653f9d537123cd9419897a645f157df1d351d70148f4c9 ;;
    10A190/MacOSX10.6)        echo 8102915750b0da8e2cfc42a2af9f8f12a54dd76b9d5fc48044e07e23e5584d7c ;;
    10A96/MacOSX10.6)         echo 21c35b1d295b5a6d9da51f861acaa3aceee86235fa9a7ac7d3b3fd2f8c47f7fc ;;
  esac
}

[ $# -gt 0 ] || set -- 10A96 10A190
for b in "$@"; do image "$b" > /dev/null || { echo "usage: $0 [10A96] [10A190]" >&2; exit 2; }; done
for t in hdiutil xar bsdtar git cmake ninja python3 shasum arch patch; do
  command -v "$t" > /dev/null || fail "no $t"
done
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
dir=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
mkdir -p "$dir"
dir=$(cd "$dir" && pwd)

# One run at a time makes them; another waits. A lock whose process is gone is taken over.
lock=$dir/.lock
until mkdir "$lock" 2> /dev/null; do
  holder=$(cat "$lock/pid" 2> /dev/null || true)
  if [ -n "$holder" ] && ! kill -0 "$holder" 2> /dev/null; then rm -rf "${lock:?}"; continue; fi
  sleep 2
done
echo $$ > "$lock/pid"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-kextbuild.XXXXXX")
new=$dir/.new.$$              # on the target's volume, so that a finished piece is moved into place whole
mounts=()
finish() {
  for m in ${mounts[@]+"${mounts[@]}"}; do hdiutil detach "$m" > /dev/null 2>&1 || echo "toolchain: $m is still attached" >&2; done
  rm -rf "${tmp:?}" "${new:?}" "${lock:?}"
}
trap finish EXIT
trap 'exit 1' INT TERM
mkdir "$new"

# package BUILD NAME DEST PATTERN...: the package's files that match, into DEST
package() {
  local build=$1 name=$2 dest=$3 mnt=$tmp/mnt-$1 sum pkg
  shift 3
  if [ ! -d "$mnt" ]; then
    mkdir "$mnt"
    hdiutil attach -readonly -nobrowse -noverify -noautofsck -shadow "$tmp/shadow-$build" -mountpoint "$mnt" \
      "$(image "$build")" > "$tmp/attach-$build.txt" 2>&1 || fail "attach $build: $(tail -1 "$tmp/attach-$build.txt")"
    mounts+=("$mnt")
  fi
  pkg=$mnt/$packages/$name.pkg
  sum=$(shasum -a 256 "$pkg" | cut -d' ' -f1)
  [ "$sum" = "$(package_sum "$build/$name")" ] || fail "$name.pkg of $build has sha256 $sum"
  mkdir -p "$tmp/$build-$name" "$dest"
  xar -xf "$pkg" -C "$tmp/$build-$name" Payload
  bsdtar -xf "$tmp/$build-$name/Payload" -C "$dest" "$@"
  chmod -R u+rwX "$dest"      # some folders are read-only in the package; left so, they could not be removed
  rm "$tmp/$build-$name/Payload"
}

if [ ! -d "$dir/gcc" ]; then
  package 10A190 gcc4.2 "$new/gcc" --include './usr/libexec/gcc/powerpc-apple-darwin10/*' \
    --include './usr/lib/gcc/powerpc-apple-darwin10/*' --include './usr/include/gcc/*'
  package 10A190 DeveloperToolsCLI "$new/gcc" --include './usr/libexec/gcc/darwin/ppc/*' --include './usr/libexec/gcc/darwin/ppc64/*'
  mv "$new/gcc" "$dir/gcc"
fi
if [ ! -d "$dir/gcc/usr/libexec/gcc/darwin/ppc64" ]; then       # a folder made before the ppc64 assembler was taken
  package 10A190 DeveloperToolsCLI "$new/as64" --include './usr/libexec/gcc/darwin/ppc64/*'
  mv "$new/as64/usr/libexec/gcc/darwin/ppc64" "$dir/gcc/usr/libexec/gcc/darwin/ppc64"
fi
for b in "$@"; do
  if [ ! -d "$dir/sdk/$b" ]; then
    package "$b" MacOSX10.6 "$new/sdk-$b"
    mkdir -p "$dir/sdk"
    mv "$new/sdk-$b/SDKs/MacOSX10.6.sdk" "$dir/sdk/$b"
  fi
done
if [ ! -d "$dir/kmod" ]; then
  mkdir "$new/kmod"
  git -C "$R/os/src/macosx/xnu" archive "$xnu_tag" libkern/kmod | bsdtar -xf - -C "$new/kmod" --strip-components 2
  mv "$new/kmod" "$dir/kmod"
fi
patches=("$here/ld64-version-min.patch" "$here/ld64-long-branch.patch")
stamp=$(echo "$ld64_commit"; for p in "${patches[@]}"; do shasum -a 256 < "$p" | cut -d' ' -f1; done)
if [ "$(cat "$dir/ld64/source.txt" 2> /dev/null)" != "$stamp" ]; then
  mkdir "$new/ld64" "$tmp/ld64"
  git -C "$fork/ld64" archive "$ld64_commit" | bsdtar -xf - -C "$tmp/ld64"
  for p in "${patches[@]}"; do patch -s -d "$tmp/ld64" -p1 < "$p"; done
  { cmake -S "$tmp/ld64" -B "$tmp/ld64-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=x86_64 \
      -DCCTOOLS_INCLUDE="$fork/cctools/include" -DLLVM_SOURCE_INCLUDE="$fork/llvm-project/llvm/include" \
      && ninja -C "$tmp/ld64-build" -j "$jobs"; } > "$new/ld64/build.txt" 2>&1 \
    || { cp "$new/ld64/build.txt" "$dir/ld64-failed.txt"; fail "ld64: $dir/ld64-failed.txt"; }
  cp "$tmp/ld64-build/ld64" "$new/ld64/ld64"
  echo "$stamp" > "$new/ld64/source.txt"
  rm -rf "${dir:?}/ld64"
  mv "$new/ld64" "$dir/ld64"
fi
if [ ! -f "$dir/media/unpacked" ]; then
  python3 -B "$root/src/p2-snowleopard/parts.py" unpack "$new/media"
  rm -rf "${dir:?}/media"
  mv "$new/media" "$dir/media"
fi

libexec=$dir/gcc/usr/libexec/gcc
{
  echo "cc1      $(arch -x86_64 "$libexec/powerpc-apple-darwin10/4.2.1/cc1" --version < /dev/null 2>&1 | sed -n 1p)"
  echo "cc1plus  $(arch -x86_64 "$libexec/powerpc-apple-darwin10/4.2.1/cc1plus" --version < /dev/null 2>&1 | sed -n 1p)"
  echo "as       $(cd "$tmp" && arch -x86_64 "$libexec/darwin/ppc/as" -arch ppc -v < /dev/null 2>&1 | sed -n 1p)"
  echo "ld64     $(arch -x86_64 "$dir/ld64/ld64" -v 2>&1 | sed -n 1p)"
  echo "ld64 is commit $ld64_commit of $fork/ld64 with src/p2-kextbuild/ld64-version-min.patch and ld64-long-branch.patch"
  echo "kmod is libkern/kmod of tag $xnu_tag of $R/os/src/macosx/xnu"
  for p in 10A190/gcc4.2 10A190/DeveloperToolsCLI 10A190/MacOSX10.6 10A96/MacOSX10.6; do
    if [ "${p#*/}" != MacOSX10.6 ] || [ -d "$dir/sdk/${p%/*}" ]; then echo "$(package_sum "$p")  $p.pkg"; fi
  done
  (cd "$dir" && shasum -a 256 gcc/usr/libexec/gcc/powerpc-apple-darwin10/4.2.1/cc1{,plus} gcc/usr/libexec/gcc/darwin/ppc/as ld64/ld64)
} > "$new/versions.txt"
[ "$(grep -c -E '^(cc1|cc1plus|as|ld64)  +.*[0-9]\.[0-9]' "$new/versions.txt")" = 4 ] \
  || fail "a tool does not name its version: $(sed -n 1,4p "$new/versions.txt")"
{
  echo "as64     $(cd "$tmp" && arch -x86_64 "$libexec/darwin/ppc64/as" -arch ppc64 -v < /dev/null 2>&1 | sed -n 1p)"
  echo "$(package_sum 10A190/DeveloperToolsCLI)  10A190/DeveloperToolsCLI.pkg"
  (cd "$dir" && shasum -a 256 gcc/usr/libexec/gcc/darwin/ppc64/as)
} > "$new/versions64.txt"
grep -q -E '^as64  +.*[0-9]\.[0-9]' "$new/versions64.txt" || fail "a tool does not name its version: $(sed -n 1p "$new/versions64.txt")"
mv "$new/versions.txt" "$new/versions64.txt" "$dir/"
echo "$dir"
