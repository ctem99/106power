#!/bin/bash
# P6: petitboot's own Linux on qemu-system-ppc64 -M powernv8, started by skiboot.lid as the firmware of an OpenPOWER
# machine starts it. The image is zImage.epapr of the op-build release v2.7: one little-endian ELF with Linux
# 5.10.50-openpower1 and, inside it, the root with petitboot v1.12, a BusyBox shell and kexec. Nothing is flashed.
#   skiroot.sh [-f file]... [-d disk] [-c command]... [-p word]... [-o dir] [-- QEMU argument...]
# -f  hands a file in: all of them lie in the root of an ext4 disk made here, on an AHCI controller; petitboot mounts it
#     read-only, and in the shell $HANDIN is the folder. Writes go to a temporary overlay.
# -d  a raw disk image in that disk's place, not together with -f. What petitboot writes to it stays in it.
# -c  runs a command, one line, in petitboot's shell, as root; several run in their order, and QEMU is ended after the last. Without
#     -c the serial console is this terminal (petitboot's menu; x leaves it for the shell, C-a x ends QEMU).
# -p  a program that drives the console instead of skiroot.py, and its arguments, a -p for each word: it is run with the
#     folder of -o, the limit and the QEMU command line behind them (src/p6-kexec/kexec.py is one). Not together with -c.
# -o  the folder that gets the disk and, with -c, console.txt, qemu.txt (the command line and what QEMU says) and for the
#     n-th command <n>.txt (its output) and <n>.status; without it a temporary one, removed at the end.
# SKIROOT_SMP (2,cores=2,threads=1), SKIROOT_MEM (4G), SKIROOT_MACHINE (powernv8), SKIROOT_IMAGE, SKIROOT_QEMU and
# SKIROOT_LIMIT (900: the seconds a condition may take before the run is given up) set another value.
# The command line is the image's own with `nowatchdog` added: without it the lockup watchdog stopped the kernel again
# and again with 16 threads on a busy host; why was not looked for. With it the same 16 threads come up.
# Exits 0 when every command ran, whatever its status; 1 when the shell or a command's end did not come; 2 for a wrong
# call or a missing file.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
case $(uname -m) in
  arm64)  brew=/opt/homebrew ;;
  x86_64) brew=/usr/local ;;
  *) echo "skiroot: no host build for $(uname -m)" >&2; exit 2 ;;
esac
qemu=${SKIROOT_QEMU:-$brew/bin/qemu-system-ppc64}
lid=$brew/share/qemu/skiboot.lid
mke2fs=$brew/opt/e2fsprogs/sbin/mke2fs
image=${SKIROOT_IMAGE:-/Volumes/osport/resources/tools/ibmpower/op-build-releases/v2.7/zImage.epapr}

files=() commands=() program=() out= disk=
while getopts f:d:c:p:o: o; do
  case $o in
    f) files+=("$OPTARG") ;;
    d) disk=$OPTARG ;;
    c) commands+=("$OPTARG") ;;
    p) program+=("$OPTARG") ;;
    o) out=$OPTARG ;;
    *) sed -n '5s/^# *//p' "$0" >&2; exit 2 ;;
  esac
done
shift $((OPTIND - 1))
[ -z "$disk" ] || [ ${#files[@]} -eq 0 ] || { echo "skiroot: -d and -f exclude each other" >&2; exit 2; }
for f in "$image" "$lid" ${disk:+"$disk"} ${files[@]+"${files[@]}"}; do
  [ -f "$f" ] && [ -s "$f" ] || { echo "skiroot: cannot read $f or it is empty" >&2; exit 2; }
done
for x in "$qemu" "$mke2fs"; do
  [ -x "$x" ] || { echo "skiroot: not found or not executable: $x" >&2; exit 2; }
done

tmp=$(mktemp -d "${TMPDIR:-/tmp}/skiroot.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ -n "$out" ] || out=$tmp/out
mkdir -p "$out"
if [ -n "$disk" ]; then
  drive="file=${disk//,/,,},if=none,id=handin,format=raw"
else
  mkdir "$tmp/files"
  kib=0
  for f in ${files[@]+"${files[@]}"}; do
    [ ! -e "$tmp/files/$(basename "$f")" ] || { echo "skiroot: two files named $(basename "$f")" >&2; exit 2; }
    cp "$f" "$tmp/files/"
    kib=$((kib + $(wc -c < "$f") / 1024 + 1))
  done
  "$mke2fs" -q -t ext4 -L HANDIN -E root_owner=0:0 -d "$tmp/files" "$out/handin.img" $((kib + kib / 8 + 16384))k
  drive="file=${out//,/,,}/handin.img,if=none,id=handin,format=raw,snapshot=on"
fi

command=("$qemu" -M "${SKIROOT_MACHINE:-powernv8}" -m "${SKIROOT_MEM:-4G}" -smp "${SKIROOT_SMP:-2,cores=2,threads=1}"
  -bios "$lid" -kernel "$image" -append "console=tty0 console=hvc0 ipr.fast_reboot=1 quiet nowatchdog"
  -vga none -display none -net none
  -device ich9-ahci,id=sata0,bus=pcie.0,addr=0
  -drive "$drive" -device ide-hd,bus=sata0.0,drive=handin "$@")
if [ ${#program[@]} -gt 0 ]; then
  python3 -I "${program[@]}" "$out" "${SKIROOT_LIMIT:-900}" "${command[@]}" -monitor none -serial stdio
elif [ ${#commands[@]} -eq 0 ]; then
  "${command[@]}" -serial mon:stdio
else
  python3 -I "$here/skiroot.py" "$out" "${SKIROOT_LIMIT:-900}" "${#commands[@]}" "${commands[@]}" \
    "${command[@]}" -monitor none -serial stdio
fi
