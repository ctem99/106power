#!/bin/bash
# Mac OS X 10.5.8 with the 64-bit kernel of src/p20-xnu on QEMU's Power Mac G5 (PowerMac7,3): two 970FX, 2 GiB, emulated (TCG).
#
#   src/p40-g5/run.sh [start] [--args <boot-args>] [--folder <folder>] [--disk <image>] [--quad] [--window] [--gdb <port>]
#   src/p40-g5/run.sh shell [--folder <folder>] [<command> ...]
#   src/p40-g5/run.sh stop [--folder <folder>]
#
# start   builds BootX (src/p2-snowleopard/bootx.sh), the kernel (src/p20-xnu/build.sh) and the driver package (drivers.sh), makes the boot
#         disk (bootdisk.sh) and starts the machine from it; returns while the guest starts. The root is the Leopard disk, the second one,
#         an overlay of work/p2-guests/leopard-g5-10.5.8.qcow2, or of --disk.
#         --args: default "-v -s serial=3 debug=0x8": verbose, single user, console on the first serial line, kprintf there too
#         --quad: the four cores of two 970MP in place of two 970FX
#         --window: the screen in a window of this Mac
#         --gdb: the port of 127.0.0.1 for QEMU's gdb stub (src/p6-gdb/gdb.sh)
# shell   sends each command to the root shell on the serial line and prints the answers
# stop    ends QEMU
# <folder>: default work/p40/leopard64 of the main checkout. It holds boot.img, leopard.qcow2 (kept from start to start), serial.txt (the
# serial line since the start), serial and monitor (sockets), qemu.pid, command.txt and versions.txt.
# FAST_INSTALL=<folder>   another QEMU than work/p16-qemu/<architecture>/install
# P20_KERNEL=<folder>     the build folder of the kernel: default work/p20-xnu/kernel, or kernel-<name> for a worktree
# Exits 0 when it is done, 1 when not, 2 on a usage error.
set -euo pipefail

usage() { sed -n 's/^#   \(src\/p40-g5\/run.sh.*\)/usage: \1/p' "$0" >&2; exit 2; }
fail() { echo "g5: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
work=$main/work/p40
install=${FAST_INSTALL:-$main/work/p16-qemu/$(uname -m)/install}
folder=$work/leopard64 args='-v -s serial=3 debug=0x8' base=$main/work/p2-guests/leopard-g5-10.5.8.qcow2 gdb='' cpu=970fx cores=2 title='Leopard 10.5.8 on a Power Mac G5' display=none

action=start
case ${1:-} in start | shell | stop) action=$1; shift ;; esac
while [ $# -gt 0 ]; do
  case $action:$1 in
    start:--quad) cpu=970mp cores=4 title='Leopard 10.5.8 on four 970MP cores'; shift; continue ;;
    start:--window) display=cocoa; shift; continue ;;
    *:--folder | start:--args | start:--disk | start:--gdb) [ $# -ge 2 ] || usage ;;
    shell:-* | start:* | stop:*) usage ;;
    *) break ;;
  esac
  case $1 in --folder) folder=$2 ;; --args) args=$2 ;; --disk) base=$2 ;; --gdb) gdb=$2 ;; esac
  shift 2
done
pid() { local p; p=$(cat "$folder/qemu.pid" 2> /dev/null) && ps -o command= -p "$p" 2> /dev/null | grep -qF -- "$folder/boot.img" && echo "$p"; }

case $action in
  stop)
    p=$(pid) || { echo "g5: no guest runs in $folder"; exit; }
    kill "$p"
    while kill -0 "$p" 2> /dev/null; do sleep 0.2; done
    exit ;;
  shell)
    pid > /dev/null || fail "no guest runs in $folder"
    exec python3 -I "$here/shell.py" "$folder/serial" "$@" ;;
esac

