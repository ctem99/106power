#!/bin/bash
# Starts Mac OS X 10.5.8 directly on qemu-system-ppc64 -M powernv8: one POWER8 core, 16 GiB of memory, all of it emulated (TCG),
# with the emulated Radeon 9700, USB keyboard and tablet and a network card, in a window; with --system a build of Mac OS X 10.6.
#
#   src/p36-leopard/run.sh [start] [--system <build>] [--petitboot] [--no-window] [--memory <QEMU's -m>] [--processors <QEMU's -smp>] [--kernel <kernel>] [--card <card>] [--second-card <card>] [--network <card>] [--usb <controller>] [--link <cable>:<end>] [--folder <folder>]
#   src/p36-leopard/run.sh stop [--now] [--folder <folder>]
#   src/p36-leopard/run.sh ssh [--folder <folder>] [<command> ...]
#   src/p36-leopard/run.sh console [--folder <folder>]
#   src/p36-leopard/run.sh types [--folder <folder>]
#   src/p36-leopard/run.sh status [--folder <folder>]
#
# start   returns once the kernel starts; the guest runs on in the background, and its desktop comes one to three minutes
#         later. The network leads to this Mac's end of the ssh connection only. --no-window: the same machine without a window.
#         --processors: more than the one there is without it, with --kernel 64, e.g. 16,sockets=2,cores=2,threads=4
#         --card: another of QEMU's graphics devices than ati-radeon-9700, e.g. bochs-display, on which software draws; or, with
#         --kernel 64, ati-r7-430,romfile=<file>, on which software draws too. That card has no picture before its driver
#         (src/p4-r7430) runs: what the firmware and the kernel say until then is in serial.txt alone
#         --second-card: another graphics device beside it, e.g. ati-r7-430,romfile=<file>; the screen stays on the first.
#         Beside ati-radeon-9700 there is no room for the memory of ati-r7-430: take it beside bochs-display
#         --card none, with --kernel 64: a machine without a graphics card, and so without a window; it is reached by ssh, by console and
#         over --link. The kernel's text is in serial.txt. Whoever is logged in automatically has their programs all the same, on no screen
#         --network: with --kernel 64, another network card than e1000e. bcm5719: Broadcom's chip of four ports as in IBM's S822
#         (src/p16-qemu/patches/bcm5719), en0 to en3 in the guest. The ssh connection leads to en0; each of the others has a network of
#         its own with nothing in it but what gives the address. Options of the device follow it, e.g. bcm5719,ape=off. With --link
#         the cable is in en1 of the chip, and there is no second card
#         --link: a second Ethernet card, en1 in the guest, whose cable leads to another guest started with it: <cable> is a path both
#         are given, <end> 1 for the one and 2 for the other. Neither needs to be there first; en1 has no address until it is given one
#         --usb: with --kernel 64, another USB controller than pci-ohci: qemu-xhci, nec-usb-xhci or tusb73x0-xhci, the one of IBM's S822
#         --kernel: a mach_kernel in place of src/p6-xnu/build.sh's, or 64: the 64-bit kernel of src/p20-xnu/build.sh with the
#         drivers of src/p20-xnu/drivers.sh, on the card bochs-display unless --card names another. It has a
#         folder of its own, work/p36/leopard64/, whose disk is an overlay of src/p36-leopard/disk.sh --kernel64's image, the one
#         with the kexts of drivers.sh; a disk that is there is not changed: kexts newer than it come with a fresh one
#         --petitboot: as the machine starts by itself, with the 64-bit kernel, which needs no --kernel then: petitboot's Linux takes firmware,
#         kernel, drivers and boot-args from the newest startup set on the disk (src/p35-startup/set.sh). QEMU gets none of them, nothing is
#         typed, and nothing is built but for a disk that is not there yet. The folder is work/p36/leopard64-startup/
# stop    shuts Mac OS X down, which ends QEMU: what "Shut Down" in the guest's Apple menu does too. --now ends QEMU at once, as
#         if the plug were pulled: for a guest that does not answer
# ssh     a shell in the guest, or one command
# console  the guest's serial line on this terminal; control-] leaves it. Mac OS X has a login there with the 64-bit kernel, with a card or
#         without (org.106power.serial-login.plist, on the disks of disk.sh --kernel64); a return brings its prompt again
# types   gives the guest's DTrace the types and symbols of the 64-bit kernel that runs. Its disk has those of the kernel it was made
#         with: after a change of the kernel's structures D scripts would read them at the old places
# --system  10A96 or 10A190, Apple's PowerPC builds of Mac OS X 10.6, in place of 10.5.8. The 64-bit kernel is used, --kernel is not needed,
#         --petitboot is not available. The guest's folder is work/p37/<build>/, its disk <build>.qcow2; stop, ssh, types and status accept
#         --system for the same folder
# The guest's folder, --folder, is work/p36/leopard/ of the main checkout. In it are
#   leopard.qcow2   the disk, kept from start to start: what is done in the guest is still there. It is an overlay of
#                   src/p36-leopard/disk.sh's image, which must stay. For a fresh system move leopard.qcow2 away
#   startup.raw     the disk of --petitboot in its place: a clone of the one src/p35-startup/disk.sh makes of that image, with a first set;
#                   startup.txt lists what is on it. Once Mac OS X has come up, src/p35-startup/set.sh good <disk> says so to petitboot, and
#                   set.sh put brings a newer set on it
#   nvram.pnor      the machine's flash, in which its NVRAM is: Open Firmware's variables, kept like the disk. Made from
#                   QEMU's when it is not there
#   serial.txt      what the firmware said at the last start      machine.json   QEMU's process and the ssh port, a free one each time
#   types           the 64-bit kernel's types and symbols, made at each start by src/p36-leopard/types.py
#   lock, qmp       held and served by the QEMU that runs: a second start on the same disk is refused; tty, its serial line for console
#   bundle          kernel and drivers, made afresh at each start: src/p6-xnu/build.sh patched and drivers.sh --desktop, or as --kernel says
# The kernel's boot-args are -v and, for the 64-bit kernel, slto_us=2000000: on a busy Mac QEMU's processors can wait longer for
# each other than the 250 ms after which that kernel stops. Behind them come those set in the guest, sudo nvram boot-args="...",
# at each start and restart; one of the same name there takes the place of the one from here. With --petitboot they are the set's alone.
# FAST_INSTALL=<folder>   another QEMU than the project's, work/p16-qemu/<architecture>/install
# P36_BUNDLE=<file>       bundle of an earlier start, used in place of a new one; set by src/p36-leopard/disk.sh
# P20_KERNEL=<folder>     where the 64-bit kernel is built: work/p20-xnu/kernel, or kernel-<name> for a worktree, when not given
# Exits 0 when it is done; 1 when not, or when status finds no guest running; 2 on a usage error. ssh gives the command's status.
set -euo pipefail

