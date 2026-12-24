#!/bin/bash
# P36: builds tests/p36/DrawSpeed/DrawSpeed.m for Mac OS X 10.5 on PowerPC, on this Mac: Apple's gcc 4.2.1 and assembler and the
# ld64 of src/p2-kextbuild/toolchain.sh, with the MacOSX10.5.sdk of Xcode 3.1.4 (Packages/MacOSX10.5.pkg of its disk image, which
# is only read). The SDK is kept in work/p36/MacOSX10.5.sdk of the main checkout, the program is made anew each time.
# Usage: tests/p36/DrawSpeed/build.sh <out> [<program.m>]     another program than DrawSpeed.m, e.g. ReadBack/ReadBack.m
# Exits 0 when <out> is written; 1 when a step fails; 2 on a usage error.
set -euo pipefail

[ $# -eq 1 ] || [ $# -eq 2 ] || { echo "usage: $0 <out> [<program.m>]" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
program=${2:-$here/DrawSpeed.m}
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
tools=$main/work/p2-kextbuild
sdk=$main/work/p36/MacOSX10.5.sdk
xcode=/Volumes/osport/resources/sdk/macosx/Xcode-3.1.4/xcode314_2809_developerdvd.dmg
fail() { echo "DrawSpeed: $*" >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36ds.XXXXXX")
cleanup() {
  ! grep -q "$tmp/mnt " <<< "$(mount)" || hdiutil detach -quiet "$tmp/mnt" || true
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

[ -s "$tools/versions.txt" ] || fail "no tools in $tools: src/p2-kextbuild/toolchain.sh makes them"
if [ ! -d "$sdk" ]; then
  echo "DrawSpeed: unpacking the 10.5 SDK" >&2
  mkdir -p "$tmp/mnt" "$tmp/pkg" "$tmp/files" "$main/work/p36"
  hdiutil attach -quiet -readonly -nobrowse -noverify -mountpoint "$tmp/mnt" "$xcode"
  (cd "$tmp/pkg" && xar -xf "$tmp/mnt/Packages/MacOSX10.5.pkg" Payload)
  bsdtar -xf "$tmp/pkg/Payload" -C "$tmp/files"
  hdiutil detach -quiet "$tmp/mnt"
  mv "$tmp/files/SDKs/MacOSX10.5.sdk" "$sdk" 2> /dev/null || [ -d "$sdk" ] || fail "cannot keep $sdk"
fi

gcc=$tools/gcc/usr/libexec/gcc
lib=usr/lib/gcc/powerpc-apple-darwin9/4.0.1
arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/cc1obj" -quiet -nostdinc -isystem "$sdk/$lib/include" -isystem "$sdk/usr/include" \
  -iframework "$sdk/System/Library/Frameworks" -D__APPLE__ -D__MACH__ -O2 -Wall -mmacosx-version-min=10.5 -mdynamic-no-pic \
  "$program" -o "$tmp/DrawSpeed.s" || fail "it does not compile"
arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -force_cpusubtype_ALL -o "$tmp/DrawSpeed.o" "$tmp/DrawSpeed.s"
arch -x86_64 "$tools/ld64/ld64" -arch ppc -dynamic -macosx_version_min 10.5 -syslibroot "$sdk" -o "$tmp/DrawSpeed" \
  "$sdk/usr/lib/crt1.10.5.o" "$tmp/DrawSpeed.o" -framework Cocoa -framework QuartzCore -framework OpenGL -lobjc \
  -L"$sdk/$lib" -lgcc_s.10.5 -lgcc -lSystem || fail "it does not link"
mv "$tmp/DrawSpeed" "$1"
