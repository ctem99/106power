#!/bin/bash
# P6: the firmware layer and a kernel started by kexec out of petitboot's own Linux on qemu powernv8, as petitboot starts what a
# boot entry names. The Linux is that of src/p6-kexec/skiroot.sh; it has the files on a disk behind an AHCI controller and
# an Intel 82574L network card with an address of QEMU's own network.
#   kexec.sh [-m | -d] [-g [-k kernel]] [-a boot-args] [-u regex] [-U command] [-b command]... -o dir <layer.elf> <kernel or bundle> [-- QEMU argument...]
#   kexec.sh -s <startup disk> [-u regex] [-U command] -o dir [-- QEMU argument...]
# The default is a start typed in petitboot's shell with the calls petitboot makes.
# -m  by petitboot's menu instead: the disk has a grub.cfg with an entry for the two files, which petitboot starts when its countdown is over
# -d  by skiboot instead, without the Linux, on the same machine: to compare with
# -s  from a startup disk (src/p35-startup/set.sh) in the other disk's place, as the machine starts by itself: nothing is typed, and petitboot
#     takes the menu's default entry. What petitboot notes on the disk stays there, so a disk that is to be kept is cloned before
# -g  the state at the layer's and at the kernel's first instruction is kept, and what devices write into memory in between is
#     looked for (src/p6-kexec/entry_gdb.py). The guest's RAM is a file in the temporary folder then
# -k  the kernel in the bundle, for -g; without it the second file is the kernel
# -a  the kernel's boot-args (-v); -u, -U  what is waited for after `boot` (src/p6-kexec/kexec.py --until, --until-run). In
#     the command of -U, @RAM@ stands for the file with the guest's RAM; -b  a command in petitboot's shell before the kexec
# -o  the folder that gets the record: console.txt, qemu.txt, load-l.txt and load-s.txt (what kexec says), sha256.txt, times.txt
# KEXEC_SMP (16,cores=2,threads=8) and KEXEC_MEM (4G) set another machine, SKIROOT_* as skiroot.sh says.
# Exits 0 when the kernel came as far as -u or -U says; 1 when not; 2 for a wrong call or a missing file.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
case $(uname -m) in
  arm64)  gdb=/Volumes/osport/common/gdb-ppc64-arm64 binutils=/Volumes/osport/common/binutils-ppc64-arm64 ;;
  x86_64) gdb=/Volumes/osport/common/gdb-ppc64 binutils=/Volumes/osport/common/binutils-ppc64 ;;
  *) echo "kexec: no host build for $(uname -m)" >&2; exit 2 ;;
esac
gdb=$gdb/bin/powerpc64-linux-gnu-gdb
readelf=$binutils/bin/powerpc64-linux-gnu-readelf

title='Mac OS X on POWER8' how=command watch=0 bootargs=-v until='' untilrun='' kernel='' out='' disk='' before=()
usage() { sed -n '5,6s/^# *//p' "$0" >&2; exit 2; }
while getopts mds:ga:u:U:b:k:o: o; do
  case $o in
    m) how=menu ;;
    d) how=direct ;;
    s) how=menu disk=$OPTARG ;;
    g) watch=1 ;;
    a) bootargs=$OPTARG ;;
    u) until=$OPTARG ;;
    U) untilrun=$OPTARG ;;
    b) before+=("$OPTARG") ;;
    k) kernel=$OPTARG ;;
    o) out=$OPTARG ;;
    *) usage ;;
  esac
done
shift $((OPTIND - 1))
[ -n "$out" ] || usage
if [ -n "$disk" ]; then
  [ $watch = 0 ] || usage
  need=("$disk")
else
  [ $# -ge 2 ] || usage
  layer=$1 file=$2; shift 2
  [ -n "$kernel" ] || kernel=$file
  need=("$layer" "$file" "$kernel")
fi
[ "${1:-}" != -- ] || shift
for f in "${need[@]}"; do [ -s "$f" ] || { echo "kexec: cannot read $f or it is empty" >&2; exit 2; }; done
[ ! -e "$out/console.txt" ] || { echo "kexec: $out has a run already" >&2; exit 2; }

export SKIROOT_SMP=${KEXEC_SMP:-16,cores=2,threads=8} SKIROOT_MEM=${KEXEC_MEM:-4G}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6kexec.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$out"
free_port() { python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'; }

words=("--how=$how")
if [ -n "$disk" ]; then
  shasum -a 256 "$here"/*.* > "$out/sha256.txt"      # the sets on the disk have theirs from set.sh list
  files=(-d "$disk")
else
  cp "$layer" "$tmp/layer.elf"
  cp "$file" "$tmp/kernel.file"
  shasum -a 256 "$layer" "$file" "$kernel" "$here"/*.* > "$out/sha256.txt"
  files=(-f "$tmp/layer.elf" -f "$tmp/kernel.file")
  words+=("--args=$bootargs")
fi
for b in ${before[@]+"${before[@]}"}; do words+=("--before=$b"); done
udp=$(free_port)
devices=(-device e1000e,netdev=lan,bus=pcie.1,addr=0 -netdev "user,id=lan,hostfwd=udp:127.0.0.1:$udp-10.0.2.15:9" "$@")
if [ "$how" = menu ] && [ -z "$disk" ]; then
  printf 'menuentry "%s" {\n  linux /layer.elf\n  initrd /kernel.file\n}\n' "$title" > "$tmp/grub.cfg"
  cp "$tmp/grub.cfg" "$out/grub.cfg"
  files+=(-f "$tmp/grub.cfg")
fi
if [ "$how" = direct ]; then
  export SKIROOT_IMAGE=$tmp/layer.elf
  devices+=(-initrd "$tmp/kernel.file" -append '')      # with the Linux's words the layer would start the kernel without its prompt
fi
if [ $watch = 1 ]; then
  # where the layer is entered: at its p_paddr by skiboot; Linux rounds that up to p_align (kernel/kexec_elf.c)
  read -r paddr align < <("$readelf" -lW "$layer" | awk '$1 == "LOAD" { print $4, $NF; exit }')
  [ "$how" = direct ] && at=$paddr || at=$(printf '0x%x' $(((paddr + align - 1) / align * align)))
  words+=("--gdb=$gdb" "--stub=$(free_port)" "--layer-at=$at" "--kernel=$kernel" "--ram=$tmp/ram" "--udp=$udp")
  devices+=(-object "memory-backend-file,id=ram,size=$SKIROOT_MEM,mem-path=$tmp/ram,share=on" -machine memory-backend=ram)
fi
[ -z "$until" ] || words+=("--until=$until")
[ -z "$untilrun" ] || words+=("--until-run=${untilrun//@RAM@/$tmp/ram}")

program=(-p "$here/kexec.py")
for w in "${words[@]}"; do program+=(-p "$w"); done
began=$SECONDS rc=0
"$here/skiroot.sh" -o "$out" "${files[@]}" "${program[@]}" -- "${devices[@]}" || rc=$?
printf 'seconds by the clock: %s\n' $((SECONDS - began)) > "$out/times.txt"
uptime >> "$out/times.txt"
exit $rc
