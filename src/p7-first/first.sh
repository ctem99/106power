#!/bin/bash
# P7: the first start of the kernel on an S822, from this Mac with one command. Switches the machine on through its service processor,
# stops petitboot in its shell, reads there what the work on this Mac needs from the machine, fetches the firmware layer, the kernel,
# its drivers and a memory disk from this Mac over the ordinary network, starts them by kexec, follows the console to the shell, runs the
# checks of checks.tsv there and switches the machine off.
#
# Nothing is written on the machine but its memory: no disk is opened or mounted, the kernel gets no driver of a disk, NVRAM, flash and
# the service processor's settings are not touched. The service processor is asked for five things only: the power's state, on, off, the
# console and its end (first.py ASKED); what runs in petitboot's shell is machine.sh, whole.
#
# Usage: src/p7-first/first.sh [option ...]
#   --only-read           ends in petitboot after the reading, and switches the machine off
#   --read-all            all of the reading before the start too; without it only what the start is judged by
#   --only-off            switches the machine off at once, nothing else
#   --end                 shuts the running system down by the shell on its console (that of single user, or the one checks-root.tsv puts on
#                         a volume), waits until the SAS adapter's cache is on the disks and the machine is off. Nothing is switched off by force
#   --shut-down <command> when the machine is on, this command of the Mac's shell is run first, e.g. "ssh root@<machine> poweroff", and the
#                         system has 10 minutes to end. Without it a machine that is on is left alone unless petitboot shows. (The service
#                         processor's own soft power-off does not reach a system under OPAL: skiboot 5.4.11 has it in hw/ipmi/ipmi-sel.c only)
#   --free                only ends the recorder in the background, so that another program can have the console
#   --stay                the system stays at its shell at the end, also when a check is bad or this command is ended by hand. One started without -s among its boot-args, a whole
#                         system from a disk, always stays: it is to be shut down by itself, so that its disk is written out
#   --put <address>       no start: puts kernel, drivers and layer as the next startup set onto the disk of the Mac OS X that runs at this address
#                         (src/p35-startup/live.sh, over ssh). The sets there are kept: the newest two and the last that worked. --set, --kernel, --drivers
#                         and --args say what is put; without --args the boot-args are those of the newest set there
#   --entry <name>        the ordinary start: the set an entry of our disk's menu names, "Mac OS X" (the newest), "Mac OS X, the set before" or
#                         "Mac OS X, the last that worked". It is loaded in petitboot's shell from the disk itself, with the entry's own files
#                         and boot-args: no network, nothing from this Mac. The system stays; checks-desktop.tsv is asked on its console
#   --by-menu             with --entry: the entry is chosen in the menu with the cursor, and petitboot does the rest. --args then says what the
#                         entry has (without it: "-v")
#   --files <folder>      no start: writes the files of one into the folder, for the machine's own disk
#   --from <path>         that folder on the Linux at SCSI 0:2:2, which petitboot mounts read-only; the files are taken from there when
#                         their sums are those of this start, else from this Mac
#   --set bare|text|card|sas|net|usb|whole|wired   the drivers (parts.sh says which): bare touches no card, text has the PCI host bridges, card the
#                         Radeon R7 430 as well (default), sas also the SAS adapter with its volumes, net also the
#                         BCM5719 with its four Ethernet ports; usb is text with the USB 3 controller, keyboards and mice, and no disk;
#                         whole all of drivers.sh but the BCM5719's, wired all
#   --volumes <file>      the volumes as Linux sees them, to compare with (without it: work/s822/ipr-linux.txt, when it is there, and for --write
#                         work/s822/first-mib-linux.txt)
#   --kernel <folder>     the build folder of src/p20-xnu/build.sh (without it: P20_KERNEL, else work/p20-xnu/kernel-s822-start3)
#   --drivers <mkext>     another driver package than that of parts.sh
#   --disk <image>        another memory disk than that of parts.sh; none: no memory disk, the root is where --args says
#   --checks <file>       another list than checks.tsv (with --set sas: checks-sas.tsv, which only reads the volumes; with --set net: checks-net.tsv, which
#                         takes an address by DHCP on the port with the cable, fetches this Mac's files over it and sends some back;
#                         with --set usb: checks-usb.tsv, which names the USB devices)
#   --root <disk>         the root is the Mac OS X volume of this startup disk of src/p35-startup, an image on this Mac whose copy is on the
#                         machine's disk: no memory disk, and rd= the UUID of its partition. Without --args it starts to the single user's shell;
#                         checks-root.tsv has the volume checked whole there before it is mounted for writing and puts a shell on the console
#                         for the whole system, which then starts; checks-desktop.tsv is asked in that shell. The system stays, --end ends it.
#                         After an --entry checks-desktop.tsv is asked too
#   --write <volume>      0:2:3, 0:2:5 or 0:2:6: this volume may be written to; ipr_write= with its device id from the file of --volumes
#   --args "<boot-args>"  other ones than "rd=md0 -v -s serial=2 panic_restart=600". With 600 a kernel that panics calls OPAL for 10 minutes before it
#                         restarts the machine: its text goes out and the service processor sees a living host, until first.py switches off.
#                         With 0 nobody calls, and what the console still holds is lost
#   --serve <address[:port]>  this Mac's address as the machine sees it (without it: that of the default route's port, a free port)
#   --ipmi <command>      in place of tools/s822-access/ipmi, whose words it takes: the rehearsal's (rehearse.sh)
#   --record <folder>     in place of runs/P7/first/<UTC time>
#   --power-on <seconds>  how long the machine's own firmware may take to petitboot (2700)
#   --slow <n>            every other wait n times as long, for QEMU
# The record: report.txt (what happened, with the verdicts), console.txt (the console with the seconds since the start), console.raw (as it
# came), checks/ (each answer), machine/ (what the machine sent: device tree, PCI list, firmware's log and versions, ROM of a graphics
# card; it may hold serial numbers and stays in runs/ and work/s822/, both ignored by git), sha256.txt, command.txt.
# A system that stays goes on being recorded in the background, into after.txt and after.raw of its start's record, until --end, --only-off, --free or
# the next start, which take the one console session over; another program that wants the console says --free first.
# When petitboot's Linux does not come through to the firmware layer in 40 s the machine is switched off and started again, twice at most.
# Exits 0 when the shell was reached, every check is good and the machine is off; 1 when not, the machine being off or in petitboot, as the
# last lines say; 2 on usage or a missing file, the machine untouched; 3 when the machine's state is not known.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
usage() { sed -n '/^# Usage/,/^# The record/{/^# The record/d;s/^# \{0,1\}//;p;}' "$0" >&2; exit 2; }
fail() { echo "first: $*" >&2; exit 2; }

