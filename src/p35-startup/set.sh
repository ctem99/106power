#!/bin/bash
# P35: puts a startup set on the startup disk of src/p35-startup/disk.sh. A set is a folder on the disk's FAT partition with the firmware
# layer, the startup file (kernel and drivers) and the kernel's boot-args; petitboot reads the menu there, grub.cfg, and starts one.
#
#   src/p35-startup/set.sh put [--beside] <disk> <layer> <startup file> [<boot-args>]
#   src/p35-startup/set.sh good <disk>
#   src/p35-startup/set.sh list <disk>
#
# put    makes the set the disk's newest, osx/current, state "new", and lists as list does. The set that was there becomes
#        osx/previous when it has worked, state "good"; one that has not is replaced, and the previous one stays. <layer> is
#        payload64.elf (src/p36-leopard/layer.sh prints its path), <startup file> what src/p6-firmware/bundle.py made. <boot-args>
#        is -v when not given; behind them come the "Kernel Flags" of the volume's com.apple.Boot.plist and, where neither has an rd=,
#        rd=<UUID of the volume's partition>, by which the kernel finds its root (src/p20-xnu/patches/1940-*). The set keeps all of them
#        --beside: for a disk in a machine whose own default entry, on another disk, is to stay the default. The sets are kept by
#        src/p35-startup/beside.sh, in folders of their own, two and the last that worked; src/p35-startup/live.sh puts one there from
#        this Mac while the disk's own system runs. The menu is then kboot.conf, whose
#        entries petitboot offers and never starts by itself: v1.4.2 marks an entry as a default in its parsers for grub.cfg, yaboot.conf
#        and PXE, not in the one for kboot.conf (discover/kboot-parser.c); later versions only when the file has a line default=. A
#        grub.cfg would not do: without a default of its own its first entry becomes one (discover/grub2/script.c set_fallback_default),
#        and of two disks' defaults the one found first counts (discover/device-handler.c set_default). Such a disk has no trial of a new
#        set: the sets are chosen by hand. FAT knows no capitals, and petitboot looks for KBOOT.CONF too: v1.4.2 shows each entry twice
# good   notes that the newest set has worked: the system it started is up
# list   every file on the disk that is not Apple's, with why it is there (src/p35-startup/files.py)
# The menu tries a new set once: petitboot notes "tried" in grubenv when it reads the menu, and with that note there the next
# start takes the previous set, until good is said. Both sets can be chosen by hand each time.
# It notes it ten times over: petitboot v1.12 writes to a copy in memory and gives up bringing it to the disk when udev holds the copy for half
# a second (discover/devmapper.c destroy_device), without a word to the menu; the next save_env brings it there.
# <disk> is a raw image file with a GUID partition table, not a device. Only its FAT partition is attached to be written, the part of the
# file where it lies; the volume is attached with what this Mac writes to it going to a temporary file. A disk that is cut
# short or in use is refused. Nothing needs root rights. A set is copied and compared before anything there is changed.
# Exits 0 when it is done, 1 when not, 2 on a usage error.
set -euo pipefail

PATH=/usr/bin:/bin:/usr/sbin:/sbin
here=$(cd "$(dirname "$0")" && pwd)
fail() { echo "set: $*" >&2; exit 1; }
usage() { sed -n 's/^#   \(src\/p35-startup.*\)/usage: \1/p' "$0" >&2; exit 2; }

action=${1:-} beside=''
if [ "$action" = put ] && [ "${2:-}" = --beside ]; then beside=1; shift 2; set -- put "$@"; fi
case $action:$# in put:4 | put:5 | good:2 | list:2) ;; *) usage ;; esac
[ -f "$2" ] || fail "$2 is not an image file"
disk=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
if [ "$action" = put ]; then
  for f in "$3" "$4"; do [ -s "$f" ] || fail "cannot read $f"; done
  [ "$(head -c 4 "$3" | xxd -p)" = 7f454c46 ] || fail "$3 is not the firmware layer: no ELF file"
  layer=$(cd "$(dirname "$3")" && pwd)/$(basename "$3") file=$(cd "$(dirname "$4")" && pwd)/$(basename "$4") words=${5--v}
fi
where=$(python3 -I "$here/table.py" read "$disk") || fail "$disk is not a whole startup disk"
read -r fat fats volume volumes partition <<< "$where"
users=$(lsof -t -- "$disk" 2> /dev/null | tr '\n' ' ') || true
[ -z "$users" ] || fail "$disk is in use by process $users"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p35set.XXXXXX")
node=''
detach() {      # what still reads a volume just mounted can hold it for a moment
  cd /
  [ -n "$node" ] || return 0
  for _ in 1 2 3 4 5; do
    if hdiutil detach "$node" > "$tmp/said" 2>&1; then node=''; return; fi
    sleep 2
  done
  cat "$tmp/said" >&2
  echo "set: $node, a part of $disk, cannot be detached" >&2
  return 1
}
cleanup() {
  if detach; then rm -rf "$tmp"; fi
}
trap cleanup EXIT
trap 'exit 1' INT TERM

