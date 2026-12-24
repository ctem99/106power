#!/bin/bash
# P6: makes work/p6-root/root.img, the root volume that goes beside the kernel as a memory disk (rd=md0 -s): one HFS+
# volume, no partition map, with what src/p6-root/files.txt lists, taken from the PowerDarwin guest.
#   usage: mkroot.sh [--commands | --vectors | --remap | --dcbz | --state | --shell | --network]
#   guest     src/p2-guests/run.sh --machine mac99, an overlay on work/p2-guests/powerdarwin-9L30-1.qcow2 and as second
#             disk one on a blank raw image of SIZE bytes; the work is done over ssh, so that HFS+, owners and modes are
#             the guest's own
#   fill      newfs_hfs (4096-byte blocks, no journal) on the whole disk, then pax copies the listed paths, owners and
#             modes kept. In the guest each copy is compared with its original (type, mode, owner, group; a file's size,
#             time and cksum; a link's target), the volume holds the list and nothing beside it, every library a listed program
#             or library names is there, and fsck_hfs finds nothing
#   size      SIZE is 48 MiB: qemu's powernv machine takes at most 128 MiB as -initrd (hw/ppc/pnv.c INITRD_MAX_SIZE),
#             and a kernel with its drivers needs 8 of them
#   file      the overlay becomes the raw image, read-only, when the guest ended by its own power-off and the volume's header
#             says it was unmounted; its sha256 is printed. An image made again has another one (times)
# --commands makes work/p6-root/root-commands.img from root.img: the same volume with commands/ beside this script added, so
# that the single-user shell runs a list of commands at its start and prints them with their answers (tests/p6/md0_prompt.sh):
#   /private/var/root/.profile    commands/profile.sh, which the login shell reads after /etc/profile
#   /private/var/root/commands    commands/list.txt, a command a line; no answer is on the volume
#   /usr/local/bin/               the programs commands/*.c, compiled in the guest by its gcc
#   /bin/sleep                    the guest's, with which .profile waits
# --vectors makes work/p6-root/root-vectors.img in the same way, with the list and the programs of vectors/ (and commands/'s
# profile.sh): what interrupts in ways of its own on a POWER8, first of all a program that compares denormalized numbers.
# --remap makes work/p6-root/root-remap.img so, with those of remap/: a program that looks for old contents behind addresses mapped
# again (tests/p6/xnu_strict.sh).
# --dcbz makes work/p6-root/root-dcbz.img so, with those of dcbz/: what a program's 32-byte dcbz clears (tests/p6/dcbz_programs.sh).
# --state makes work/p6-root/root-state.img so, with those of state/: what a program finds of its registers (tests/p6/thread_state.sh).
# --shell makes work/p6-root/root-shell.img so, with those of shell/: commands/'s and cksum, for commands typed at the prompt
# (tests/p20/shell64.sh).
# --network makes work/p6-root/root-network.img so, with those of network/: an interface's name and address, and files over TCP
# (tests/p20/network64.sh).
# A program whose name ends in 64 is compiled for ppc64, any other for ppc. A first line "/* gcc: ... */" has
# further arguments for the compiler.
# In the guest root.img's own files are compared before and after; the volume holds these and nothing more, every library the
# new programs name is there, and fsck_hfs finds nothing.
# The record is runs/P6/mkroot/<UTC time>/: run.sh's, with listing.txt (what is in the volume) and fill.txt (what the guest
# said); with one of these options listing-added.txt too. An image that is there already is not made again: move it away first.
# Needs: what run.sh and src/p2-guests/screentext.py need; the guest (src/p2-guests/powerdarwin.sh). About 3 minutes.
# Exits 0 when the image is made; 1 when a step fails, whose record tells where; 2 on a usage error.
set -euo pipefail

SIZE=$((48 * 1024 * 1024))
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
guests=$here/../p2-guests
base=$main/work/p2-guests/powerdarwin-9L30-1.qcow2
config=$main/work/p2-guests/ssh/powerdarwin.config
first=$main/work/p6-root/root.img
out=$first
commands=
added=(/bin/sleep /private/var/root/.profile /private/var/root/commands /usr/local /usr/local/bin)
qemu_img=$main/work/p16-qemu/$(uname -m)/install/bin/qemu-img

die() { echo "mkroot: $*" >&2; exit 1; }
case $#,${1:-} in
  0,) ;;
  1,--commands) commands=$here/commands out=$main/work/p6-root/root-commands.img ;;
  1,--vectors) commands=$here/vectors out=$main/work/p6-root/root-vectors.img ;;
  1,--remap) commands=$here/remap out=$main/work/p6-root/root-remap.img ;;
  1,--dcbz) commands=$here/dcbz out=$main/work/p6-root/root-dcbz.img ;;
  1,--state) commands=$here/state out=$main/work/p6-root/root-state.img ;;
  1,--shell) commands=$here/shell out=$main/work/p6-root/root-shell.img ;;
  1,--network) commands=$here/network out=$main/work/p6-root/root-network.img ;;
  *) echo "usage: $0 [--commands | --vectors | --remap | --dcbz | --state | --shell | --network]" >&2; exit 2 ;;
