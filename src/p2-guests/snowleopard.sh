#!/bin/bash
# P2: makes work/p2-guests/snowleopard-<build>.qcow2, the guest with an Apple Snow Leopard build for PowerPC on mac99.
#   usage: snowleopard.sh <build>            10A96 or 10A190
# 1. Apple's system: a Leopard 10.5.8 guest that reaches no other machine gets a blank 40 GB disk and the build's DVD, makes
#    the disk an Apple partition map with one Journaled HFS+ volume and installs the DVD's packages on it, unchanged, with
#    /usr/sbin/installer; each file of the packages' bills of materials is compared with the volume. The commands are in
#    src/p2-guests/snowleopard-install.sh. The result, work/p2-guests/overlays/snowleopard-<build>-system.qcow2, is kept and
#    used again when it is there, as this takes hours.
# 2. The adapted parts: the drivers of a G4 Mac that the build lacks (src/p2-snowleopard/parts.tsv), made there from Apple's
#    published source or by changing the binary, and made now when work/p2-snowleopard/<build>/ has them not. A Leopard guest
#    puts them into the volume beside the build's own kexts, blesses the volume with the build's own BootX, or, as 10A190 has
#    none, with the one src/p2-snowleopard/bootx.sh makes from Apple's source, and makes the Leopard guest's `user`, with its
#    password and ssh key, a user of it: Remote Login on, Setup Assistant done.
# 3. The new system starts for the first time, in the same way as the guest will be used, and makes its caches; its power,
#    screen saver and Software Update settings are made as the Leopard guest's, and it is shut down when Spotlight's index
#    is done.
# 4. The disk becomes one read-only file, whose sha256 is printed; it belongs in src/p2-guests/images.sha256, which
#    tests/p2/snowleopard.sh reads. Beside it lies snowleopard-<build>.adapted.txt, a line per adapted part, tab-separated:
#    its place in /System/Library/Extensions, or from / on for one that is no kext, its way ("source" with tag, commit and
#    patches, or "binary" with the changes), its version, the sha256 of its binary.
# No file of a Leopard system goes into the volume, except the account's own records.
# Records runs/P2/snowleopard-<build>-system/<UTC time>/ (update.txt, installer.txt, compare.txt) and
# runs/P2/snowleopard-<build>-parts/<UTC time>/ (update.txt, parts.txt, adapted.txt) and
# runs/P2/snowleopard-<build>-first/<UTC time>/ (update.txt).
# An image that is there already is not made again: move it away first. When a step fails the overlays stay.
# Exits 0 when the image is made; 1 when a step fails, whose record tells where; 2 on a usage error.
source "$(dirname "$0")/leopard.sh"

build=${1:-}
bootx=  # the folder of the BootX that is put in, when the build has none
case $build in
  10A96)
    disc=/Volumes/osport/resources/os/install/macosx/MacOSX-10.6-10A96/10.6_snowleopard_DP_10A96_clientdvd.iso
    disc_name="/Volumes/Mac OS X Install DVD" ;;
  10A190)
    disc=/Volumes/osport/resources/os/install/macosx/MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso
    disc_name="/Volumes/Mac OS X Install DVD"
    bootx=$main/work/p2-snowleopard/BootX ;;
  *) echo "usage: $0 10A96|10A190" >&2; exit 2 ;;