! pid > /dev/null || fail "a guest runs in $folder"
qemu=$install/bin/qemu-system-ppc64
for f in "$qemu" "$install/bin/qemu-img" "$base"; do [ -r "$f" ] || fail "cannot read $f"; done
mkdir -p "$folder"
folder=$(cd "$folder" && pwd -P)
[ $((${#folder} + 8)) -lt 104 ] || fail "the path of $folder is too long for QEMU's sockets"

echo "g5: preparing BootX, kernel and drivers" >&2
name=kernel
[ "$root" = "$main" ] || name=kernel-$(basename "$root")
sum() { cat "$@" | shasum -a 256 | cut -c1-12; }
bootx=$work/bootx-$(sum "$root"/src/p2-snowleopard/bootx.sh "$root"/src/p2-snowleopard/patches/bootx/*.patch)
[ -s "$bootx/bootx.bootinfo" ] || "$root/src/p2-snowleopard/bootx.sh" -o "$bootx" > /dev/null || fail "BootX is not built"
build=$(XNU_BUILD_KERNEL=1 XNU_BUILD_DIR=${P20_KERNEL:-$main/work/p20-xnu/$name} "$root/src/p20-xnu/build.sh") || fail "the kernel is not built"
kernel=$build/xnu-1504.15.3.obj/RELEASE_PPC/mach_kernel
sources=$(cd "$root" && git ls-files -co --exclude-standard src/p17-kexts src/p4-r7430 src/p40-g5/{build.sh,drivers.sh,kexts,patches} src/p20-xnu/drivers.sh src/p20-xnu/system_kext.py src/p2-kextbuild/kext.sh)
drivers=$work/drivers-$(cd "$root" && while read -r f; do shasum -a 256 "$f"; done <<< "$sources" | cat - "$kernel" | shasum -a 256 | cut -c1-12)
if [ ! -s "$drivers/Extensions.mkext" ]; then
  new=$(mktemp -d "$work/new.XXXXXX")
  "$here/drivers.sh" "$build" "$kernel" "$new" > /dev/null || fail "no driver package: $new"
  mv "$new" "$drivers" 2> /dev/null || rm -rf "${new:?}"          # another run may have made it meanwhile
fi

[ -e "$folder/leopard.qcow2" ] || "$install/bin/qemu-img" create -q -f qcow2 -F qcow2 -b "$(cd "$(dirname "$base")" && pwd)/$(basename "$base")" "$folder/leopard.qcow2"
# the partition map and the volume header: all that the UUID needs
"$install/bin/qemu-img" dd -f qcow2 -O raw bs=1M count=256 if="$folder/leopard.qcow2" of="$folder/head.img"
uuid=$(python3 -I "$here/hfs.py" uuid "$folder/head.img") || fail "no root volume in $base"
rm -f "$folder/head.img"
"$here/bootdisk.sh" -k "$kernel" -m "$drivers/Extensions.mkext" -b "$bootx/bootx.bootinfo" -u "$uuid" -o "$folder/boot.img" || fail "no boot disk"
(cd "$root" && git log -1 --format='commit %H'; shasum -a 256 "$kernel" "$drivers/Extensions.mkext" "$bootx/bootx.bootinfo" "$qemu") > "$folder/versions.txt"

rm -f "$folder/serial" "$folder/monitor" "$folder/serial.txt"
command=("$qemu" -name "$title" -M mac99,via=pmu -cpu "$cpu" -smp "$cores" -m 2048 -accel tcg -display "$display"
  -chardev "socket,id=scca,path=$folder/serial,server=on,wait=off,logfile=$folder/serial.txt" -serial chardev:scca
  -monitor "unix:$folder/monitor,server=on,wait=off"
  -drive "file=${folder//,/,,}/boot.img,format=raw,if=none,id=boot" -device ide-hd,bus=sata.0,drive=boot
  -drive "file=${folder//,/,,}/leopard.qcow2,format=qcow2,if=none,id=root" -device ide-hd,bus=sata.1,drive=root
  -boot c -prom-env "boot-args=$args" -prom-env 'boot-device=hd:2,\System\Library\CoreServices\BootX')
[ -z "$gdb" ] || command+=(-gdb "tcp:127.0.0.1:$gdb")
printf '%q ' "${command[@]}" > "$folder/command.txt"
cd "$folder"                                        # QEMU writes nvram.img there
nohup "${command[@]}" < /dev/null > "$folder/qemu.txt" 2>&1 &
echo $! > "$folder/qemu.pid"
sleep 1
pid > /dev/null || { cat "$folder/qemu.txt" >&2; fail "QEMU has ended"; }
echo "g5: started; serial line: $folder/serial.txt; shell: $here/run.sh shell; end: $here/run.sh stop"
