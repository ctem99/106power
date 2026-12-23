#!/bin/bash
# P36: the compiler Mesa of today is built with for Mac OS X 10.5 on PowerPC: GCC 15.3.0 (C, C++, Objective-C; ppc and ppc64)
# with cctools 877.8 and ld64 253.9 for powerpc-apple-darwin9, as Firebrand's radeonni/build-gl.sh asks for it. The recipe and
# its patches are FrostByte's (toolchain/darwin-cross/build-toolchain.sh, --mode=cross); this script gives them the archives of
# the resources folder instead of downloads, an automake (macOS and Homebrew have none here) and GNU sed.
#   from      R/soft/macosx/ppc/frostbyte, R/sdk/macosx/gcc-15.3.0-darwin9 (R: /Volumes/osport/resources; _SOURCE.md beside them)
#   SDK       a copy of Apple's MacOSX10.5.sdk (tests/p36/DrawSpeed/build.sh unpacks it from Xcode 3.1.4) as <prefix>/sdk
#   prefix    /Volumes/osport/common/gcc-darwin9-$(uname -m), with BUILD.txt
# Needs: Xcode's command line tools; from Homebrew autoconf, libtool, gnu-sed.
# Usage: src/p36-gl/toolchain.sh WORK      (WORK: a folder for the build, some 6 GB; P36_JOBS: compile jobs at once, 6 if not set)
# Prints the prefix. Exits 0 when the compiler is there (built now or before); 1 when a step fails; 2 on a usage or read error.
set -euo pipefail

[ $# -eq 1 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
resources=/Volumes/osport/resources
frostbyte=$resources/soft/macosx/ppc/frostbyte
archives=$resources/sdk/macosx/gcc-15.3.0-darwin9
sdk=$main/work/p36/MacOSX10.5.sdk
prefix=/Volumes/osport/common/gcc-darwin9-$(uname -m)
if [ -f "$prefix/BUILD.txt" ]; then echo "$prefix"; exit 0; fi
for f in "$frostbyte/toolchain/darwin-cross/build-toolchain.sh" "$archives/gcc-15.3.0.tar.xz" "$sdk/SDKSettings.plist"; do
  [ -r "$f" ] || { echo "toolchain: cannot read $f" >&2; exit 2; }
done
mkdir -p "$1/dl/toolchain" "$prefix"
work=$(cd "$1" && pwd)
log=$work/toolchain.log
ln -sf "$archives"/* "$work/dl/toolchain/"

if [ ! -x "$work/automake/bin/automake" ]; then
  mkdir -p "$work/automake-src"
  tar -xf "$archives/automake-1.18.1.tar.xz" -C "$work/automake-src" --strip-components=1
  (cd "$work/automake-src" && ./configure --prefix="$work/automake" && make && make install) > "$work/automake.log" 2>&1 ||
    { echo "toolchain: automake failed (see $work/automake.log)" >&2; exit 1; }
fi
[ -d "$prefix/sdk.apple" ] || /bin/cp -Rpc "$sdk" "$prefix/sdk.apple"

brew=$(brew --prefix)
export PATH=$work/automake/bin:$brew/opt/gnu-sed/libexec/gnubin:$brew/opt/libtool/libexec/gnubin:/usr/bin:/bin:/usr/sbin:/sbin:$brew/bin
export ACLOCAL_PATH=$brew/share/aclocal FROSTBYTE_CACHE=$work LEOPARD_BUILD=$work/build LEOPARD_DL=$work/dl
# GCC's own copy of zlib does not compile with the headers of a current macOS SDK; macOS has the library
rm -rf "$work/recipe"
mkdir "$work/recipe"
git -C "$frostbyte" archive HEAD | tar -C "$work/recipe" -xf -
recipe=$work/recipe/toolchain/darwin-cross/build-toolchain.sh
sed -i 's/ --disable-nls --enable-multilib/ --with-system-zlib&/' "$recipe"
grep -q -- '--with-system-zlib' "$recipe" || { echo "toolchain: the recipe has changed" >&2; exit 1; }
# the recipe was made on a host with 4 KB pages; it takes every patch whose number is 0010
cp "$here/toolchain/0010-hosts-with-16k-pages.patch" "$work/recipe/toolchain/darwin-cross/patches/cctools/"
"$recipe" --mode=cross --prefix="$prefix" --sdk="$prefix/sdk.apple" \
  --work="$work/work" --jobs="${P36_JOBS:-6}" > "$log" 2>&1 || { echo "toolchain: failed (see $log)" >&2; tail -5 "$log" >&2; exit 1; }
{
  echo "GCC 15.3.0, cctools 877.8 and ld64 253.9 for powerpc-apple-darwin9 (ppc and ppc64), $(uname -m) macOS host"
  echo "Built by src/p36-gl/toolchain.sh of the 106power project on $(date -u +%Y-%m-%d), macOS $(sw_vers -productVersion)"
  echo "Recipe:  FrostByte toolchain/darwin-cross/build-toolchain.sh, commit $(git -C "$frostbyte" rev-parse HEAD)"
  echo "Sources: $archives; SDK: Apple's MacOSX10.5.sdk of Xcode 3.1.4 (sdk.apple, sdk is a link to it)"
  "$prefix/bin/powerpc-apple-darwin9-gcc" --version | head -1
  cat "$prefix/FROSTBYTE-TOOLCHAIN"
} > "$prefix/BUILD.txt"
echo "$prefix"