esac
[ $# -eq 1 ] || { echo "usage: $0 10A96|10A190" >&2; exit 2; }
image=$images/snowleopard-$build.qcow2
system=$images/overlays/snowleopard-$build-system.qcow2
parts=$main/work/p2-snowleopard/$build
adapt=$here/../p2-snowleopard

[ ! -e "$image" ] || die "$image is there already"
[ -r "$updated" ] || die "no $updated"
[ -r "$images/ssh/config" ] && [ -r "$images/ssh/password" ] || die "no login settings in $images/ssh"
mkdir -p "$images/overlays"

# volume <arguments of snowleopard-install.sh>: runs it in the guest
volume() { local side=$here/snowleopard-install.sh; in_guest "$@"; }

# second: the overlay of the guest's second disk
second() { disk=$(sed -n '2s/.* overlay //p' "$rec/disks.txt"); leopard=$(sed -n '1s/.* overlay //p' "$rec/disks.txt"); }

make_system() {
  local blank=$images/overlays/snowleopard-blank-$$.qcow2 end last= said=
  "$qemu_img" create -q -f qcow2 "$blank" 40G
  boot=
  start --secs 172800 --disk "$updated" --disk "$blank" --cd "$disc" "snowleopard-$build-system"
  second
  settled 10.5.8 14400
  volume erase "Snow Leopard" >> "$rec/update.txt" || die "the disk is not partitioned: $rec"
  volume packages "$disc_name" || die "the installer did not start: $rec"
  end=$((SECONDS + 86400))
  until grep -q '^all$' <<< "$said"; do
    kill -0 $runner 2>/dev/null && [ $SECONDS -lt $end ] || die "the packages are not installed: $rec; the disk is $disk"
    sleep 60
    if said=$(volume progress) && [ "$said" != "$last" ]; then note "$(tail -1 <<< "$said")"; last=$said; fi
  done
  volume messages > "$rec/installer.txt"
  ! grep -v '^all$' <<< "$said" | grep -v ' status 0 ' || die "a package is not installed: $rec; the disk is $disk"
  volume compare "$disc_name" > "$rec/compare.txt" || die "the files are not compared: $rec"
  shut_down
  one_file "$disk" "$system"
  rm -f "$disk" "$leopard" "$blank"
}

# collect <folder>: the adapted parts, each in its place, in <folder>/Extensions, and their list in <folder>/adapted.txt
collect() {
  local set kext part place info changed
  for set in platform macio network; do
    for kext in $(sed -n 's/^kext //p' "$adapt/sets/$set"); do
      [ -s "$parts/$kext.build/made.txt" ] || { "$adapt/build.sh" "$build" "$set" > /dev/null || die "$set is not built"; break; }
    done
  done
  [ -d "$parts/ApplePMU.kext" ] || python3 -B "$adapt/applepmu.py" -o "$(dirname "$parts")" "$build" > /dev/null || die "no ApplePMU.kext"
  changed=$(changes ApplePMU.kext) && [ -n "$changed" ] || die "ApplePMU.kext is not what applepmu.py makes"
  mkdir -p "$1/Extensions"
  for part in "$parts"/*.kext; do
    kext=$(basename "$part")
    place=$(awk -F'\t' -v k="$kext" '$4 == k || $4 ~ "/" k "$" { print $4; exit }' "$adapt/parts.tsv")
    [ -n "$place" ] || die "$kext is not in parts.tsv"
    mkdir -p "$(dirname "$1/Extensions/$place")"
    ditto --norsrc --noextattr "$part" "$1/Extensions/$place"
    info=$1/Extensions/$place/Contents/Info.plist
    if [ -s "${part%.kext}.build/made.txt" ]; then
      awk -F'\t' -v OFS='\t' -v p="$place" '{ print p, "source " $2 " " $3 ", patches: " $4, $5, $6 }' "${part%.kext}.build/made.txt"
    else
      printf '%s\tbinary of 10.5.8, changed: %s\t%s\t%s\n' "$place" "$changed" \
        "$(plutil -extract CFBundleVersion raw -o - "$info")" \
        "$(openssl dgst -sha256 -r "$(dirname "$info")/MacOS/$(plutil -extract CFBundleExecutable raw -o - "$info")" | cut -d' ' -f1)"
    fi
  done > "$1/adapted.txt"
  [ -z "$bootx" ] || collect_bootx "$1"
}

# collect_bootx <folder>: the built BootX as <folder>/bootx.bootinfo, and its line in <folder>/adapted.txt
collect_bootx() {
  local patch sum names=
  [ -s "$bootx/bootx.bootinfo" ] || "$adapt/bootx.sh" -o "$bootx" > /dev/null || die "BootX is not built"
  for patch in "$adapt"/patches/bootx/*.patch; do
    sum=$(openssl dgst -sha256 -r "$patch" | cut -d' ' -f1)
    grep -qF "/$(basename "$patch") sha256 $sum" "$bootx/sources.txt" || die "$bootx is made without $(basename "$patch") as it is now"
    names="$names $(basename "$patch")"
  done
  cp "$bootx/bootx.bootinfo" "$1/bootx.bootinfo"
  awk -v OFS='\t' -v names="${names# }" -v sum="$(openssl dgst -sha256 -r "$1/bootx.bootinfo" | cut -d' ' -f1)" \
    '$2 ~ /^BootX-/ { print "/usr/standalone/ppc/bootx.bootinfo", "source " $2 " " $3 ", patches: " names, substr($2, 7), sum }' \
    "$bootx/sources.txt" >> "$1/adapted.txt"
}

# changes <kext>: the changes applepmu.py makes to the binary, said by itself, in one line
changes() {
  python3 -B "$adapt/applepmu.py" -o "$tmp/again" "$build" > "$tmp/changes.txt" || return
  cmp -s "$tmp/again/$build/$1/Contents/MacOS/${1%.kext}" "$parts/$1/Contents/MacOS/${1%.kext}" || return
  sed -n 's/^  symbol /symbol /p; s/^  file offset /offset /p' "$tmp/changes.txt" | paste -s -d ';' - | sed 's/;/; /g'
}

put_parts() {
  local folder=$tmp/parts
  collect "$folder"
  cp "$images/ssh/id_rsa.pub" "$folder/authorized_keys"
  cd_image=$images/snowleopard-parts-$$.dmg
  hdiutil makehybrid -quiet -hfs -hfs-volume-name PARTS -o "$cd_image" "$folder"
  boot=
  start --secs 28800 --disk "$updated" --disk "$system" --cd "$cd_image" "snowleopard-$build-parts"
  second
  cp "$folder/adapted.txt" "$rec/adapted.txt"
  settled 10.5.8 14400
  volume parts /Volumes/PARTS > "$rec/parts.txt" || die "the parts are not put in: $rec"
  ! grep '^there already' "$rec/parts.txt" || die "the build has a part of its own: $rec"
  [ "$(grep -c '^put in: ' "$rec/parts.txt")" -eq "$(wc -l < "$rec/adapted.txt")" ] || die "not every part is put in: $rec"
  volume account /Volumes/PARTS >> "$rec/parts.txt" || die "the account is not made: $rec"
  shut_down
}

first_start() {
  local before=$disk
  boot=
  rm -f "$leopard"
  start --secs 86400 --disk "$before" "snowleopard-$build-first"
  settled 10.6 14400
  volume settings >> "$rec/update.txt" || die "a setting is not made: $rec; the disk is $disk"
  indexed 14400
  shut_down
  before_last=$before
}

[ -r "$system" ] || make_system
put_parts
first_start
one_file "$disk" "$image"
cp "$tmp/parts/adapted.txt" "${image%.qcow2}.adapted.txt"
rm -f "$disk" "$before_last"