usage() { sed -n 's/^#   \(src\/p36-leopard\/run.sh.*\)/usage: \1/p' "$0" >&2; exit 2; }
fail() { echo "leopard: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
me=$here/run.sh
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
login=$main/work/p2-guests/ssh
install=${FAST_INSTALL:-$main/work/p16-qemu/$(uname -m)/install}
folder='' system=''

action=start petitboot='' window=1 memory=16G processors=1 kernel='' card='' second=() link=() network=e1000e usb='' now=''
case ${1:-} in start | stop | ssh | console | types | status) action=$1; shift ;; esac
while [ $# -gt 0 ]; do
  case $action:$1 in
    *:--folder) [ $# -ge 2 ] && [ -n "$2" ] || usage; folder=$2; shift ;;
    *:--system) case ${2:-} in 10A96 | 10A190) system=$2 ;; *) usage ;; esac; shift ;;
    start:--memory) [ $# -ge 2 ] || usage; memory=$2; shift ;;
    start:--processors) [ $# -ge 2 ] || usage; processors=$2; shift ;;
    start:--kernel) [ $# -ge 2 ] || usage; kernel=$2; shift ;;
    start:--card) [ $# -ge 2 ] && [ -n "$2" ] || usage; card=$2; shift ;;
    start:--second-card) [ $# -ge 2 ] && [ -n "$2" ] || usage
      second=(-device xio3130-downstream,id=d5,bus=up,addr=4,chassis=105,slot=5 -device "$2,bus=d5,addr=0"); shift ;;
    start:--network) case ${2:-} in e1000e* | bcm5719*) network=$2 ;; *) usage ;; esac; shift ;;
    start:--link) [ $# -ge 2 ] || usage
      cable=${2%:*} end=${2##*:}
      case $2 in ?*:1) other=2 ;; ?*:2) other=1 ;; *) usage ;; esac
      cable=$(cd "$(dirname "$cable")" && pwd -P)/$(basename "$cable")
      [ ${#cable} -lt 100 ] || { echo "leopard: the path of $cable is too long for a socket" >&2; exit 1; }
      cable=${cable//,/,,}
      link=(-netdev "dgram,id=n1,local.type=unix,local.path=$cable.$end,remote.type=unix,remote.path=$cable.$other"
        -device "e1000e,netdev=n1,mac=52:54:00:4c:4b:0$end,bus=pcie.2,addr=0"); shift ;;
    start:--usb) [ $# -ge 2 ] && [ -n "$2" ] || usage; usb=$2; shift ;;
    start:--petitboot) petitboot=1 ;;
    start:--no-window) window='' ;;
    stop:--now) now=--now ;;
    ssh:-*) usage ;;
    ssh:*) break ;;
    *) usage ;;
  esac
  shift
