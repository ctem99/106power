#!/bin/bash
# P7: the rehearsal of first.sh on this Mac: the same command against bench.py, a powernv8 of QEMU behind a service processor that the
# same ipmitool switches and whose console it carries. Its firmware starts petitboot's own Linux (op-build v2.7); it has a network card in
# QEMU's own network, where this Mac is 10.0.2.2, and no disk.
# Usage: src/p7-first/rehearse.sh [-e] [-t <port>] [-c <script>] [-s [-f <folder>] [-d <disk> [-k]]] [-p <processors>] [-m <memory>] [-q "<QEMU arguments>"] [-b "<options of bench.py>"] [-- <option of first.sh> ...]
#   -s  a machine laid out as an S822: four chips with five cores, a switch with the SAS adapter and a card of four network ports, a
#       Radeon R7 430, a switch with an xHCI and two empty ports, a display behind a bridge to PCI. The disk at SCSI 0:2:2 has a menu whose
#       default entry petitboot starts by itself when nothing stops it. It and four others, 0:2:0, 0:2:1, 0:2:3 and 0:2:4, are compared at the
#       end: nothing may have been written to them. Needs a QEMU with ati-r7-430, ibm-ipr and the option
#       dual-chip-modules (src/p16-qemu/patches/r7430, ipr, dual-chip-modules); without the last the chips are numbered 0 to 3. The network card
#       is the bcm5719 where the QEMU has it (patches/bcm5719), else an e1000e; the cable is in its fourth port, as on the machine;
#       the xHCI is the tusb73x0 with a receiver of a keyboard and a mouse where the QEMU has them (patches/tusb73x0, usb-receiver)
#   -d  with -s: a startup disk of src/p35-startup as the volume 0:2:5 (REHEARSE_OWN: another number). What is written to it is thrown away
#   -f  with -s: a folder made by first.sh --files, which the Linux on 0:2:2 then has as /root/first
#   -k  what is written to the disk of -d is kept in it, from one start to the next (a qcow2 overlay, say)
#   -t <port>  this port of this Mac is ssh of the machine's address, for first.sh --put 127.0.0.1:<port>
#   -c <script>  in place of the one start: this script, which calls first.sh as "$FIRST" <name> <option> ..., each with a record <name> of its own
#   -e  the system that stays is shut down by first.sh --end, with a record of its own in end/
#   -p  QEMU's -smp (10,sockets=1,cores=10,threads=1)     -m  its -m (8G)
#   REHEARSE_LID=<file>    another skiboot         REHEARSE_IMAGE=<file>  another petitboot
#   REHEARSE_QEMU=<file>   another QEMU than the project's fork
# The record is first.sh's, with bench/ beside: bench.txt (what the service processor was asked) and qemu.txt.
# Exits as first.sh does.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
smp=10,sockets=1,cores=10,threads=1 memory=8G more=() options=() like='' folder='' own='' down='' kept=,snapshot=on ssh='' script=''
while getopts eskc:t:f:d:p:m:q:b: o; do
  case $o in
    d) own=$OPTARG ;;
    e) down=1 ;;
    k) kept='' ;;
    c) script=$OPTARG ;;
    t) ssh=",hostfwd=tcp:127.0.0.1:$OPTARG-:22" ;;
    f) folder=$OPTARG ;;
    s) like=1 smp=20,sockets=4,cores=5,threads=1 ;;
    p) smp=$OPTARG ;;
    m) memory=$OPTARG ;;
    q) read -ra more <<< "$OPTARG" ;;
    b) read -ra options <<< "$OPTARG" ;;
    *) sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2 ;;
  esac
done
shift $((OPTIND - 1))
[ "${1:-}" != -- ] || shift
case $(uname -m) in
  arm64) brew=/opt/homebrew ;;
  x86_64) brew=/usr/local ;;
  *) echo "rehearse: no host build for $(uname -m)" >&2; exit 2 ;;
esac
qemu=${REHEARSE_QEMU:-$main/work/p16-qemu/$(uname -m)/install/bin/qemu-system-ppc64}
lid=${REHEARSE_LID:-$brew/share/qemu/skiboot.lid}
image=${REHEARSE_IMAGE:-/Volumes/osport/resources/tools/ibmpower/op-build-releases/v2.7/zImage.epapr}
for f in "$qemu" "$lid" "$image"; do [ -s "$f" ] || { echo "rehearse: cannot read $f" >&2; exit 2; }; done

python=$main/work/p7/venv/bin/python
if [ ! -x "$python" ] || ! "$python" -c 'import pyghmi' 2> /dev/null; then
  python3 -m venv "$main/work/p7/venv"
  "$main/work/p7/venv/bin/pip" install -q pyghmi==1.6.20
fi

