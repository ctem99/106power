#!/bin/bash
# P15 step 0: the disk of the new Gentoo install, SCSI 0:2:2, taken by its SCSI address, never by an sdX
# name, which moves across boots (sources/s822-2026-12-16/the project's records lines 20, 24). Lists every disk with its address,
# model, size and partition table; refuses the AIX disks 0:2:0, 0:2:1 and 0:2:4 outright and any other
# address but 0:2:2; refuses unless the disk at 0:2:2 is empty or holds the earlier tries' GPT of PReP, /boot ext4, swap
# and root ext4, unless nothing on it is mounted or in use as swap, unless no other device carries the
# filesystem labels boot, swap or gentoo (fstab names them by LABEL), and unless the user types the address back. Then
# writes a GPT of four partitions (PReP "prep", "boot" ext4, "swap", "gentoo" ext4 for the root), makes the filesystems
# with those labels, mounts the root at /mnt/gentoo and /boot under it, and turns the swap on.
# Usage: 00-disk.sh [--dry-run] [address]   (address 0:2:2 when not given; --dry-run lists and checks, writes nothing)
# P15_LSBLK=<file> reads the disk listing from <file> (the output of the lsblk command below) instead of running lsblk;
# it is meant for --dry-run in tests/p15/scripts.sh. Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

target=0:2:2
aix="0:2:0 0:2:1 0:2:4"
mnt=/mnt/gentoo
type_prep=9e1a2d38-c612-4316-aa26-8b49521e5a8b
type_linux=0fc63daf-8483-4772-8e79-3d69d8477de4
type_swap=0657fd6d-a4ab-43c4-84e5-0933c84b4f4f
min_bytes=$((64 * 1024 * 1024 * 1024))

dry=0
addr=
for a in "$@"; do
  case $a in
    --dry-run) dry=1 ;;
    -*) echo "usage: $0 [--dry-run] [address]" >&2; exit 2 ;;
    *) [ -z "$addr" ] || { echo "usage: $0 [--dry-run] [address]" >&2; exit 2; }; addr=$a ;;
  esac
done
addr=${addr:-$target}

p15_start 00-disk
[ $dry -eq 1 ] && echo "dry run: nothing is written"

for x in $aix; do
  if [ "$addr" = "$x" ]; then
    p15_refuse "$addr is an AIX disk (sources/s822-2026-12-16/the project's records line 8); it is never touched"
  fi
done
if [ "$addr" != "$target" ]; then
  p15_refuse "$addr is not the install disk; D11 names SCSI $target only"
fi

cols=NAME,KNAME,PKNAME,TYPE,HCTL,MODEL,SIZE,PTTYPE,PARTTYPE,PARTN,FSTYPE,LABEL,MOUNTPOINTS
if [ -n "${P15_LSBLK:-}" ]; then
  [ $dry -eq 1 ] || p15_refuse "P15_LSBLK is for --dry-run only"
  if ! listing=$(cat -- "$P15_LSBLK"); then
    echo "cannot read $P15_LSBLK"; exit 1
  fi
  echo "listing read from $P15_LSBLK"
else
  [ "$(id -u)" -eq 0 ] || p15_refuse "run as root"
  command -v udevadm >/dev/null && udevadm settle
  listing=$(lsblk -n -b -P -o "$cols")
fi
[ -n "$listing" ] || p15_refuse "lsblk listed no devices"

