#!/bin/bash
# The firmware folder for a Leopard guest on the G5 machine whose only card is ati-radeon-9700: openbios-ppc-g5, the G5's OpenBIOS as
# src/p16-qemu/build.sh takes and builds it, with openbios-g5/*.patch, and qemu_vga.ndrv, ppc-osx-vgpu's driver file with the card's
# cursor, which that firmware reads from QEMU. It is made in the main checkout's work/p36-gl64/ and again when a patch, the commit or this
# script changes.
# Usage: src/p36-gl/g5-firmware.sh
# Needs docker with the image that src/p16-qemu/build.sh names. Prints the folder. Exits 0 when it is there, 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -eq 0 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
work=$main/work/p36-gl64
fork=$here/../p16-qemu/build.sh
value() { sed -n "s/^$1=//p" "$fork"; }
tree=$(value G5_OPENBIOS_TREE) commit=$(value G5_OPENBIOS_COMMIT) image=$(value OPENBIOS_IMAGE)
ndrv=/Volumes/osport/resources/tools/qemu/ppc-osx-vgpu/firmware/radeon/qemu_vga_hwc.ndrv
[ -n "$tree" ] && [ -n "$commit" ] && [ -n "$image" ] || { echo "g5-firmware: $fork does not name the G5's OpenBIOS" >&2; exit 1; }
key=$({ echo "$commit $image"; cat "$0" "$here"/openbios-g5/*.patch "$ndrv"; } | shasum -a 256 | cut -c1-16)
out=$work/firmware-$key
if [ ! -d "$out" ]; then
  mkdir -p "$work"
  tmp=$(mktemp -d "$work/openbios.XXXXXX")
  trap 'rm -rf "$tmp"' EXIT
  mkdir "$tmp/src" "$tmp/out"
  git -C "$tree" archive "$commit" | tar -x -C "$tmp/src"
  for p in "$here"/openbios-g5/*.patch; do patch -s -d "$tmp/src" -p1 --forward --batch -i "$p" >&2; done
  docker run --rm --platform linux/amd64 -v "$tmp/src:/src" -w /src "$image" \
    sh -c 'config/scripts/switch-arch qemu-ppc && make build-verbose' > "$work/openbios.log" 2>&1 ||
    { echo "g5-firmware: OpenBIOS does not build, see $work/openbios.log" >&2; exit 1; }
  cp "$tmp/src/obj-ppc/openbios-qemu.elf" "$tmp/out/openbios-ppc-g5"
  cp "$ndrv" "$tmp/out/qemu_vga.ndrv"
  mv "$tmp/out" "$out"
fi
echo "$out"