done
bits=''
[ -z "$petitboot" ] || [ -z "$system" ] || usage
[ -z "$petitboot$system" ] || [ -n "$kernel" ] || kernel=64
[ "$kernel" != 64 ] || bits=64 kernel=''
[ -z "$petitboot$system" ] || [ -n "$bits" ] || usage
title='Leopard 10.5.8'
[ -z "$system" ] || { title="Snow Leopard $system"; folder=${folder:-$main/work/p37/$system}; }
folder=${folder:-$main/work/p36/leopard$bits${petitboot:+-startup}}
[ -n "$bits" ] && card=${card:-bochs-display} || card=${card:-ati-radeon-9700}
[ -n "$bits" ] || { [ "$card" != none ] && [ ${#link[@]} -eq 0 ]; } || usage
[ "$card" != none ] || window=''
[ -n "$bits" ] || [ -z "$usb" ] || usage
[ -n "$bits" ] || [ "$network" = e1000e ] || usage

value() { python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$folder/machine.json" "$1"; }
runs() { [ -e "$folder/lock" ] && ! /usr/bin/lockf -s -k -t 0 "$folder/lock" /usr/bin/true 2> /dev/null; }
guest() { ssh -F "$login/config" -p "$(value port)" "$@"; }

if [ "$action" != start ]; then
  runs || { echo "leopard: no guest runs in $folder"; [ "$action" = stop ]; exit; }
  [ -s "$folder/machine.json" ] || fail "the guest in $folder is only being started"
fi
case $action in
  status) echo "leopard: the guest runs: QEMU $(value qemu), ssh port $(value port), $folder"; exit ;;
  ssh)
    if [ $# -gt 0 ]; then guest leopard "$@"; else guest -t leopard; fi
    exit ;;
  console) exec python3 -I "$here/machine.py" console "$folder" ;;
  types)
    [ -s "$folder/types" ] || fail "the guest in $folder does not run the 64-bit kernel"
    guest leopard 'cat > /tmp/types' < "$folder/types" || fail "Mac OS X does not take the file over ssh"
    { cat "$login/password"; echo; } | guest leopard 'sudo -k; sudo -S -p "" install -o root -g wheel -m 644 /tmp/types /mach_kernel.ctfsys && rm -f /tmp/types' ||
      fail "the types are not in place"
    echo "leopard: DTrace has the types of the running kernel"
    exit ;;
  stop)
    if [ -z "$now" ]; then
      # one connection asks whether the guest answers and gives the shutdown, and the guest says that it has taken it: on a busy Mac
      # another login could be cut off with nothing said. The shutdown can cut the answer off too: then the end of QEMU counts
      said=''
      for _ in 1 2 3; do
        said+=$({ cat "$login/password"; echo; } | guest -o ConnectTimeout=60 leopard \
          'echo up; sudo -k; sudo -S -p "" shutdown -h now > /dev/null 2>&1 && echo taken' 2> /dev/null) || true
        [[ $said != *taken* ]] && runs || break
      done
      [ -n "$said" ] || ! runs || fail "Mac OS X does not answer over ssh: wait until it is up, shut it down in its window, or $me stop --now"
    fi
    python3 -I "$here/machine.py" stop "$folder" $now || fail "the guest has not ended; $me stop --now ends it at once"
    echo "leopard: the guest has ended"
    exit ;;
esac

case $(uname -m) in
  arm64)  lid=/opt/homebrew/share/qemu/skiboot.lid ;;
  x86_64) lid=/usr/local/share/qemu/skiboot.lid ;;
  *) fail "no host build for $(uname -m)" ;;
