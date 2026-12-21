#!/bin/bash
# P4: starts a Leopard guest on the G4 machine (mac99) with the fork's ati-radeon-9700 as its only card, so that Apple's own
# ATIRadeon9700.kext drives it, and leaves it running until it powers itself off, it is ended, or SECS have passed.
#   usage: mac99_radeon.sh BASE RECORD SSH_PORT [SECS] [-- more qemu args]
#   BASE      a Leopard image; the guest writes to an overlay in RECORD, never to it
#   RECORD    a new folder: command.txt, console.log, qemu.log, mon.sock (the monitor), pid, ended.txt
# The firmware and the boot command are ppc-osx-vgpu's (R/tools/qemu/ppc-osx-vgpu/ppcosx, cmd_run: the Radeon in slot 0xe,
# where its OpenBIOS makes the node QEMU,VGA; the card's identity properties; its NDRV through QEMU_PPC_NDRV), the QEMU the
# project's fork. -icount shift=auto as src/p2-guests/powerdarwin.sh has it (QEMU's clock stepping back panics xnu).
# P4_AGP=off makes the slot one without AGP, as every slot of qemu powernv8 is (default on).
# Exits with QEMU's status.
set -euo pipefail
[ $# -ge 3 ] || { sed -n '4,7p' "$0" >&2; exit 2; }
base=$1 rec=$2 port=$3 secs=${4:-3600}; shift 3; [ $# -eq 0 ] || shift
[ "${1:-}" != -- ] || shift
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
inst=${P4_INSTALL:-$main/work/p16-qemu/$(uname -m)/install}
vgpu=/Volumes/osport/resources/tools/qemu/ppc-osx-vgpu/firmware/radeon
[ ! -e "$rec" ] || { echo "mac99_radeon: $rec exists" >&2; exit 2; }
mkdir -p "$rec"; rec=$(cd "$rec" && pwd)
"$inst/bin/qemu-img" create -q -f qcow2 -b "$base" -F qcow2 "$rec/disk.qcow2"
boot="\" /pci@f2000000/QEMU,VGA@e\" ['] find-device catch 0= if h# 8000000 encode-int \" VRAM,totalsize\" property"
boot="$boot \" ATY,R300\" encode-string \" model\" property \" 113-A06500-124\" encode-string \" ATY,Rom#\" property"
boot="$boot \" 109-A06501-00\" encode-string \" ATY,Card#\" property \" 1.88\" encode-string \" ATY,Fcode\" property"
boot="$boot device-end then init-program go"
export QEMU_PPC_NDRV=$vgpu/qemu_vga_hwc.ndrv
args=(-L "$vgpu" -L "$inst/share/qemu" -vga none -M mac99,via=pmu -accel tcg -icount shift=auto -m 1024
  -drive "if=none,media=disk,id=hd,file=$rec/disk.qcow2,format=qcow2" -device ide-hd,bus=ide.0,unit=0,drive=hd,bootindex=0
  -usb -device usb-kbd,bus=usb-bus.0 -device usb-tablet,bus=usb-bus.0
  -device "loader,addr=0x4000000,file=$vgpu/ppc-ndrvloader" -prom-env "boot-command=$boot" -prom-env 'boot-args=-v'
  -global uni-north-pci.agp-capable=${P4_AGP:-on} -device ati-radeon-9700,addr=e.0,vgamem_mb=128,renderer=metal,romfile= -g 1024x768x32
  -netdev "user,id=net0,ipv6=off,hostfwd=tcp:127.0.0.1:$port-:22" -device sungem,netdev=net0
  -display none -serial "file:$rec/console.log" -monitor "unix:$rec/mon.sock,server,nowait" -D "$rec/qemu.log" "$@")
{ echo "QEMU_PPC_NDRV=$QEMU_PPC_NDRV"; printf '%q ' "$inst/bin/qemu-system-ppc" "${args[@]}"; echo; } > "$rec/command.txt"
"$inst/bin/qemu-system-ppc" "${args[@]}" > "$rec/stderr.txt" 2>&1 &
pid=$!; echo $pid > "$rec/pid"
trap 'kill $pid 2>/dev/null || true' INT TERM
( sleep "$secs"; kill $pid 2>/dev/null ) & timer=$!
rc=0; wait $pid || rc=$?
kill $timer 2>/dev/null || true
echo "qemu ended with $rc $(date -u +%Y%m%dT%H%M%SZ)" | tee "$rec/ended.txt"
exit $rc
