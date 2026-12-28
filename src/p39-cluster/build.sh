#!/bin/bash
# Builds the service powerclusterd and the command powercluster for Mac OS X 10.5.8, 32-bit PowerPC, with the compiler and the libraries
# src/p20-kextd/build.sh takes.
# Usage: src/p39-cluster/build.sh <folder>
#   The programs are in <folder>/bin. A folder made from the same sources is left as it is.
# Exits 0 when both are there, 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -eq 1 ] && [ -n "$1" ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
kit=$main/work/p2-kextbuild
sdk=$kit/sdk/10A190 libs=$main/work/p36/MacOSX10.5.sdk gcc=$kit/gcc/usr/libexec/gcc
fail() { echo "p39-cluster: $*" >&2; exit 1; }

sum=$(cat "$here/build.sh" "$here"/*.[chm] | shasum -a 256 | cut -c1-64)
mkdir -p "$1"; out=$(cd "$1" && pwd)
[ "$(cat "$out/stamp" 2>/dev/null)" != "$sum" ] || exit 0
for d in "$sdk" "$libs" "$gcc" "$kit/ld64/ld64"; do [ -e "$d" ] || fail "$d is not there"; done
rm -rf "${out:?}/made" "${out:?}/bin" "${out:?}/stamp"
mkdir -p "$out/made" "$out/bin"

cd "$out/made"
for f in plist.c proof.c node.c bonjour.c ports.m powerclusterd.m powercluster.m; do
  cc1=cc1; [ "${f%.m}" = "$f" ] || cc1="cc1obj -fobjc-exceptions"
  arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/"$cc1 -quiet -nostdinc -isystem "$kit/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/include" \
    -isystem "$sdk/usr/include" "-F$sdk/System/Library/Frameworks" -D__APPLE__ -D__MACH__ -mmacosx-version-min=10.5 -m32 -fPIC -Os -std=gnu99 \
    -Wall "$here/$f" -o "$f.s" 2> "$f.txt" || { grep -m12 error "$f.txt" >&2; fail "$f is not compiled"; }
  ! grep -q warning "$f.txt" || { grep warning "$f.txt" >&2; fail "$f has warnings"; }
  arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -o "${f%.*}.o" "$f.s"
done
for p in "powerclusterd plist.o proof.o node.o bonjour.o" powercluster; do
  objects=${p#powercluster}; objects=${objects#d}; p=${p%% *}
  arch -x86_64 "$kit/ld64/ld64" -arch ppc -macosx_version_min 10.5 -dead_strip -syslibroot "$libs" -o "$out/bin/$p" "$libs/usr/lib/crt1.10.5.o" $p.o ports.o $objects \
    -framework Foundation -framework IOKit -framework SystemConfiguration -lobjc -lSystem "$kit/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/libgcc.a" 2> "$p.txt" ||
    { head -40 "$p.txt" >&2; fail "$p is not linked"; }
done
echo "$sum" > "$out/stamp"
