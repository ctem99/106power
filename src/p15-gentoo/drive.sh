#!/bin/bash
# P15: the whole install from this Mac with one command. Makes the payload (the scripts of this folder, a git bundle of the
# repository, the SSH key) and serves it to the machine; powers the machine on and works its console; starts the install ISO's
# live system from petitboot's shell over the internet network, without a USB stick; shows the disk 00-disk.sh selects and
# stops once for the yes to it, given with --yes when started again; then runs 00-disk.sh to 04-desktop.sh, restarts into the new
# install's kernel of 64 KB pages, runs 05-record.sh there over SSH and brings its runs/P15/ back. Stops at the first step
# without its DONE line. The steps run on the machine by themselves (step.sh), so a lost line or an end of this command does not
# stop them; started again, it goes on from where the machine is.
# Usage: drive.sh [options]
#   --yes <code>             the yes to the disk shown, as the stop for it prints it
#   --restart                powers a running machine off and on first
#   --until <step>           stops after this step (00-disk, 01-stage3, 02-base, 03-kernel or 04-desktop)
#   --env <NAME=VALUE>       set for the steps; may be given again
#   --console <command>      a command whose input and output is the machine's console; the machine's power is then not touched.
#                            Without it: tools/s822-access/ipmi, the service processor's console
#   --serve <address[:port]> this Mac's address as the machine sees it (without it: the one on the default route, a free port)
#   --machine <address[:port]> the new install's SSH address (without it: the one its login prompt names)
#   --key <file>             the SSH private key for the new install's root, <file>.pub beside it (without it: one made for this)
#   --iso <file>             the install ISO
#   --runs <folder>          where the logs come (without it: runs/P15 of the main checkout)
#   --limit <seconds>        how long the console may say nothing (3600)
# The console's record is kept in that folder as console.<UTC time>.log.
# Exit: 0 done, 1 failed, 2 usage, 4 stopped for the yes to the disk.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
usage() { sed -n '/^# Usage/,/^# The console/{/^# The console/d;s/^# \{0,1\}//;p;}' "$0" >&2; exit 2; }

ipmi=$here/../../tools/s822-access/ipmi
iso=/Volumes/osport/resources/os/install/linux/gentoo-install-minimal-2026/install-powerpc-minimal-20261022T034554Z.iso
work=$main/work/p15
runs=$main/runs/P15
console='' serve='' key='' yes='' again=("$here/drive.sh") pass=()
while [ $# -gt 0 ]; do
  case $1 in
    --restart) pass+=("$1"); shift; continue ;;
    --yes|--until|--env|--console|--serve|--machine|--key|--iso|--runs|--limit) [ $# -ge 2 ] || usage ;;
    *) usage ;;
  esac
  case $1 in
    --yes) yes=$2 ;;
    --console) console=$2 ;;
    --serve) serve=$2 ;;
    --key) key=$2 ;;
    --iso) iso=$2 ;;
    --runs) runs=$2 ;;
    *) pass+=("$1" "$2") ;;
  esac
  [ "$1" = --yes ] || again+=("$1" "$2")
  shift 2
done

if [ -n "$console" ]; then
  ipmi=
else
  console="$(printf %q "$ipmi") sol activate usesolkeepalive"
fi
if [ -z "$serve" ]; then
  port=$(route -n get default | awk '$1 == "interface:" {print $2}')
  serve=$(ipconfig getifaddr "$port") || { echo "no address on $port, the default route"; exit 1; }
fi

umask 077
mkdir -p "$work" "$runs"
if [ -z "$key" ]; then
  key=$work/key
  [ -s "$key" ] || ssh-keygen -q -t ed25519 -N '' -C p15 -f "$key"
fi

# The live system's kernel and initrd, made once for each ISO: image.squashfs as a cpio archive before the ISO's initramfs.
live=$work/$(basename "$iso" .iso)
if [ ! -s "$live/initrd" ]; then
  mkdir -p "$live"
  bsdtar -xOf "$iso" boot/ppc64 > "$live/kernel"
  { bsdtar --format newc --include image.squashfs -cf - @"$iso"; bsdtar -xOf "$iso" boot/ppc64.igz; } > "$live/initrd.part"
  mv "$live/initrd.part" "$live/initrd"
fi

time=$(date -u +%Y%m%dT%H%M%SZ)
www=$(mktemp -d "$work/www.XXXXXX")
record=$work/console.$time.log
end() {
  rm -rf "$www"
  [ -s "$record" ] || { rm -f "$record"; return 0; }
  if [ -n "$ipmi" ] && ! "$ipmi" --not-in "$record"; then
    rm -f "$record"
    echo "the console's record held the service processor's password and is not kept"
    return 0
  fi
  mv "$record" "$runs/" && echo "console record: $runs/$(basename "$record")"
}
trap end EXIT
sum() { shasum -a 256 "$1" | cut -d' ' -f1; }

mkdir -p "$www/make/p15/src" "$www/serve"
git -C "$main" bundle create -q "$www/make/p15/106power.bundle" --all
cp -R "$here" "$www/make/p15/src/p15-gentoo"
cp "$key.pub" "$www/make/p15/authorized_keys"
COPYFILE_DISABLE=1 tar cf "$www/serve/p15.tar" -C "$www/make" p15
ln "$live/kernel" "$live/initrd" "$www/serve/"
{ echo "kernel_sum=$(sum "$live/kernel") initrd_sum=$(sum "$live/initrd")"; cat "$here/petitboot.sh"; } > "$www/serve/petitboot.sh"

python3 -I "$here/drive.py" --console "$console" --ipmi "$ipmi" --serve "$serve" --key "$key" --yes "$yes" --runs "$runs" \
  --www "$www/serve" --sum "$(sum "$www/serve/p15.tar")" --record "$record" --again "$(printf " %q" "${again[@]}" | cut -c2-)" ${pass[@]+"${pass[@]}"}