# attach <first sector> <sectors> <more of hdiutil's words>: attaches that part of the disk; $node is what hdiutil says it is.
# One part at a time: while one is attached, macOS gives another part of the same file for reading only
attach() {
  local part=$1,$2
  shift 2
  hdiutil attach -imagekey diskimage-class=CRawDiskImage -section "$part" -nobrowse "$@" "$disk" > "$tmp/node" 2> "$tmp/said" ||
    { cat "$tmp/said" >&2; fail "a part of $disk cannot be attached"; }
  node=$(awk 'NR == 1 && $1 ~ /^\/dev\/disk[0-9]+$/ { print $1 }' "$tmp/node")
  [ -n "$node" ] || fail "hdiutil names no device: $(cat "$tmp/node")"
}
mkdir "$tmp/sets" "$tmp/volume"
if [ "$action" != good ]; then
  # writable for this Mac, so that the journal of a system that was not shut down is taken in; all of it goes to the shadow file
  attach "$volume" "$volumes" -shadow "$tmp/shadow" -nomount
  diskutil mount readOnly nobrowse -mountPoint "$tmp/volume" "$node" > "$tmp/said" 2>&1 || { cat "$tmp/said" >&2; fail "the Mac OS X volume cannot be mounted"; }
  python3 -I "$here/files.py" volume "$tmp/volume" > "$tmp/files"
fi
if [ "$action" = put ]; then
  options=$tmp/volume/Library/Preferences/SystemConfiguration/com.apple.Boot.plist
  flags=$([ ! -e "$options" ] || /usr/libexec/PlistBuddy -c 'Print :"Kernel Flags"' "$options" 2> /dev/null) || flags=''
  words="$words${flags:+ $flags}"
  [[ " $words" == *' rd='* || " $words" == *' rootdev='* ]] || words+=" rd=$partition"
  # they stand in single quotes in grub.cfg, on one line
  [[ $words != *[\'[:cntrl:]]* ]] || fail "boot-args with a quote or a control character: $words"
fi
detach
attach "$fat" "$fats" -mountpoint "$tmp/sets"
cd "$tmp/sets"

environment() {   # a block of 1024 bytes, as GRUB has it: petitboot writes only into one that is there
  local text=$'# GRUB Environment Block\n'"state=$1"$'\n' rest
  rest=$(printf '%*s' $((1024 - ${#text})) '')
  printf '%s%s' "$text" "${rest// /#}" > grubenv.new
  mv -f grubenv.new grubenv
}
entry() {         # entry <set> <title>
  local args
  args=$(cat "osx/$1/args")
  cat << EOF
menuentry "$2" --id=$1 {
  linux /osx/$1/layer.elf${args:+ '$args'}
  initrd /osx/$1/startup
}
EOF
}
menu() {
  rm -f kboot.conf
  {
    cat << 'EOF'
load_env
if [ "$state" = "new" ]; then
  set default="current"
  set state="tried"
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
  save_env state
elif [ "$state" = "tried" ]; then
  set default="previous"
else
  set default="current"
fi
EOF
    entry current "Mac OS X"
    [ ! -e osx/previous/startup ] || entry previous "Mac OS X, the set before"
  } > grub.cfg.new
  mv -f grub.cfg.new grub.cfg
}
state=$([ ! -e grubenv ] || sed -n 's/^state=//p' grubenv)

[ "$action" != put ] || [ -z "$beside" ] || action=beside
[ "$action" != good ] || [ ! -e kboot.conf ] || action=works
case $action in
  works) "$here/beside.sh" good ;;
  beside)
    id=$("$here/beside.sh" make "$layer" "$file" "$words" "$tmp/set")
    "$here/beside.sh" put "$tmp/set" "$id" ;;
  good)
    [ -e osx/current/startup ] || fail "no set on $disk"
    environment good ;;
  put)
    # a put that was cut off: what it had not finished goes, and the previous set is where it was
    [ -e osx/previous/startup ] || [ ! -e osx/old/startup ] || { rm -rf osx/previous; mv osx/old osx/previous; }
    rm -rf osx/new osx/old
    mkdir -p osx/new
    cp -X "$layer" osx/new/layer.elf
    cp -X "$file" osx/new/startup
    printf '%s\n' "$words" > osx/new/args
    sync
    cmp "$layer" osx/new/layer.elf && cmp "$file" osx/new/startup || fail "the set was not copied"
    environment tried      # until the new set is in its place the previous one starts
    if [ "$state" = good ] && [ -e osx/current/startup ]; then
      [ ! -e osx/previous ] || mv osx/previous osx/old
      mv osx/current osx/previous
    else
      rm -rf osx/current
    fi
    mv osx/new osx/current
    menu
    environment new
    rm -rf osx/old ;;
esac
if [ "$action" != list ]; then      # this Mac's own notes on the files it wrote
  find . -name '._*' -type f -delete
  rm -rf .fseventsd .Spotlight-V100 .Trashes
fi
[ "$action" = good ] || [ "$action" = works ] || python3 -I "$here/files.py" startup . > "$tmp/startup"
sync
detach
[ "$action" = good ] || [ "$action" = works ] || cat "$tmp/startup" "$tmp/files"
