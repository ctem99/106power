#!/bin/bash
# Builds the libraries by which 10A190's serve programs of Mac OS X 10.5.8: for each line of libraries.tsv one, 32-bit PowerPC, with the
# install name and version of the library of 10A190 it stands for. It holds the names that went after 10.5 and hands on, by
# LC_REEXPORT_DYLIB, everything of the original, which put.sh moves to the version folder 6 of its framework, Versions/6 beside Versions/A.
# A program finds both under the old name.
#
# Usage: src/p38-snowleopard/forms/build.sh <root of 10A190> <folder>
#   <root of 10A190>: its disk, mounted, or a copy of its /System/Library; only the versions of the libraries are read
#   The libraries are in <folder> under their paths. put.sh installs them.
# Exits 0 when all are there, 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -eq 2 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
kit=$main/work/p2-kextbuild
sdk=$kit/sdk/10A190 gcc=$kit/gcc/usr/libexec/gcc
apple=$1
fail() { echo "forms: $*" >&2; exit 1; }
for d in "$sdk" "$gcc" "$kit/ld64/ld64" "$apple/System/Library"; do [ -e "$d" ] || fail "$d is not there"; done
mkdir -p "$2"; out=$(cd "$2" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/forms.XXXXXX"); trap 'rm -rf "$tmp"' EXIT

version() { # version <library>: current and compatible version, from its LC_ID_DYLIB
  python3 -I - "$1" <<'P'
import struct, sys
d = open(sys.argv[1], 'rb').read()
if d[:4] == b'\xca\xfe\xba\xbe':
    d = next(d[o:o + n] for c, s, o, n, a in struct.iter_unpack('>5I', d[8:8 + 20 * struct.unpack('>I', d[4:8])[0]]) if c == 18)
o = 28
for _ in range(struct.unpack('>I', d[16:20])[0]):
    c, s = struct.unpack('>II', d[o:o + 8])
    if c == 0xd:
        print(*('%d.%d.%d' % (v >> 16, v >> 8 & 255, v & 255) for v in struct.unpack('>II', d[o + 16:o + 24])))
    o += s
P
}
link() { # link <library> <install name> <version> <compatible version> <object or option> ...
  local l=$1 name=$2 now=$3 with=$4; shift 4
  arch -x86_64 "$kit/ld64/ld64" -dylib -arch ppc -macosx_version_min 10.5 -syslibroot "$sdk" -install_name "$name" -current_version "$now" \
    -compatibility_version "$with" -o "$l" "$sdk/usr/lib/dylib1.10.5.o" "$@" -lSystem > "$tmp/link.txt" 2>&1 || { head -20 "$tmp/link.txt" >&2; fail "$name is not linked"; }
}
compile() { # compile <source> <object>
  local cc1=cc1; [ "${1%.m}" = "$1" ] || cc1=cc1obj
  arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/$cc1" -quiet -nostdinc -isystem "$kit/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/include" \
    -isystem "$sdk/usr/include" "-F$sdk/System/Library/Frameworks" -D__APPLE__ -D__MACH__ -mmacosx-version-min=10.5 -m32 -fPIC -Os -std=gnu99 -Wall \
    "$1" -o "$2.s" 2> "$2.txt" || { grep -m12 error "$2.txt" >&2; fail "$1 is not compiled"; }
  arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -o "$2" "$2.s"
}
echo > "$tmp/empty.c"; compile "$tmp/empty.c" "$tmp/empty.o"
while IFS=$'\t' read -r library source on with; do
  case $library in '#'* | '') continue ;; esac
  # a library of the same path is moved to Versions/6 by put.sh
  if [ "$on" = - ]; then on=$library name=/${library/\/Versions\/A\///Versions/6/}; else name=/$on; fi
  [ -r "$apple/$on" ] || fail "$apple/$on is not there"
  read -r now compatible <<< "$(version "$apple/$on")"
  # an empty library that is called as the original is: the linker takes the name to hand on from it
  link "$tmp/original" "$name" "$now" "$compatible" "$tmp/empty.o"
  compile "$here/$source" "$tmp/${source%.*}.o"
  mkdir -p "$out/$(dirname "$library")"
  # shellcheck disable=SC2086
  link "$out/$library" "/$library" "$now" "$compatible" "$tmp/${source%.*}.o" -reexport_library "$tmp/original" ${with//SDK\//$sdk/}
done < "$here/libraries.tsv"
