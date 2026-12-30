#!/bin/bash
# P35: makes the startup disk of src/p35-startup/disk.sh as large as the disk it is to be written to, in the image file: the copy of the partition
# table goes to the new end, the Mac OS X volume takes all the room behind it, and its file system is checked. The file stays sparse, so that
# it takes no more room here than before.
#
#   src/p35-startup/grow.sh <disk> <bytes>        <bytes>: of the whole disk, a multiple of 512, e.g. blockdev --getsize64 of it
#
# The volume is grown by this Mac's diskutil and checked by fsck_hfs -f; the partition keeps its UUID, by which the kernel finds its root. No disk
# of this Mac is attached or written, and no root rights are needed. Prints the volume's size and its check. Exits 0 when the disk is grown
# and the volume in order; 1 when not (the disk is then to be made anew), 2 on a usage error.
set -euo pipefail

PATH=/usr/bin:/bin:/usr/sbin:/sbin
here=$(cd "$(dirname "$0")" && pwd)
fail() { echo "grow: $*" >&2; exit 1; }
[ $# -eq 2 ] && [ -f "$1" ] && [[ $2 =~ ^[0-9]+$ ]] && [ $(($2 % 512)) = 0 ] || { sed -n 's/^#   \(src\/p35-startup.*\)/usage: \1/p' "$0" >&2; exit 2; }
disk=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
users=$(lsof -t -- "$disk" 2> /dev/null | tr '\n' ' ') || true
[ -z "$users" ] || fail "$disk is in use by process $users"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p35grow.XXXXXX")
node=''
cleanup() {
  [ -z "$node" ] || hdiutil detach "$node" > "$tmp/said" 2>&1 || { cat "$tmp/said" >&2; echo "grow: $node is still attached" >&2; return; }
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

python3 -I "$here/table.py" grow "$disk" "$(($2 / 512))" || fail "the partition table was not moved"
hdiutil attach -imagekey diskimage-class=CRawDiskImage -nobrowse -nomount "$disk" > "$tmp/node" 2> "$tmp/said" || { cat "$tmp/said" >&2; fail "$disk cannot be attached"; }
node=$(awk 'NR == 1 && $1 ~ /^\/dev\/disk[0-9]+$/ { print $1 }' "$tmp/node")
volume=$(awk '$2 == "Apple_HFS" { print $1; exit }' "$tmp/node")
[ -n "$node" ] && [ -n "$volume" ] || fail "no Mac OS X volume in $disk"
fsck_hfs -fy "${volume/disk/rdisk}" > "$tmp/before" 2>&1 || { cat "$tmp/before" >&2; fail "the volume was not in order"; }
diskutil resizeVolume "$volume" R > "$tmp/said" 2>&1 || { cat "$tmp/said" >&2; fail "the volume does not grow"; }
diskutil unmountDisk "$node" > /dev/null 2>&1 || true
fsck_hfs -fn "${volume/disk/rdisk}" > "$tmp/after" 2>&1 || { cat "$tmp/after" >&2; fail "the grown volume is not in order"; }
tail -1 "$tmp/after"
hdiutil detach "$node" > "$tmp/said" 2>&1 || { cat "$tmp/said" >&2; fail "$node cannot be detached"; }
node=''
python3 -I "$here/table.py" read "$disk" | awk '{ printf "the Mac OS X volume has %d bytes, partition %s\n", $4 * 512, $5 }'