ipmi=$root/tools/s822-access/ipmi
own=1 kernel=${P20_KERNEL:-$main/work/p20-xnu/kernel-s822-start3}
entry='' put='' own_root='' may='' set=card volumes=$main/work/s822/ipr-linux.txt ids=$main/work/s822/first-mib-linux.txt after='' files='' drivers='' disk='' checks='' bootargs='rd=md0 -v -s serial=2 panic_restart=600' serve='' record='' pass=() off='' given=''
command=$(printf ' %q' "$0" "$@")
while [ $# -gt 0 ]; do
  case $1 in
    --only-read | --read-all | --stay | --by-menu) pass+=("$1"); shift; continue ;;
    --only-off | --end | --free) off=1; pass+=("$1"); shift; continue ;;
    --files | --from | --put | --entry | --set | --volumes | --root | --write | --kernel | --drivers | --disk | --checks | --args | --serve | --ipmi | --record | --power-on | --slow | --shut-down) [ $# -ge 2 ] || usage ;;
    *) usage ;;
  esac
  case $1 in
    --files) files=$2 ;;
    --put) put=$2 ;;
    --entry) entry=$2; pass+=("$1" "$2") ;;
    --set) set=$2 ;;
    --root) own_root=$2 ;;
    --write) may=$2 ;;
    --volumes) volumes=$2 ids=$2 ;;
    --kernel) kernel=$2 ;;
    --drivers) drivers=$2 ;;
    --disk) disk=$2 ;;
    --checks) checks=$2 ;;
    --args) bootargs=$2 given=1 ;;
    --serve) serve=$2 ;;
    --ipmi) ipmi=$2 own='' ;;
    --record) record=$2 ;;
    *) pass+=("$1" "$2") ;;
  esac
  shift 2
