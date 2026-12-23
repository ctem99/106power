#!/bin/bash
# P6: builds two of QEMU's own TCG plugins for traces of a kernel (src/p6-gdb/trace.sh): execlog and drcov, taken from
# contrib/plugins of the release tarball the fork is built from, each with its patch in src/p16-qemu/plugins/, which lets it
# keep the last instructions alone and only those of the kernel (the patches' heads). A plugin is loaded into the QEMU that is
# there: the fork is not built again, the plugins have only to be made for the plugin interface of its qemu-plugin.h.
#
#   plugins.sh [<install folder of a QEMU>]        default: work/p16-qemu/$(uname -m)/install of the main checkout
#
# Prints the folder with execlog.so and drcov.so and nothing else on stdout: work/p16-qemu/plugins/<architecture>-<sum>/ of the
# main checkout, named by the sum of the tarball's sha256, the patches, that header and this script, so it is built once (seconds).
# P16_TARBALL names another copy of the tarball, still checked against its sha256.
# Needs clang, and glib and pkgconf from Homebrew. Exits 0 when the folder is whole, 1 when a step fails, 2 on a usage error.
set -euo pipefail

version=11.1.4
tarball_sha256=2ec793f6eb71425797906837e05f7539df2ba580810d5bcfcbb06f2dc9b07458        # as build.sh has it
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
[ $# -le 1 ] || { echo "usage: plugins.sh [<install folder of a QEMU>]" >&2; exit 2; }
header=${1:-$main/work/p16-qemu/$(uname -m)/install}/include/qemu-plugin.h
tarball=${P16_TARBALL:-/Volumes/osport/resources/tools/qemu/qemu-$version/qemu-$version.tar.xz}
[ -s "$header" ] || { echo "plugins.sh: cannot read $header" >&2; exit 2; }

sum=$( (echo "$tarball_sha256"; cat "$here"/plugins/*.patch "$header" "$here/plugins.sh") | shasum -a 256 | cut -c1-16)
built=$main/work/p16-qemu/plugins/$(uname -m)-$sum
if [ ! -d "$built" ]; then
  [ -r "$tarball" ] || { echo "plugins.sh: cannot read $tarball" >&2; exit 2; }
  [ "$(shasum -a 256 "$tarball" | cut -d' ' -f1)" = "$tarball_sha256" ] \
    || { echo "plugins.sh: $tarball has not the sha256 $tarball_sha256" >&2; exit 1; }
  mkdir -p "$(dirname "$built")"
  part=$(mktemp -d "$built.XXXXXX")
  trap 'rm -rf "$part"' EXIT
  mkdir "$part/src" "$part/out"
  tar -xJf "$tarball" -C "$part/src" --strip-components=1 "qemu-$version/contrib/plugins/execlog.c" "qemu-$version/contrib/plugins/drcov.c"
  read -ra flags <<< "$(pkg-config --cflags glib-2.0)"
  for name in execlog drcov; do
    (cd "$part/src" && patch -p1 -F0 --batch --silent < "$here/plugins/$name.patch") >&2
    clang -O2 -Wall -Werror -bundle -undefined dynamic_lookup "${flags[@]}" -I"$(dirname "$header")" \
      -o "$part/out/$name.so" "$part/src/contrib/plugins/$name.c" >&2
  done
  mv "$part/out" "$built" 2> /dev/null || [ -d "$built" ]        # another run may have been first
fi
echo "$built"
