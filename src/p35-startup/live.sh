#!/bin/bash
# P35: puts a startup set on the startup partition of a disk while the Mac OS X on that disk runs, over ssh from this Mac: the layer, the kernel with
# its drivers, and the boot-args of the next start. The disk is one with a menu beside another system's (set.sh put --beside); beside.sh, which it
# sends along, keeps the newest two sets and the last that worked, each with an entry of its own.
#
#   src/p35-startup/live.sh put <address>[:<port>] <layer> <startup file> [<boot-args>]
#   src/p35-startup/live.sh list <address>[:<port>]
#   src/p35-startup/live.sh good <address>[:<port>]       the set the running system was started from works
#
# <boot-args>  without them those of the newest set on the disk. rd= and ipr_write=, by which the system finds its root and may write to it, are
#              taken over from there when the new ones lack them
# put notes first that the set the running system was started from works, by osxset= in its boot-args; one started from this Mac's files
# (src/p7-first/first.sh --root) says nothing about the sets on the disk. The set goes to the disk's volume first and is compared there; then the
# partition, the first of the disk the root is on and only when it has a kboot.conf, is mounted, the set put there, and the partition mounted
# anew and compared with this Mac's files. A put that is cut off leaves the old sets and the old menu.
# The login is that of the project's guests, work/p2-guests/ssh; P35_SSH=<config> names another, with password beside it. The address goes
# into no file.
# Exits 0 when it is done, 1 when not, 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
fail() { echo "live: $*" >&2; exit 1; }
case ${1:-}:$# in put:4 | put:5 | list:2 | good:2) ;; *) sed -n 's/^#   \(src\/p35-startup[^ ]* [^ ]* [^ ]*.*\)/usage: \1/p' "$0" >&2; exit 2 ;; esac
action=$1 address=${2%%:*} port=22
[ "$2" = "$address" ] || port=${2##*:}
config=${P35_SSH:-$main/work/p2-guests/ssh/config}
[ -r "$config" ] && [ -r "$(dirname "$config")/password" ] || fail "no login: $config"
if [ "$action" = put ]; then
  for f in "$3" "$4"; do [ -s "$f" ] || fail "cannot read $f"; done
  [ "$(head -c 4 "$3" | xxd -p)" = 7f454c46 ] || fail "$3 is not the firmware layer: no ELF file"
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p35live.XXXXXX")
far=/private/var/tmp/osxset.$$ sent=''
guest() { ssh -F "$config" -o HostName="$address" -p "$port" -o ConnectTimeout=20 -o ServerAliveInterval=15 leopard "$@"; }
# Only what was sent goes, each file by its name: nothing is ever removed with all that is in it, since a partition could be mounted there
cleanup() {
  [ -z "$sent" ] || guest "cd $far && rm -f beside.sh there.sh set/layer.elf set/startup set/args set/sums && { [ ! -d set ] || rmdir set; } && cd / && rmdir $far" < /dev/null || true
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

# What runs there as root: with the partition mounted, beside.sh in it. A partition that was mounted already is left alone
cat > "$tmp/there.sh" << 'EOF'
set -eu
far=$1 how=$2
shift 2
disk=$(/sbin/mount | sed -n 's|^\(/dev/disk[0-9]*\)s[0-9]* on / .*|\1|p')
if [ -z "$disk" ]; then     # "root_device on /", as a system says that was started with the root read-only
  disk=/dev/$(/usr/sbin/diskutil info / | sed -n 's|^ *Part Of Whole: *||p')
fi
[ -b "${disk}s1" ] || { echo "live: the root is on no disk with a startup partition" >&2; exit 1; }
! /sbin/mount | grep -q "^${disk}s1 " || { echo "live: ${disk}s1 is mounted already" >&2; exit 1; }
fat=/private/var/run/osxset          # root's own, apart from what was sent
[ -d $fat ] || mkdir -m 700 $fat
! /sbin/mount | grep -q " on $fat " || { echo "live: something is mounted on $fat" >&2; exit 1; }
/sbin/mount_msdos -u 0 -g 0 -m 700 -o "$how,nobrowse" "${disk}s1" $fat
away() {                    # Spotlight and the like look into a volume just mounted and hold it for a moment
  rc=$?
  cd /
  sync
  for n in 1 2 3 4 5 6 7 8 9 10; do
    ! /sbin/umount $fat 2> /dev/null || { rmdir $fat; exit $rc; }
    sleep 1
  done
  /sbin/umount -f $fat && rmdir $fat && exit $rc
  echo "live: ${disk}s1 stays mounted" >&2
  exit 1
}
trap away EXIT
cd $fat
[ -f kboot.conf ] || { echo "live: ${disk}s1 has no kboot.conf" >&2; exit 1; }
"$@"
EOF
there() {   # there rdonly|rw <command ...>
  { cat "$(dirname "$config")/password"; echo; } | guest "sudo -k; sudo -S -p '' /bin/bash $far/there.sh $far $*" 2> "$tmp/said" ||
    { cat "$tmp/said" >&2; return 1; }
}
mkdir "$tmp/new"
cp "$here/beside.sh" "$tmp/there.sh" "$tmp/new/"
sent=1
COPYFILE_DISABLE=1 tar -C "$tmp/new" -cf - . | guest "mkdir -m 700 $far && tar -C $far -xf -" || fail "$2 takes no files over ssh"

running=$(guest 'sysctl -n kern.bootargs' < /dev/null | tr ' ' '\n' | sed -n 's/^osxset=//p')
case $action in
  list) there rdonly "$far/beside.sh list" ;;
  good)
    [ -n "$running" ] || fail "the running system was not started from a set on its disk"
    there rw "$far/beside.sh good $running" ;;
  put)
    old=$(there rdonly "$far/beside.sh args") || fail "the disk has no set to go by"
    words=${5-}
    [ $# -eq 5 ] || words=$(tr ' ' '\n' <<< "$old" | grep -v '^osxset=' | tr '\n' ' ' | sed 's/ *$//')
    for name in rd ipr_write; do
      [[ " $words" == *" $name="* ]] || words+=$(tr ' ' '\n' <<< "$old" | sed -n "s/^$name=/ $name=/p")
    done
    [[ $words != *[\'[:cntrl:]]* ]] || fail "boot-args with a quote or a control character"
    id=$("$here/beside.sh" make "$3" "$4" "$words" "$tmp/set")
    COPYFILE_DISABLE=1 tar -C "$tmp/set" -cf - . | guest "mkdir $far/set && tar -C $far/set -xf -"
    for f in layer.elf startup args sums; do guest "cmp - $far/set/$f" < "$tmp/set/$f" || fail "$f did not come over whole"; done
    [ -z "$running" ] || there rw "$far/beside.sh good $running" || echo "live: the set the system was started from is no longer on the disk" >&2
    there rw "$far/beside.sh put $far/set $id"
    # mounted anew: what is compared now was read from the disk
    for f in layer.elf startup args sums; do
      there rdonly "cmp $far/set/$f osx/$id/$f" || fail "THE SET ON THE DISK IS NOT THE ONE SENT: $f"
    done
    there rdonly "grep -q /osx/$id/layer.elf kboot.conf" || fail "the menu does not name the new set"
    echo "live: set $id is on the disk and compared; its entry is \"Mac OS X\"" ;;
esac