done
[ -z "$entry" ] || [ -n "$given" ] || bootargs=-v
[ -z "$entry$own_root" ] || after=$here/checks-desktop.tsv
if [ -n "$own_root" ]; then
  where=$(python3 -I "$here/../p35-startup/table.py" read "$own_root") || fail "$own_root is no whole startup disk"
  disk=none
  [ -n "$given" ] || bootargs='-v -s serial=2 panic_restart=600'
  [ -n "$checks" ] || checks=$here/checks-root.tsv
  bootargs+=" rd=${where##* }"
fi
if [ -n "$may" ]; then
  case $may in 0:2:3 | 0:2:5 | 0:2:6) ;; *) fail "$may is not one of the project's volumes (0:2:3, 0:2:5, 0:2:6)" ;; esac
  # a list has "0:2:5 ... device_id=0x..." on one line, or "== 0:2:5:0" with the id on a line below
  id_in() { awk -v name="$may" '/^== /{ on = $2 == name ":0" } $1 == name || on { if (sub(/^.*device_id=0x/, "")) { print $1; exit } }' "$1"; }
  [ -r "$ids" ] || fail "no list of the volumes to take the device id of $may from: --volumes"
  id=$(id_in "$ids")
  [ -n "$id" ] || fail "$ids has no device id of $may"
  [ ! -r "$volumes" ] || [ "$(id_in "$volumes")" = "$id" ] || fail "$ids and $volumes have different device ids of $may"
  bootargs+=" ipr_write=$may@$id"
fi
case $set in bare | text | card | sas | net | usb | whole | wired) ;; *) usage ;; esac
case $bootargs in *[\'\"\\\$\`]*) fail 'the boot-args have quotation marks or signs of the shell' ;; esac
[ -n "$checks" ] || { checks=$here/checks.tsv; case $set in sas | net | usb) checks=$here/checks-$set.tsv ;; esac; }
[ -x "$ipmi" ] || fail "cannot run $ipmi"
command -v ipmitool > /dev/null || fail 'ipmitool is not there (brew install ipmitool)'

if [ -n "$put" ]; then disk=none; [ -n "$given" ] || bootargs=''; fi
umask 077
record=${record:-$main/runs/P7/first/$(date -u +%Y%m%dT%H%M%SZ)}
[ ! -e "$record/report.txt" ] || fail "$record has a run already"
mkdir -p "$record/machine"
echo "${command# }" > "$record/command.txt"
www=$(mktemp -d "${TMPDIR:-/tmp}/p7first.XXXXXX")
end() {
  rm -rf "$www"
  rmdir "$record/machine" 2> /dev/null || true
  # the record of a session with the real service processor is kept only without its password
  if [ -n "$own" ]; then
    for f in "$record"/console.*; do
      [ -s "$f" ] || continue
      "$ipmi" --not-in "$f" || { rm -f "$f"; echo "first: $f held the service processor's password and is not kept"; }
    done
  fi
  echo "record: $record"
}
trap end EXIT

