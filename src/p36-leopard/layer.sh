#!/bin/bash
# The firmware layer for qemu powernv8, built from src/p6-firmware and build/openbios-mini as they are now and kept in the main
# checkout's work/fast/layer-<sum of those files>/ for as long as they do not change.
# Usage: src/p36-leopard/layer.sh <file for the build's output>
# Prints the path of payload64.elf and nothing else on stdout. The file is written only when something is built.
# Exits 0 when the layer is there; 1 when it does not build; 2 on a usage error.
set -euo pipefail

[ $# -eq 1 ] || { echo "usage: $0 <file for the build's output>" >&2; exit 2; }
log=$1
root=$(cd "$(dirname "$0")/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
firmware=$root/src/p6-firmware
bench=$root/build/openbios-mini
fail() { echo "layer: $*" >&2; exit 1; }

# Host builds by architecture (/Volumes/osport/common/docs/Notes.md "Host")
case $(uname -m) in
  arm64)  cross=/Volumes/osport/common/gcc-ppc64-arm64/bin/powerpc64-linux-gnu- binutils=/Volumes/osport/common/binutils-ppc64-arm64 ;;
  x86_64) cross=/Volumes/osport/common/gcc-ppc64/bin/powerpc64-linux-gnu-       binutils=/Volumes/osport/common/binutils-ppc64 ;;
  *) fail "no host build for $(uname -m)" ;;
esac

key=$(cd "$root" && git ls-files -z -co --exclude-standard -- src/p6-firmware build/openbios-mini | sort -z | xargs -0 shasum -a 256 \
  | shasum -a 256 | cut -c1-16)
layer=$main/work/fast/layer-$key
[ ! -s "$layer/payload64.elf" ] || { echo "$layer/payload64.elf"; exit 0; }

# boots started at the same time build in one folder: the first builds, the others wait for it (the lock ends with this shell)
mkdir -p "$bench/work" "$main/work/fast"
exec 9> "$bench/work/boot.lock"
/usr/bin/lockf -s 9 || fail "no lock on $bench/work/boot.lock"
if [ ! -s "$layer/payload64.elf" ]; then
  echo "layer: building the firmware layer into $layer" >&2
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36layer.XXXXXX")
  trap 'rm -rf "$tmp"' EXIT
  trap 'exit 1' INT TERM
  rm -rf "$bench/work/powernv" "$bench/out/openbios-powernv.elf"
  { "$bench/build.sh" powernv && cp "$bench/out/openbios-powernv.elf" "$tmp/" \
    && /usr/bin/make -C "$firmware" O="$tmp" OFW="$tmp/openbios-powernv.elf" CROSS="$cross" \
      OBJCOPY="$binutils/bin/powerpc64-linux-gnu-objcopy" READELF="$binutils/bin/powerpc64-linux-gnu-readelf"; } > "$log" 2>&1 9>&- \
    || fail "the firmware layer does not build: $log"
  mkdir -p "$layer"
  cp "$tmp/payload64.elf" "$layer/.payload64.$$"
  mv "$layer/.payload64.$$" "$layer/payload64.elf"
fi
echo "$layer/payload64.elf"
