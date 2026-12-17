#!/bin/bash
# P15 step 1: the stage3 of the project's records "OS release, media and source", row "Gentoo stage3 for P15", into /mnt/gentoo (mounted
# by 00-disk.sh). Downloads it over the internet from the URL that row gives, or takes a copy brought with the scripts
# (P15_STAGE3=<file>, or the file of that name in the folder above src/), checks its size and sha256 against the values
# below, and unpacks it as the Gentoo Handbook for PPC64 does ("Installing stage file", line 418 of
# /Volumes/osport/resources/docs/ibmpower/gentoo-handbook-ppc64/gentoo-handbook-ppc64-stage.html).
# Usage: 01-stage3.sh (no arguments). Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

STAGE3_NAME=stage3-ppc64-openrc-20261210T030054Z.tar.xz
STAGE3_URL=https://distfiles.gentoo.org/releases/ppc/autobuilds/20261210T030054Z/stage3-ppc64-openrc-20261210T030054Z.tar.xz
STAGE3_SHA256=c5e7972b760688841f918e7406855c384f16fee1471c068bcbf2831c12c20290
STAGE3_BYTES=250687536
mnt=/mnt/gentoo

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
p15_start 01-stage3
[ "$(id -u)" -eq 0 ] || p15_refuse "run as root"
mountpoint -q "$mnt" || p15_refuse "$mnt is not mounted (00-disk.sh mounts it)"
left=$(find "$mnt" -mindepth 1 -maxdepth 1 ! -name lost+found ! -name boot ! -name "$STAGE3_NAME" ! -name "$STAGE3_NAME.part")
[ -z "$left" ] || p15_refuse "$mnt is not empty: $left"

file=$mnt/$STAGE3_NAME
local_copy=${P15_STAGE3:-$p15_root/$STAGE3_NAME}
if [ -f "$local_copy" ]; then
  echo "copy brought with the scripts: $local_copy"
  cp -- "$local_copy" "$file.part"
else
  echo "downloading $STAGE3_URL over the internet"
  curl -fsSL --retry 3 -o "$file.part" "$STAGE3_URL"
fi
bytes=$(stat -c %s "$file.part")
have=$(sha256sum "$file.part" | cut -d' ' -f1)
echo "stage3 $STAGE3_NAME: $bytes bytes, sha256 $have"
if [ "$bytes" != "$STAGE3_BYTES" ] || [ "$have" != "$STAGE3_SHA256" ]; then
  mv -- "$file.part" "$file.bad"
  p15_refuse "stage3 is $bytes bytes, sha256 $have; the project's records names $STAGE3_BYTES bytes, sha256 $STAGE3_SHA256 (kept as $file.bad)"
fi
echo "sha256 OK $have $STAGE3_NAME"
mv -- "$file.part" "$file"

tar xpf "$file" --xattrs-include='*.*' --numeric-owner -C "$mnt"
rm -- "$file"
[ -x "$mnt/usr/bin/emerge" ] || { echo "no usr/bin/emerge after unpacking"; exit 1; }
cat "$mnt/etc/gentoo-release" 2>/dev/null || true
df -h "$mnt" "$mnt/boot"
p15_done
