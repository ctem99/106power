#!/bin/bash
# P2: makes work/p2-guests/community-10.6.8-B1.qcow2, the guest with the community build of Mac OS X 10.6.8 for PowerPC, Beta 1.
# It is no Apple release: its _SOURCE.md names who made it and of what. It is used as it is, nothing in it is changed.
#   usage: community.sh
# The build comes as the image of one HFS+ volume without a partition map, which no firmware starts from. A Leopard 10.5.8 guest
# that reaches no other machine gets a blank 40 GB disk and the image, on a CD made here; there, as root,
# src/p2-guests/community-restore.sh gives the disk an Apple partition map with one Journaled HFS+ volume, restores the image to
# that volume with /usr/sbin/asr (imagescan, then restore with --erase), and blesses the volume with its own BootX.
# Each file of the volume is then compared with the image on this Mac (src/p2-guests/volume_compare.py), and the disk becomes one
# read-only file, whose sha256 is printed; it belongs in src/p2-guests/images.sha256, which tests/p2/community.sh reads.
# Record runs/P2/community-10.6.8-B1-restore/<UTC time>/: update.txt (what the guest said, with the time), source.txt (the image
# and its sha256), asr.txt, bless.txt, compare.txt.
# An image that is there already is not made again: move it away first. When a step fails the guest's overlay stays, and the
# message names it. Needs what run.sh needs, and 25 GB free. About an hour.
# Exits 0 when the image is made; 1 when a step or a check fails, whose record tells where; 2 on a usage error.
source "$(dirname "$0")/leopard.sh"

source_image=/Volumes/osport/resources/os/install/macosx/MacOSX-10.6.8-PPC-community-B1/10.6.8_PPC_B1.dmg
made=$images/community-10.6.8-B1.qcow2
blank=$images/overlays/community-blank-$$.qcow2
raw=$images/overlays/community-compare-$$.img
folder=$images/overlays/community-cd-$$
attached=()

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
[ ! -e "$made" ] || die "$made is there already"
[ -r "$updated" ] || die "no $updated"
[ -r "$images/ssh/config" ] && [ -r "$images/ssh/password" ] || die "no login settings in $images/ssh"
mkdir -p "$images/overlays"

clean() {
  local d
  kill $runner 2> /dev/null || true
  for d in ${attached[@]+"${attached[@]}"}; do hdiutil detach -quiet "$d" 2> /dev/null || hdiutil detach -quiet -force "$d" || true; done
  rm -rf "$tmp" "$folder"
  rm -f "$raw" ${cd_image:+"$cd_image"}
}
trap clean EXIT

restore() { local side=$here/community-restore.sh; in_guest "$@"; }

# mounted <image> <folder> [<hdiutil options>]: mounts the one HFS+ volume of an image there, read-only
mounted() {
  local image=$1 at=$2 list part
  shift 2
  mkdir -p "$at"
  list=$(hdiutil attach -readonly -nomount -noverify "$@" "$image" 2> /dev/null) || die "$image is not attached"
  attached+=("$(awk 'NR == 1 { print $1 }' <<< "$list")")
  part=$(awk '/Apple_HFS/ { print $1 }' <<< "$list")
  [ -n "$part" ] || part=${attached[${#attached[@]} - 1]}
  mount -t hfs -o rdonly,nobrowse,noowners "$part" "$at" || die "the volume of $image is not mounted"
}

sum=$(openssl dgst -sha256 -r "$source_image" | cut -d' ' -f1)
grep -F "\`$(basename "$source_image")\`" "$(dirname "$source_image")/_SOURCE.md" | grep -qF "$sum" \
  || die "$source_image has not the sha256 of its _SOURCE.md"
md5=$(openssl dgst -md5 -r "$source_image" | cut -d' ' -f1)

mkdir "$folder"
cp "$source_image" "$folder/image.dmg"
cd_image=$images/community-cd-$$.dmg
hdiutil makehybrid -quiet -hfs -hfs-volume-name COMMUNITY -o "$cd_image" "$folder"
rm -rf "$folder"
"$qemu_img" create -q -f qcow2 "$blank" 40G

boot=
start --secs 86400 --disk "$updated" --disk "$blank" --cd "$cd_image" community-10.6.8-B1-restore
leopard=$(sed -n '1s/.* overlay //p' "$rec/disks.txt")
disk=$(sed -n '2s/.* overlay //p' "$rec/disks.txt")
echo "$source_image sha256 $sum $(dirname "$source_image")/_SOURCE.md" > "$rec/source.txt"
settled 10.5.8 14400
restore erase Restored >> "$rec/update.txt" || die "the disk is not partitioned: $rec"
restore restore /Volumes/COMMUNITY/image.dmg "$md5" || die "the restore did not start: $rec"
end=$((SECONDS + 43200)) last= said=
until grep -q '^exit ' <<< "$said"; do
  kill -0 $runner 2> /dev/null && [ $SECONDS -lt $end ] || die "the image is not restored: $rec; the disk is $disk"
  sleep 20
  if said=$(restore progress) && [ "$said" != "$last" ]; then note "$(tail -1 <<< "$said")"; last=$said; fi
done
restore messages > "$rec/asr.txt"
grep -q '^exit 0$' <<< "$said" || die "the image is not restored: $rec; the disk is $disk"
restore bless > "$rec/bless.txt" || die "the volume is not blessed: $rec; the disk is $disk"
shut_down

"$qemu_img" convert -O raw "$disk" "$raw"
chmod 444 "$raw"
mounted "$raw" "$tmp/restored" -imagekey diskimage-class=CRawDiskImage
mounted "$source_image" "$tmp/source"
python3 -I -B "$here/volume_compare.py" "$tmp/source" "$tmp/restored" > "$rec/compare.txt" \
  || die "the volume is not the image's: $rec/compare.txt; the disk is $disk"
note "$(tail -1 "$rec/compare.txt")"

one_file "$disk" "$made"
rm -f "$disk" "$leopard" "$blank"
