#!/bin/bash
# Builds a program or a bundle for Mac OS X 10.5 on PowerPC on this Mac, with the tools of src/p2-kextbuild/toolchain.sh and the
# MacOSX10.5.sdk of Xcode 3.1.4 (tests/p36/DrawSpeed/build.sh unpacks it into work/p36/MacOSX10.5.sdk).
# Usage: src/p36-accel/user.sh <out> program|bundle <source.c> [<framework>...]     AccelUser.h is found
# KEXTBUILD_DIR names another copy of the tools. Exits 0 when <out> is written, 1 when a step fails, 2 on a usage error.
set -euo pipefail

[ $# -ge 3 ] && { [ "$2" = program ] || [ "$2" = bundle ]; } || { echo "usage: $0 <out> program|bundle <source.c> [<framework>...]" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
sdk=$main/work/p36/MacOSX10.5.sdk
out=$1 kind=$2 source=$3
shift 3
fail() { echo "user.sh: $*" >&2; exit 1; }
[ -d "$sdk" ] || fail "no $sdk"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36user.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

gcc=$tools/gcc/usr/libexec/gcc
lib=usr/lib/gcc/powerpc-apple-darwin9/4.0.1
frameworks=(-framework IOKit -framework CoreFoundation)
for name; do frameworks+=(-framework "$name"); done
code=-mdynamic-no-pic start=("$sdk/usr/lib/crt1.10.5.o") link=()
[ "$kind" = program ] || { code=-fPIC start=("$sdk/usr/lib/bundle1.o") link=(-bundle); }
arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/cc1obj" -quiet -nostdinc -isystem "$sdk/$lib/include" -isystem "$sdk/usr/include" \
  -iframework "$sdk/System/Library/Frameworks" -I"$here" -D__APPLE__ -D__MACH__ -O2 -Wall -mmacosx-version-min=10.5 "$code" \
  -std=gnu99 "$source" -o "$tmp/user.s" || fail "it does not compile"
arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -force_cpusubtype_ALL -o "$tmp/user.o" "$tmp/user.s"
arch -x86_64 "$tools/ld64/ld64" -arch ppc -dynamic ${link[@]+"${link[@]}"} -macosx_version_min 10.5 -syslibroot "$sdk" -o "$tmp/user" \
  "${start[@]}" "$tmp/user.o" "${frameworks[@]}" -L"$sdk/$lib" -lgcc_s.10.5 -lgcc -lSystem || fail "it does not link"
mv "$tmp/user" "$out"
