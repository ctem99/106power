#!/bin/bash
# P35: the startup disk, made on this Mac in an image file: a GUID partition table, a FAT32 partition of 1 GiB for the startup sets of
# src/p35-startup/set.sh, which petitboot reads, and a Mac OS X volume, copied block by block from the disk image it is on.
#
#   src/p35-startup/disk.sh <image> [<disk>]
#
# <image>  a disk image with one HFS+ partition on an Apple partition map or a GUID table, of any format QEMU reads: a disk of
#          src/p36-leopard/disk.sh, say. It is only read, and each file of its chain of overlays is checked first: of one that is cut
#          short the missing part would be read as zeros
# <disk>   the raw image to make, with holes where nothing is; not one that is there already. Without it work/p35/<name of the
#          image>.raw of the main checkout. A copy that takes no room: /bin/cp -c <disk> <copy>
# Prints the path of the disk and nothing else on stdout. No disk of this Mac is attached or written, and no root rights are needed.
# Exits 0 when the disk is there; 1 when not, and then nothing of it is left; 2 on a usage error.
set -euo pipefail

PATH=/usr/bin:/bin:/usr/sbin:/sbin
startup=2097152                                   # the FAT partition's sectors of 512 bytes
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
img=$main/work/p16-qemu/$(uname -m)/install/bin/qemu-img
table() { python3 -I "$here/table.py" "$@"; }
fail() { echo "disk: $*" >&2; exit 1; }

[ $# -ge 1 ] && [ $# -le 2 ] && [ -n "$1" ] || { sed -n 's/^#   \(src\/p35-startup.*\)/usage: \1/p' "$0" >&2; exit 2; }
[ -r "$1" ] || fail "cannot read $1"
[ -x "$img" ] || fail "no $img: src/p16-qemu/build.sh makes it"
image=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
name=$(basename "$image")
disk=${2:-$main/work/p35/${name%.*}.raw}
[ ! -e "$disk" ] || fail "$disk is there already"
mkdir -p "$(dirname "$disk")"
disk=$(cd "$(dirname "$disk")" && pwd)/$(basename "$disk")

tmp=$(mktemp -d "$disk.XXXXXX")                   # beside the disk: its files are as large
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

"$img" info --backing-chain --output=json "$image" > "$tmp/chain" || fail "QEMU does not read $image"
python3 -I -c 'import json, sys
for i in json.load(open(sys.argv[1])): print(i["format"], i["virtual-size"], i["filename"])' "$tmp/chain" > "$tmp/files"
while read -r format size file; do
  [ "$format" != qcow2 ] || "$img" check -q -f qcow2 "$file" > "$tmp/check" 2>&1 || { tail -3 "$tmp/check" >&2; fail "$file is damaged or cut short"; }
done < "$tmp/files"
read -r format size file < "$tmp/files"
"$img" dd -f "$format" -O raw bs=512 count=128 if="$image" of="$tmp/first" || fail "the first sectors of $image cannot be read"
where=$(table volume "$tmp/first" $((size / 512))) || fail "no Mac OS X volume found in $image"
read -r from count <<< "$where"

: > "$tmp/disk"
where=$(table write "$tmp/disk" "$startup" "$count")
read -r fat volume <<< "$where"

# all the numbers are given: newfs_msdos asks a device for them, not a file
mkfile -n $((startup * 512)) "$tmp/fat"
newfs_msdos -F 32 -S 512 -s "$startup" -h 255 -u 63 -o "$fat" -v STARTUP "$tmp/fat" >&2 || fail "no FAT file system"

# put <file> <its format> <first sector> <sectors> <first sector on the disk>: copies that part of the file into the disk
put() {
  "$img" convert -n --target-is-zero -W --image-opts --target-image-opts \
    "driver=raw,offset=$(($3 * 512)),size=$(($4 * 512)),file.driver=$2,file.file.driver=file,file.file.filename=${1//,/,,}" \
    "driver=raw,offset=$(($5 * 512)),size=$(($4 * 512)),file.driver=file,file.filename=${tmp//,/,,}/disk"
}
put "$tmp/fat" raw 0 "$startup" "$fat" || fail "the FAT file system is not copied"
put "$image" "$format" "$from" "$count" "$volume" || fail "the Mac OS X volume is not copied"

table read "$tmp/disk" > /dev/null
mv -n "$tmp/disk" "$disk"
[ ! -e "$tmp/disk" ] || fail "$disk is there already"
echo "$disk"
