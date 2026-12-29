#!/bin/bash
# P7: writes a startup disk of src/p35-startup, as a qcow2 image, onto one of the project's volumes on the S822. Runs there, in its Linux, as root.
#
#   to-disk.sh <image.qcow2> <SCSI address> <device id>            says what it would do and writes nothing
#   to-disk.sh <image.qcow2> <SCSI address> <device id> --write    writes and compares
#
# <SCSI address> is 0:2:3, 0:2:5 or 0:2:6; any other is refused here, whatever is asked. The volume is found by that address below the SAS
# adapter (never by its letter, which changes from start to start), and its device_id has to be the given one: when a volume is missing the
# numbers move. Refused are also a volume with AIX's label (C9C2D4C1 at sector 0, "_LVM" at sector 7), one in use (mounted, swap, held by
# another device), and one smaller than the image. All of it is looked at again directly before the write.
# On this Mac before: qemu-img convert -c -O qcow2 <disk>.raw <disk>.qcow2
# TO_DISK_ROOT=<folder>: another / for /sys, /proc and /dev, for a trial. Exits 0; 1 refused or failed; 2 on usage.
set -euo pipefail

root=${TO_DISK_ROOT:-}
fail() { echo "to-disk: $*" >&2; exit 1; }
[ $# -eq 3 ] || { [ $# -eq 4 ] && [ "$4" = --write ]; } || { sed -n 's/^#   \(to-disk.*\)/usage: \1/p' "$0" >&2; exit 2; }
image=$1 address=$2 wanted=${3#0x} write=${4:-}
case $address in 0:2:3 | 0:2:5 | 0:2:6) ;; *) fail "$address is not one of the project's volumes (0:2:3, 0:2:5, 0:2:6)" ;; esac
[ -r "$image" ] || fail "cannot read $image"
size=$(qemu-img info --output=json "$image" | sed -n 's/^    "virtual-size": \([0-9]*\),*$/\1/p' | head -1)
[ -n "$size" ] || fail "$image is no image"

look() {
  local d host names
  disk=''
  for d in "$root"/sys/class/scsi_device/*":${address#0:}:0"; do
    [ -e "$d" ] || continue
    host=${d##*/} host=${host%%:*}
    [ "$(cat "$root/sys/class/scsi_host/host$host/proc_name")" = ipr ] || continue
    [ -z "$disk" ] || fail "two adapters have a volume $address"
    names=("$d"/device/block/*)
    disk=${names[0]##*/} at=$d/device
  done
  [ -n "$disk" ] && [ "$disk" != '*' ] || fail "no volume at $address"
  device=$(tr -d ' \n' < "$at/device_id") device=${device#0x}
  [ "$device" = "$wanted" ] || fail "the volume at $address is $device, not $wanted: the numbers have moved or it is another one"
  bytes=$(($(cat "$root/sys/block/$disk/size") * 512))
  [ "$bytes" -ge "$size" ] || fail "$address has $bytes bytes, the image $size"
  [ -z "$root" ] && [ ! -b "/dev/$disk" ] && fail "/dev/$disk is no block device"
  [ "$(od -An -tx1 -N4 "$root/dev/$disk" | tr -d ' ')" != c9c2d4c1 ] || fail "$address has AIX's label"
  [ "$(od -An -c -j3584 -N4 "$root/dev/$disk" | tr -d ' ')" != _LVM ] || fail "$address has AIX's volume group"
  ! grep -qE "^/dev/$disk[0-9]* " "$root/proc/mounts" || fail "$address is mounted"
  ! grep -qE "^/dev/$disk[0-9]* " "$root/proc/swaps" || fail "$address is swap space"
  for d in "$root/sys/block/$disk/holders"/* "$root/sys/block/$disk/$disk"*/holders/*; do [ ! -e "$d" ] || fail "$address is held by ${d##*/}"; done
}
look
first=$disk
echo "$address: /dev/$disk, device id $device, $(cat "$at/vendor" "$at/model" | tr -s ' \n' ' '), $bytes bytes; the image has $size"
echo "partitions now: $(cd "$root/sys/block/$disk" && echo "$disk"[0-9]* | sed 's/^[^ ]*\[0-9\]\*$/none/')"
[ -n "$write" ] || { echo 'nothing is written; --write does it'; exit 0; }
look
[ "$disk" = "$first" ] || fail "the volume has another name than a moment ago"
qemu-img convert -n -O raw "$image" "$root/dev/$disk"
sync
# the volume is larger than the image: as much of it as the image has is compared
kind=host_device; [ -z "$root" ] || kind=file
qemu-img compare --image-opts "driver=qcow2,file.driver=file,file.filename=$image" \
  "driver=raw,size=$size,file.driver=$kind,file.filename=$root/dev/$disk" || fail "$address does not hold what the image has"
[ -n "$root" ] || blockdev --rereadpt "/dev/$disk" || true
echo "written and compared: $address"