esac
[ ! -e "$out" ] || die "$out is there already"
for f in "$base" "$config"; do [ -r "$f" ] || die "cannot read $f (src/p2-guests/powerdarwin.sh makes it)"; done
[ -z "$commands" ] || [ -r "$first" ] || die "cannot read $first (mkroot.sh alone makes it)"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6-mkroot.XXXXXX")
runner='' new='' made='' run=''
# run.sh ends its guest and finishes its record on SIGTERM; its record goes to this part's folder
cleanup() {
  [ -z "$runner" ] || { kill "$runner" 2>/dev/null; wait "$runner"; } || true
  if [ -n "$made" ] && [ -d "$made" ]; then
    # shellcheck disable=SC2046  # the overlays' names have no blanks
    rm -f $(sed -n 's/.* overlay //p' "$made/disks.txt")
    mkdir -p "$(dirname "$run")"
    mv -n "$made" "$run"
    rmdir "$(dirname "$made")" 2>/dev/null || true
    echo "record: $run"
  fi
  rm -rf "$tmp"
  rm -f $new
}
trap cleanup EXIT
trap 'exit 1' INT TERM

grep '^/' "$here/files.txt" > "$tmp/files"
if [ -n "$commands" ]; then
  second=$first
  for f in "$commands"/*.c; do added+=("/usr/local/bin/$(basename "$f" .c)"); done
else
  second=$tmp/blank.raw
  "$qemu_img" create -q -f raw "$second" $SIZE
fi

"$guests/run.sh" --machine mac99 --secs 86400 --keep --disk "$base" --disk "$second" p6-mkroot -- \
  -icount shift=auto -prom-env boot-args=-v > "$tmp/out" &
runner=$!
until made=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$made" ] && grep -qs 'steps finished' "$made/logs/run.trace.txt"; do
  kill -0 $runner 2>/dev/null || die "the guest did not start"
  sleep 1
done
run=$main/runs/P6/mkroot/$(basename "$made")
port=$(sed -n 's/^ssh 127\.0\.0\.1://p' "$made/machine.txt")
guest() { ssh -F "$config" -p "$port" powerdarwin "$@"; }
python3 -I "$guests/console.py" "$made" wait '^login:' > "$made/screen.txt"
# sshd starts beside getty, so the first login may come too early
for _ in 1 2 3 4 5 6; do guest true < /dev/null 2>/dev/null && break; sleep 10; done

cat > "$tmp/fill.sh" <<'END'
set -e
vol=/tmp/p6root
die() { echo "fill: $*"; exit 1; }
# the disk that is not the root's, and has no partitions
root=$(mount | sed -n 's,^/dev/\(disk[0-9]*\)s[0-9]* on / .*,\1,p')
case $root in disk0) disk=disk1 ;; disk1) disk=disk0 ;; *) die "the root is on '$root'" ;; esac
[ -e /dev/$disk ] || die "no second disk"
[ ! -e /dev/${disk}s1 ] || die "/dev/$disk has partitions"
sed 's,^/,./,' /tmp/files > /tmp/paths
mkdir $vol
if [ -d /tmp/commands ]; then
  # the guest mounts a volume it finds at its start by itself
  at=$(mount | sed -n "s,^/dev/$disk on \\(.*\\) (.*,\\1,p")
  [ -z "$at" ] || umount "$at"
  mount_hfs /dev/$disk $vol
  # and leaves this folder on it
  rm -rf $vol/.Trashes
else
  newfs_hfs -b 4096 -v root /dev/r$disk
  mount_hfs /dev/$disk $vol
  cd /
  pax -rw -d -pe $vol < /tmp/paths
fi

# The same questions to the original and to the copy; a folder's size and time, and a link's time, are its own
facts() {
  cd "$1"
  while read p; do
    if [ -L "$p" ]; then stat -f '%N %Sp %u %g -> %Y' "$p"
    elif [ -d "$p" ]; then stat -f '%N %Sp %u %g' "$p"
    elif [ -f "$p" ]; then echo "$(stat -f '%N %Sp %u %g %z bytes, time %m' "$p"), cksum $(cksum < "$p")"
    else echo "$p is not there"; fi
  done < /tmp/paths
}
if [ -d /tmp/commands ]; then
  (facts $vol) > /tmp/original
  cd /tmp/commands
  mkdir -m 755 $vol/usr/local $vol/usr/local/bin
  for c in *.c; do
    case $c in *64.c) width="-m64 -static-libgcc" ;; *) width=-m32 ;; esac
    gcc -O2 -Wall -Werror $width -o ${c%.c} $c $(sed -n '1s,^/\* gcc: \(.*\) \*/$,\1,p' $c)
    cp ${c%.c} $vol/usr/local/bin/
  done
  cp /bin/sleep $vol/bin/
  cp profile.sh $vol/private/var/root/.profile
  cp list.txt $vol/private/var/root/commands
  chown -R root:wheel $vol/usr/local $vol/bin/sleep $vol/private/var/root/.profile $vol/private/var/root/commands
  chmod 555 $vol/usr/local/bin/* $vol/bin/sleep
  chmod 444 $vol/private/var/root/.profile $vol/private/var/root/commands
  (facts $vol) > /tmp/listing
  sed 's,^/,./,' /tmp/added > /tmp/paths
  (facts $vol) > /tmp/listing-added
else
  (facts /) > /tmp/original
  (facts $vol) > /tmp/listing
fi
! grep ' is not there$' /tmp/original || die "not in the guest"
cd $vol
find . > /tmp/inside
# otool prints the file's name, then a line per library
while read p; do
  [ -f "$p" ] && [ ! -L "$p" ] || continue
  otool -arch ppc -L "$p" 2>/dev/null | sed -n 's/^	\(\/.*\) (compat.*/\1/p'