record=$main/runs/P7/first/$(date -u +%Y%m%dT%H%M%SZ)-qemu
port=$(python3 -I -c 'import socket; s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p7bench.XXXXXX")        # short: a unix socket path has at most 104 bytes on macOS
bench=''
end() {
  if [ -n "$bench" ]; then kill "$bench" 2> /dev/null || true; wait "$bench" 2> /dev/null || true; fi
  mkdir -p "$record/bench"
  cp "$tmp"/bench/*.txt "$record/bench/" 2> /dev/null || true
  rm -rf "$tmp"
}
trap end EXIT
trap 'exit 1' INT TERM
machine=powernv8
if [ -n "$like" ]; then
  "$qemu" -M powernv8,help | grep -q dual-chip-modules && machine+=,dual-chip-modules=on || echo 'rehearse: this QEMU numbers the chips 0 to 3' >&2
fi
cards=(-device e1000e,netdev=lan,bus=pcie.1,addr=0 -netdev "user,id=lan$ssh")
if [ -n "$like" ]; then
  mkdir "$tmp/files"
  ln "$image" "$tmp/files/other-system" 2> /dev/null || cp "$image" "$tmp/files/other-system"
  printf 'set default=0\nset timeout=1\nmenuentry "Another system" {\n  linux /other-system console=hvc0 another=system\n}\n' > "$tmp/files/grub.cfg"
  if [ -n "$folder" ]; then mkdir "$tmp/files/root"; cp -R "$folder" "$tmp/files/root/first"; fi
  "$brew/opt/e2fsprogs/sbin/mke2fs" -q -t ext4 -L OTHER -E root_owner=0:0 -d "$tmp/files" "$tmp/disk2.img" 256m
  drives=() volumes=''
  for n in 0 1 2 3 4; do       # without a gap: the adapter's volumes are numbered in their order
    [ -z "$own" ] || [ $n != "${REHEARSE_OWN:-5}" ] || continue
    [ $n = 2 ] || python3 -I -c 'import sys; open(sys.argv[1], "wb").write(sys.argv[2].encode() * (4 << 20))' "$tmp/disk$n.img" "AIX disk $n     "
    drives+=(-drive "file=$tmp/disk$n.img,format=raw,if=none,id=volume$n") volumes+=,drive$n=volume$n
  done
  if [ -n "$own" ]; then
    n=${REHEARSE_OWN:-5}
    format=raw; [[ $own != *.qcow2 ]] || format=qcow2
    drives+=(-drive "file=$own,format=$format,if=none,id=volume$n$kept") volumes+=,drive$n=volume$n
  fi
  disks() { shasum -a 256 "$tmp"/disk?.img; }
  before=$(disks)
  rom=/Volumes/osport/resources/dumps/amd/HP-R7-430_275792.rom
  net=e1000e
  ! "$qemu" -device help 2> /dev/null | grep -q '"bcm5719"' || net=bcm5719
  xhci=qemu-xhci keys=usb-kbd
  ! "$qemu" -device help 2> /dev/null | grep -q '"tusb73x0-xhci"' || xhci=tusb73x0-xhci
  ! "$qemu" -device help 2> /dev/null | grep -q '"usb-receiver"' || keys=usb-receiver
  cards=(-device x3130-upstream,id=a,bus=pcie.1,addr=0
    -device xio3130-downstream,id=a1,bus=a,addr=1,chassis=11,slot=11
    -device xio3130-downstream,id=a8,bus=a,addr=8,chassis=12,slot=12 "${drives[@]}" -device "ibm-ipr,bus=a8,addr=0$volumes"
    -device xio3130-downstream,id=a9,bus=a,addr=9,chassis=13,slot=13
    -device "$net,bus=a9,addr=0.0,multifunction=on" -device "$net,bus=a9,addr=0.1" -device "$net,bus=a9,addr=0.2"
    -device "$net,bus=a9,addr=0.3,netdev=lan" -netdev "user,id=lan$ssh"
    -device "ati-r7-430,romfile=$rom,bus=pcie.3,addr=0"
    -device x3130-upstream,id=b,bus=pcie.4,addr=0
    -device xio3130-downstream,id=b1,bus=b,addr=1,chassis=21,slot=21 -device "$xhci,id=usb,bus=b1,addr=0" -device "$keys,bus=usb.0"
    -device xio3130-downstream,id=b9,bus=b,addr=9,chassis=22,slot=22 -device xio3130-downstream,id=b11,bus=b,addr=0x11,chassis=23,slot=23
    -device pcie-pci-bridge,id=c,bus=pcie.6,addr=0 -device cirrus-vga,bus=c,addr=1)
fi
printf '#!/bin/sh\nexec ipmitool -I lanplus -C 3 -H 127.0.0.1 -p %s -U bench -P bench "$@"\n' "$port" > "$tmp/ipmi"
chmod +x "$tmp/ipmi"
"$python" "$here/bench.py" --port "$port" ${options[@]+"${options[@]}"} "$tmp/bench" -- "$qemu" -M "$machine" -m "$memory" -smp "$smp" \
  -bios "$lid" -kernel "$image" -append 'console=tty0 console=hvc0 quiet nowatchdog' -vga none -display none -net none -monitor none \
  "${cards[@]}" ${more[@]+"${more[@]}"} 2> "$tmp/python.txt" &
bench=$!
until [ -e "$tmp/bench/ready" ]; do
  kill -0 "$bench" 2> /dev/null || { cat "$tmp/python.txt" >&2; exit 1; }
  sleep 0.2
done
rc=0
if [ -n "$script" ]; then
  printf '#!/bin/bash\nname=$1; shift\nexec %q --ipmi %q --serve 10.0.2.2 --slow 10 --record %q/"$name" "$@"\n' "$here/first.sh" "$tmp/ipmi" "$record" > "$tmp/first"
  chmod +x "$tmp/first"
  FIRST=$tmp/first "$script" || rc=$?
else
  "$here/first.sh" --ipmi "$tmp/ipmi" --serve 10.0.2.2 --slow 10 --record "$record" "$@" || rc=$?
fi
if [ -n "$down" ]; then "$here/first.sh" --ipmi "$tmp/ipmi" --serve 10.0.2.2 --slow 10 --record "$record/end" --end || rc=$?; fi
if [ -n "$like" ]; then
  if [ "$(disks)" = "$before" ]; then echo 'rehearse: the other disks are as they were'; else echo 'rehearse: A DISK WAS WRITTEN TO'; rc=1; fi
fi
exit $rc