esac
qemu=$install/bin/qemu-system-ppc64
flash=$install/share/qemu/pnv-pnor.bin
linux=/Volumes/osport/resources/tools/ibmpower/op-build-releases/v2.7/zImage.epapr
for f in "$qemu" "$install/bin/qemu-img" "$flash" "$lid" ${petitboot:+"$linux"} ${kernel:+"$kernel"}; do [ -r "$f" ] || fail "cannot read $f"; done
needed=(card-dma bmc card-aperture)
[[ $network != bcm5719* ]] || needed+=(bcm5719)
for p in "${needed[@]}"; do
  grep -q "^$p/" "$install/BUILD.txt" 2> /dev/null || fail "$install is built without src/p16-qemu/patches/$p: src/p16-qemu/build.sh makes one with it"
done

mkdir -p "$folder"
folder=$(cd "$folder" && pwd -P)
[ $((${#folder} + 4)) -lt 104 ] || fail "the path of $folder is too long for QEMU's socket"
disk=$folder/${system:-leopard}.qcow2 format=qcow2
[ -z "$petitboot" ] || disk=$folder/startup.raw format=raw
exec 8>> "$folder/lock"
/usr/bin/lockf -s -t 1 8 || fail "a guest runs from $disk already: $me status, $me stop"
if [ -e "$disk" ]; then      # also one that a QEMU has open which was started in another way
  other=$(/usr/sbin/lsof -t -- "$disk" 2> /dev/null | tr '\n' ' ') || true
  [ -z "$other" ] || fail "$disk is in use by process $other"
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

rm -f "$folder/machine.json" "$folder/qmp"
net=(-device xio3130-downstream,id=d4,bus=up,addr=3,chassis=4,slot=4 -device e1000-82545em,netdev=n0,bus=d4,addr=0)
[ -z "$bits" ] || net=(-device "$network,netdev=n0,bus=pcie.1,addr=0")
if [[ $network = bcm5719* ]]; then
  net=(-device "$network,netdev=n0,bus=pcie.1,addr=0.0,multifunction=on,mac=52:54:00:57:19:00")
  for port in 1 2 3; do
    if [ $port -eq 1 ] && [ ${#link[@]} -gt 0 ]; then
      net+=("${link[@]:0:2}" -device "$network,netdev=n1,bus=pcie.1,addr=0.1,mac=52:54:00:4c:4b:0$end")
      link=()
      rm -f "$cable.$end"
    else
      net+=(-netdev "user,id=port$port,restrict=on,net=10.0.$((port + 2)).0/24"
        -device "$network,netdev=port$port,bus=pcie.1,addr=0.$port,mac=52:54:00:57:19:0$port")
    fi
  done
fi
words="-v${bits:+ slto_us=2000000}"      # the limit in microseconds: src/p20-xnu/patches/1315-*
if [ -n "${P36_BUNDLE:-}" ]; then
  cp "$P36_BUNDLE" "$folder/bundle"
  layer=$("$here/layer.sh" "$folder/layer.txt" 8>&-) || fail "no firmware"
elif [ -z "$petitboot" ] || [ ! -e "$disk" ]; then
  # what is built must not hold the lock: 8 is closed for it
  echo "leopard: preparing kernel, drivers and firmware" >&2
  rm -f "$folder/types"
  drivers=$tmp/drivers
  if [ -n "$bits" ]; then
    name=kernel
    [ "$root" = "$main" ] || name=kernel-$(basename "$root")
    build=$(XNU_BUILD_KERNEL=1 XNU_BUILD_DIR=${P20_KERNEL:-$main/work/p20-xnu/$name} "$root/src/p20-xnu/build.sh" 8>&-) || fail "no kernel"
    kernel=$build/xnu-1504.15.3.obj/RELEASE_PPC/mach_kernel
    drivers=$("$root/src/p20-xnu/drivers.sh" "$build" "$kernel" "$tmp/kexts" 8>&-) || fail "no driver package"
    python3 -I "$here/types.py" "$kernel" "$tmp/types" || fail "no types of the kernel"
    mv -f "$tmp/types" "$folder/types"
  else
    [ -n "$kernel" ] || kernel=$("$root/src/p6-xnu/build.sh" patched 8>&-)/mach_kernel || fail "no kernel"
    "$here/drivers.sh" --desktop "$drivers" > "$tmp/drivers.txt" 8>&- || fail "no driver package"
  fi
  layer=$("$here/layer.sh" "$folder/layer.txt" 8>&-) || fail "no firmware"
  python3 -I "$root/src/p6-firmware/bundle.py" -o "$tmp/bundle" --drivers "$drivers" "$kernel" > "$tmp/bundle.txt" || fail "no bundle"
  mv -f "$tmp/bundle" "$folder/bundle"
  if [ ! -e "$disk" ]; then
    base=$(P36_BUNDLE=$folder/bundle "$here/disk.sh" ${system:+--system "$system"} ${bits:+--kernel64 "$tmp/kexts" "$folder/types"} 8>&-) || fail "no disk"
    if [ -n "$petitboot" ]; then
      raw=$main/work/p35/$(basename "$base" .qcow2).raw
      [ -e "$raw" ] || "$root/src/p35-startup/disk.sh" "$base" "$raw" 8>&- > /dev/null || fail "no startup disk"
      /bin/cp -c "$raw" "$folder/.startup.raw"
      "$root/src/p35-startup/set.sh" put "$folder/.startup.raw" "$layer" "$folder/bundle" "$words" 8>&- > "$folder/startup.txt" || fail "no startup set"
      mv -n "$folder/.startup.raw" "$disk"
    else
      "$install/bin/qemu-img" create -q -f qcow2 -F qcow2 -b "$base" "$tmp/disk"
      mv -n "$tmp/disk" "$disk"
    fi
  fi
fi
if [ ! -e "$folder/nvram.pnor" ]; then
  install -m 644 "$flash" "$tmp/pnor"
  mv -n "$tmp/pnor" "$folder/nvram.pnor"
fi
cards=(-device xio3130-downstream,id=d1,bus=up,addr=0,chassis=101,slot=1 -device "$card,bus=d1,addr=0")
[ "$card" != none ] || cards=()
[ ${#link[@]} -eq 0 ] || rm -f "$cable.$end"      # the socket of an earlier run
display=none
if [ -n "$window" ]; then
  display=cocoa,zoom-to-fit=on
  /usr/bin/clang -dynamiclib -fobjc-arc -framework AppKit -o "$tmp/awake.dylib" "$here/awake.m" || fail "awake.m does not build"
  mv -f "$tmp/awake.dylib" "$folder/awake.dylib"
  export P36_AWAKE=$folder/awake.dylib
fi
P36_PORT=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
# no rd=: the kernel then takes the volume of type Apple_HFS (iokit/bsddev/IOKitBSDInit.cpp, IOFindBSDRoot). disk0 is whichever disk
# answers first, so with a second one rd=disk0s3 waits for ever in some starts
export P36_PORT
if [ -n "$petitboot" ]; then      # image and words of src/p6-kexec/skiroot.sh
  boot=(-kernel "$linux" -append 'console=tty0 console=hvc0 ipr.fast_reboot=1 quiet nowatchdog')
else
  boot=(-kernel "$layer" -initrd "$folder/bundle")
  export P36_ARGS=$words
fi

python3 -I "$here/machine.py" start "$folder" 8 "$qemu" -name "$title on POWER8" -M powernv8 -accel tcg -smp "$processors" -m "$memory" \
  -bios "$lid" "${boot[@]}" -vga none \
  -device x3130-upstream,id=up,bus=pcie.0,addr=0 \
  ${cards[@]+"${cards[@]}"} \
  -device xio3130-downstream,id=d2,bus=up,addr=1,chassis=102,slot=2 -device ich9-ahci,id=sata0,bus=d2,addr=0 \
  -drive "file=${disk//,/,,},format=$format,if=none,id=hd" -device ide-hd,drive=hd,bus=sata0.0 \
  -drive "file=${folder//,/,,}/nvram.pnor,format=raw,if=mtd" \
  -device xio3130-downstream,id=d3,bus=up,addr=2,chassis=103,slot=3 -device "${usb:-pci-ohci},id=usb0,bus=d3,addr=0" \
  -device usb-kbd,bus=usb0.0,port=1 -device usb-tablet,bus=usb0.0,port=2,edge-inset=15 \
  "${net[@]}" ${second[@]+"${second[@]}"} ${link[@]+"${link[@]}"} \
  -netdev "user,id=n0,restrict=on,hostfwd=tcp:127.0.0.1:$P36_PORT-:22" -qmp "unix:${folder//,/,,}/qmp,server=on,wait=off" \
  -display "$display" -serial stdio -monitor none ||
  { tail -5 "$folder/serial.txt" >&2; fail "the kernel was not started: $folder/serial.txt"; }

more=''
[ "$folder" = "$main/work/p36/leopard" ] || more=" --folder $folder"
[ -z "$system" ] || [ "$folder" != "$main/work/p37/$system" ] || more=" --system $system"
cat <<T
$title is starting; its desktop comes in one to three minutes.
  a shell in it:  $me ssh$more        (port $P36_PORT of this Mac)
  end it:         $me stop$more       or Shut Down in its Apple menu
  its disk:       $disk
T
