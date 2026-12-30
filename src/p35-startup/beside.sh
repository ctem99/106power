#!/bin/bash
# P35: the startup sets on the startup partition of a disk whose machine starts another system by itself, src/p35-startup/set.sh put --beside. It runs
# in the partition's own folder, on this Mac for a disk in an image (set.sh) and in the Mac OS X the disk itself runs (live.sh); so it uses
# nothing but what Mac OS X 10.5.8 has.
#
#   beside.sh make <layer> <startup file> <boot-args> <folder>    on this Mac alone: a set in <folder>, which it makes; prints its id. The id, 8 digits
#                                  of a sum of all of it, goes behind the boot-args as osxset=<id>, by which a running system knows its set
#   beside.sh put <folder> <id>    <folder> has layer.elf, startup, args and sums (sha256 of the first two)
#   beside.sh good [<id>]          the system started from that set works (without <id>: the newest)
#   beside.sh list                 a line a set, in the menu's order: id, state, title
#   beside.sh args                 the boot-args of the newest set
#
# Each set has a folder osx/<id> that is never changed, and kboot.conf names those that count: the newest, the one before, and, when neither of them is
# known to work, the last that did. put writes the new folder, compares it, and only then puts the new kboot.conf in the place of the old
# one; folders no menu names go last. So a put that is cut off leaves the old sets and the old menu. A set of the older layout, osx/current,
# counts as one with the id "current".
# Exits 0; 1 when it is not done; 2 on a usage error.
set -eu

fail() { echo "beside: $*" >&2; exit 1; }
menu() { [ ! -f kboot.conf ] || sed -n "s|^[^=]*='/osx/\([A-Za-z0-9]*\)/layer.elf .*|\1|p" kboot.conf; }
state() { cat "osx/$1/state" 2> /dev/null || echo new; }
list() {
  local id
  for id in $(menu); do echo "$id $(state "$id") $(sed -n "s|^\([^=]*\)='/osx/$id/layer.elf .*|\1|p" kboot.conf)"; done
}

case ${1:-}:$# in
  make:5)
    mkdir "$5"
    cp "$2" "$5/layer.elf"
    cp "$3" "$5/startup"
    (cd "$5" && shasum -a 256 layer.elf startup > sums)
    id=$({ cat "$5/sums"; echo "$4"; } | shasum -a 256 | cut -c1-8)
    echo "$4 osxset=$id" > "$5/args"
    echo "$id" ;;
  list:1) list ;;
  args:1)
    id=$(menu | head -1)
    [ -n "$id" ] || fail "no set here"
    cat "osx/$id/args" ;;
  good:1 | good:2)
    id=${2:-$(menu | head -1)}
    [ -n "$id" ] && [ -d "osx/$id" ] || fail "no set ${id:-} here"
    [ "$(state "$id")" = good ] || { echo good > "osx/$id/state"; sync; } ;;
  put:3)
    from=$2 new=$3
    case $new in *[!0-9a-f]* | '') fail "$new is no id" ;; esac
    for f in layer.elf startup args sums; do [ -s "$from/$f" ] || fail "$from has no $f"; done
    case $(cat "$from/args") in *\'*) fail "a quote in the boot-args" ;; esac
    old=$(menu | grep -vx "$new") || true
    if ! menu | grep -qx "$new"; then
      rm -rf "osx/$new"
      mkdir -p "osx/$new"
      for f in layer.elf startup args sums; do cat "$from/$f" > "osx/$new/$f"; done
      echo new > "osx/$new/state"
      sync
      for f in layer.elf startup args sums; do cmp "$from/$f" "osx/$new/$f" || fail "$f was not copied"; done
    fi
    keep=$new works='' titles=("Mac OS X" "Mac OS X, the set before" "Mac OS X, the last that worked")
    set -- $old
    if [ $# -gt 0 ]; then
      keep="$keep $1" works=$(state "$1")
      shift
      for id in "$@"; do
        [ "$works" != good ] || break
        [ "$(state "$id")" = good ] || continue
        keep="$keep $id" works=good
      done
    fi
    n=0
    for id in $keep; do
      echo "${titles[$n]}='/osx/$id/layer.elf initrd=/osx/$id/startup $(cat "osx/$id/args")'"
      n=$((n + 1))
    done > kboot.conf.new
    sync
    mv -f kboot.conf.new kboot.conf
    sync
    rm -f grub.cfg grubenv
    for d in osx/*; do
      case " $keep " in *" ${d#osx/} "*) ;; *) rm -rf "$d" ;; esac
    done
    sync
    list ;;
  *) sed -n 's/^#   \(beside.sh.*\)/usage: \1/p' "$0" >&2; exit 2 ;;
esac