field() {
  if [[ $1 =~ (^|[[:space:]])$2=\"([^\"]*)\" ]]; then
    printf '%s' "${BASH_REMATCH[2]}"
  fi
}
trim() {
  local s=$1
  s=${s#"${s%%[![:space:]]*}"}
  s=${s%"${s##*[![:space:]]}"}
  printf '%s' "$s"
}

mapfile -t lines <<< "$listing"
echo "== disks (SCSI address host:channel:target:lun, model, bytes, partition table)"
disks=()
for l in "${lines[@]}"; do
  [ "$(field "$l" TYPE)" = disk ] || continue
  k=$(field "$l" KNAME)
  disks+=("$k")
  printf '%-10s %-12s %-28s %16s %-5s %s\n' "$k" "$(field "$l" HCTL)" "$(trim "$(field "$l" MODEL)")" \
    "$(field "$l" SIZE)" "$(field "$l" PTTYPE)" "$(field "$l" FSTYPE)"
  for p in "${lines[@]}"; do
    [ "$(field "$p" TYPE)" = part ] && [ "$(field "$p" PKNAME)" = "$k" ] || continue
    printf '  %-10s part %-3s %16s %-38s %-6s %s\n' "$(field "$p" KNAME)" "$(field "$p" PARTN)" "$(field "$p" SIZE)" \
      "$(field "$p" PARTTYPE)" "$(field "$p" FSTYPE)" "$(field "$p" LABEL)"
  done
done
[ ${#disks[@]} -gt 0 ] || p15_refuse "no disk listed"

sel=()
for l in "${lines[@]}"; do
  [ "$(field "$l" TYPE)" = disk ] || continue
  h=$(field "$l" HCTL)
  [ "${h%:*}" = "$addr" ] && sel+=("$l")
done
[ ${#sel[@]} -eq 1 ] || p15_refuse "${#sel[@]} disks at SCSI $addr (host:channel:target), one expected"
disk=${sel[0]}
k=$(field "$disk" KNAME)
hctl=$(field "$disk" HCTL)
size=$(field "$disk" SIZE)
pttype=$(field "$disk" PTTYPE)
echo "== selected: $k at SCSI $hctl, $(trim "$(field "$disk" MODEL)"), $size bytes, table '${pttype:-none}'"
for x in $aix; do
  [ "${hctl%:*}" != "$x" ] || p15_refuse "selected disk is at AIX address $x"
done
[ "$size" -ge $min_bytes ] || p15_refuse "$k has $size bytes, less than $min_bytes"

parts=()
for p in "${lines[@]}"; do
  [ "$(field "$p" TYPE)" = part ] && [ "$(field "$p" PKNAME)" = "$k" ] && parts+=("$p")
done
for l in "$disk" "${parts[@]}"; do
  [ -z "$(field "$l" MOUNTPOINTS)" ] || p15_refuse "$(field "$l" KNAME) is mounted at $(field "$l" MOUNTPOINTS)"
done
if [ -z "${P15_LSBLK:-}" ] && [ -r /proc/swaps ]; then
  for l in "$disk" "${parts[@]}"; do
    ! grep -q "^/dev/$(field "$l" KNAME) " /proc/swaps || p15_refuse "$(field "$l" KNAME) is in use as swap"
  done
fi

if [ -z "$pttype" ] && [ -z "$(field "$disk" FSTYPE)" ] && [ ${#parts[@]} -eq 0 ]; then
  if [ -z "${P15_LSBLK:-}" ]; then
    sig=$(wipefs -n "/dev/$k")
    [ -z "$sig" ] || p15_refuse "$k has no partition table but carries signatures: $sig"
  fi
  echo "== $k is empty"
elif [ "$pttype" = gpt ] && [ ${#parts[@]} -eq 4 ]; then
  bad=
  for p in "${parts[@]}"; do
    n=$(field "$p" PARTN); t=$(field "$p" PARTTYPE); f=$(field "$p" FSTYPE)
    case $n in
      1) [ "${t,,}" = "$type_prep" ] || bad="$bad partition 1 type $t, PReP expected;" ;;
      2) [ "$f" = ext4 ] || bad="$bad partition 2 holds '$f', ext4 expected;" ;;
      3) [ "$f" = swap ] || bad="$bad partition 3 holds '$f', swap expected;" ;;
      4) [ "$f" = ext4 ] || bad="$bad partition 4 holds '$f', ext4 expected;" ;;
      *) bad="$bad partition number '$n';" ;;
    esac
  done
  [ -z "$bad" ] || p15_refuse "$k is not empty and not the earlier tries' GPT:$bad"
  echo "== $k holds the earlier tries' GPT: PReP, ext4, swap, ext4"
else
  p15_refuse "$k is not empty and not the earlier tries' GPT (table '${pttype:-none}', ${#parts[@]} partitions)"
fi

for l in "${lines[@]}"; do
  lab=$(field "$l" LABEL)
  case $lab in boot|swap|gentoo) ;; *) continue ;; esac
  [ "$(field "$l" PKNAME)" = "$k" ] && continue
  p15_refuse "$(field "$l" KNAME), not on $k, carries the filesystem label $lab that fstab uses"
done

if [ -z "${P15_LSBLK:-}" ] && mountpoint -q "$mnt"; then
  p15_refuse "$mnt is already a mount point"
fi

echo "== to write on $k (SCSI $hctl): GPT; 1 prep 8 MiB PReP; 2 boot 2 GiB ext4; 3 swap 16 GiB; 4 gentoo the rest, ext4"
if [ $dry -eq 1 ]; then
  echo "dry run: selected $k at SCSI $hctl; nothing written"
  echo "00-disk dry run end"
  p15_close
  exit 0
fi

[ -r /dev/tty ] || p15_refuse "no terminal to type the address back"
read -r -p "Type the SCSI address $addr to write over $k: " answer < /dev/tty
echo "typed: '$answer'"
[ "$answer" = "$addr" ] || p15_refuse "the address typed back is not $addr"

dev=/dev/$k
sfdisk --wipe always --wipe-partitions always --label gpt "$dev" <<EOF
label: gpt
size=8MiB, type=$type_prep, name=prep
size=2GiB, type=$type_linux, name=boot
size=16GiB, type=$type_swap, name=swap
type=$type_linux, name=gentoo
EOF
udevadm settle

part() {
  local f
  for f in /sys/class/block/"$k"/*/partition; do
    [ -r "$f" ] && [ "$(cat "$f")" = "$1" ] && { basename "$(dirname "$f")"; return 0; }
  done
  return 1
}
p1=/dev/$(part 1); p2=/dev/$(part 2); p3=/dev/$(part 3); p4=/dev/$(part 4)
echo "partitions: $p1 $p2 $p3 $p4"

dd if=/dev/zero of="$p1" bs=1M count=8 conv=fsync status=none
mkfs.ext4 -F -q -L boot "$p2"
mkswap -L swap "$p3"
mkfs.ext4 -F -q -L gentoo "$p4"
udevadm settle

mkdir -p "$mnt"
mount "$p4" "$mnt"
mkdir -p "$mnt/boot"
mount "$p2" "$mnt/boot"
swapon "$p3"

lsblk -o NAME,HCTL,SIZE,PARTTYPE,PARTLABEL,LABEL,FSTYPE,MOUNTPOINTS "$dev"
blkid "$p1" "$p2" "$p3" "$p4"
p15_done
