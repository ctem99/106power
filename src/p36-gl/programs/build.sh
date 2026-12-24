#!/bin/bash
# Builds a program of this folder for Mac OS X 10.5 on PowerPC, on this Mac: Apple's gcc 4.2.1 and assembler and the ld64 of
# src/p2-kextbuild/toolchain.sh, with the MacOSX10.5.sdk of src/p2-kextbuild/sdk.sh. It is made anew each time.
# Usage: src/p36-gl/programs/build.sh <out> <program.m>
# Exits 0 when <out> is written; 1 when a step fails; 2 on a usage error.
set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $0 <out> <program.m>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
program=$2
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
tools=$main/work/p2-kextbuild
fail() { echo "build: $*" >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36ds.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

[ -s "$tools/versions.txt" ] || fail "no tools in $tools: src/p2-kextbuild/toolchain.sh makes them"
sdk=$("$here/../../p2-kextbuild/sdk.sh") || fail "no SDK"

gcc=$tools/gcc/usr/libexec/gcc
lib=usr/lib/gcc/powerpc-apple-darwin9/4.0.1
arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/cc1obj" -quiet -nostdinc -isystem "$sdk/$lib/include" -isystem "$sdk/usr/include" \
  -iframework "$sdk/System/Library/Frameworks" -D__APPLE__ -D__MACH__ -O2 -Wall -mmacosx-version-min=10.5 -mdynamic-no-pic \
  "$program" -o "$tmp/program.s" || fail "it does not compile"
arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -force_cpusubtype_ALL -o "$tmp/program.o" "$tmp/program.s"
arch -x86_64 "$tools/ld64/ld64" -arch ppc -dynamic -macosx_version_min 10.5 -syslibroot "$sdk" -o "$tmp/program" \
  "$sdk/usr/lib/crt1.10.5.o" "$tmp/program.o" -framework Cocoa -framework QuartzCore -framework OpenGL -lobjc \
  -L"$sdk/$lib" -lgcc_s.10.5 -lgcc -lSystem || fail "it does not link"
mv "$tmp/program" "$1"