done < /tmp/paths | sort -u > /tmp/libraries
[ -s /tmp/libraries ] || die "otool names no library"
while read l; do [ -f "$vol$l" ] || die "$l is needed and not listed"; done < /tmp/libraries
df -k $vol
cd /
umount $vol
fsck_hfs -n /dev/r$disk
END
guest 'cat > /tmp/files' < "$tmp/files"
guest 'cat > /tmp/fill.sh' < "$tmp/fill.sh"
if [ -n "$commands" ]; then
  printf '%s\n' "${added[@]}" > "$tmp/added"
  guest 'cat > /tmp/added' < "$tmp/added"
  guest 'mkdir /tmp/commands'
  for f in "$here/commands/profile.sh" "$commands"/list.txt "$commands"/*.c; do guest "cat > /tmp/commands/$(basename "$f")" < "$f"; done
  cat "$tmp/added" >> "$tmp/files"
fi
guest 'sh /tmp/fill.sh 2>&1' < /dev/null > "$made/fill.txt" || { tail -5 "$made/fill.txt" >&2; die "the volume was not filled"; }
# PowerDarwin has no cmp or diff
guest 'cat /tmp/listing' < /dev/null > "$made/listing.txt"
guest 'cat /tmp/original' < /dev/null | diff - "$made/listing.txt" >&2 || die "a file differs from its original"
if [ -n "$commands" ]; then
  guest 'cat /tmp/listing-added' < /dev/null > "$made/listing-added.txt"
  ! grep ' is not there$' "$made/listing-added.txt" >&2 || die "not on the volume"
fi
guest 'cat /tmp/inside' < /dev/null | sed 's,^\.$,./,; s,^\.,,' | LC_ALL=C sort > "$tmp/inside"
LC_ALL=C sort "$tmp/files" | diff - "$tmp/inside" >&2 || die "the volume holds something else than the list"
sed -n '/^Filesystem/,$p' "$made/fill.txt"
guest 'shutdown -h now' < /dev/null > /dev/null || true  # ssh may be cut off by it

rc=0
wait $runner || rc=$?
runner=
[ $rc -eq 0 ] && grep -q '\] qemu exited by itself, rc=0$' "$made/trace.txt" || die "the guest did not end by itself"

mkdir -p "$(dirname "$out")"
new=$(dirname "$out")/.root.img.making-$$
"$qemu_img" convert -O raw "$(sed -n '2s/.* overlay //p' "$made/disks.txt")" "$new"
# The volume's header, 1024 bytes into it: "H+", the attributes at 4 with kHFSVolumeUnmountedBit (8), without
# kHFSBootVolumeInconsistentBit (11), kHFSVolumeInconsistentBit (14) and kHFSVolumeJournaledBit (13)
# (xnu-1228.15.4 bsd/hfs/hfs_format.h)
python3 -I - "$new" $SIZE <<'END' || die "the volume is not whole"
import os, struct, sys
with open(sys.argv[1], "rb") as f:
    f.seek(1024)
    sig, _, attributes = struct.unpack(">2sHI", f.read(8))
sys.exit(not (sig == b"H+" and attributes & 1 << 8 and not attributes & (1 << 11 | 1 << 13 | 1 << 14)
              and os.path.getsize(sys.argv[1]) == int(sys.argv[2])))
END
chmod 444 "$new"
mv -n "$new" "$out"
[ ! -e "$new" ] || die "$out has appeared meanwhile"
echo "$out sha256 $(openssl dgst -sha256 -r "$out" | cut -d' ' -f1)"