if [ -z "$off" ] && [ -z "$entry" ]; then
  mach=$kernel/xnu-1504.15.3.obj/RELEASE_PPC/mach_kernel
  if [ -z "$drivers" ] || [ -z "$disk" ]; then
    parts=$("$here/parts.sh" "$kernel" "$set") || fail 'drivers and memory disk are not made'
    drivers=${drivers:-$(sed -n 1p <<< "$parts")} disk=${disk:-$(sed -n 2p <<< "$parts")}
  fi
  for f in "$mach" "$drivers" "$disk" "$checks"; do [ "$f" = none ] || [ -s "$f" ] || fail "cannot read $f"; done
  memory=(--disk "$disk"); [ "$disk" != none ] || memory=()
  layer=$("$root/src/p36-leopard/layer.sh" "$record/layer.txt") || fail "the firmware layer does not build: $record/layer.txt"
  ln "$layer" "$www/layer.elf" 2> /dev/null || cp "$layer" "$www/layer.elf"
  python3 -I "$root/src/p6-firmware/bundle.py" -o "$www/bundle" --drivers "$drivers" ${memory[@]+"${memory[@]}"} "$mach" > "$record/bundle.txt" || fail "no bundle: $record/bundle.txt"
  {
    for name in layer bundle; do
      f=$www/$name; [ $name = bundle ] || f=$f.elf
      echo "${name}_sum=$(shasum -a 256 "$f" | cut -d' ' -f1) ${name}_md5=$(md5 -q "$f")"
    done
    echo "words='$bootargs'"
    cat "$here/machine.sh"
  } > "$www/machine.sh"
  shasum -a 256 "$mach" "$drivers" ${memory[1]+"${memory[1]}"} "$layer" "$www/bundle" "$here"/*.* > "$record/sha256.txt"
  git -C "$root" log -1 --format='commit %h' >> "$record/sha256.txt"
  if [ -n "$put" ]; then
    "$root/src/p35-startup/live.sh" put "$put" "$layer" "$www/bundle" ${bootargs:+"$bootargs"} | tee "$record/put.txt"
    exit 0
  fi
  if [ -n "$files" ]; then
    mkdir -p "$files"
    { echo 'url='; cat "$www/machine.sh"; } > "$files/machine.sh"
    cp "$www/layer.elf" "$www/bundle" "$files/"
    echo "files of one start: $files (layer.elf, bundle, machine.sh)"
    exit 0
  fi
fi
if [ -z "$serve" ]; then
  port=$(route -n get default | awk '$1 == "interface:" { print $2 }')
  serve=$(ipconfig getifaddr "$port") || fail "no address on $port, the port of the default route"
fi

# the recorder in the background is one for each service processor, whichever checkout started it
watch=$main/work/p7/watch-s822
[ -n "$own" ] || watch=$main/work/p7/watch-$(printf %s "$ipmi" | shasum | cut -c1-8)
# A signal goes on to first.py, which brings the machine to its end state. This Mac does not fall asleep before that
python3 -I "$here/first.py" --ipmi "$ipmi" ${own:+--own} --watch-file "$watch" --serve "$serve" --www "$www" --record "$record" --machine "$record/machine" \
  --checks "$checks" --words="$bootargs" --volumes "$volumes" --after "$after" ${pass[@]+"${pass[@]}"} &
pid=$! rc=0
trap 'kill -TERM $pid 2> /dev/null || true' INT TERM HUP
caffeinate -i -w $pid &
while kill -0 $pid 2> /dev/null; do rc=0; wait $pid || rc=$?; done
if [ $rc -gt 3 ]; then
  # first.py did not come to its end: its second process switches the machine off, in 15 minutes at most
  echo "first: first.py ended with $rc; the machine is being switched off"
  for ((i = 0; i < 200; i++)); do
    ! grep -q 'guard: \(the machine is off\|THE STATE\)' "$record/report.txt" || break
    sleep 5
  done
  grep 'guard: ' "$record/report.txt" || true
  rc=1
  grep -q 'guard: the machine is off' "$record/report.txt" || rc=3
fi
exit $rc
