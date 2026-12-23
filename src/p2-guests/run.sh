#!/bin/bash
# P2: runs a Mac OS X guest on the project's QEMU fork (src/p16-qemu/build.sh) under TCG, driven by
# /Volumes/osport/common/tools/qemu/drive.py, and keeps its record.
#   usage: run.sh [options] <guest> [-- <more qemu args>]
#     --machine mac99|g5   mac99 (default): qemu-system-ppc -M mac99,via=pmu -m 2048 -g 1024x768x32, one CPU, disks and CDs on its IDE buses
#                          g5: qemu-system-ppc64 -M mac99,via=pmu -cpu 970fx -smp 2 -m 2048, the disks on sata.0 and sata.1,
#                          nvram.img in the record (cat7-qemu README.rst "Power Mac G5")
#     --steps FILE         drive.py's steps (JSON); without it the guest runs until --secs
#     --secs N             the guest is ended after N seconds (default 600); a step {"monitor": ["quit"]} ends it sooner
#     --every N            a screendump every N seconds (default 0, none)
#     --disk FILE          a base image, up to two: the guest writes to a qcow2 overlay of it, never to it
#     --cd FILE            a medium, up to two, attached read-only
#     --boot c|d           the disk or the CD (default: c when there is a --disk, else d)
#     --ssh PORT           the port of 127.0.0.1 forwarded to the guest's ssh (default: a free one)
#     --isolated           the guest reaches no other machine, only its ssh is reached from here (QEMU's restrict=on)
#     --nvram FILE         a copy of FILE is the run's nvram.img (g5)
#     --record FOLDER      the record, a folder that is not there yet, in place of the one below
#     --keep               the overlays stay in work/p2-guests/overlays/ (disks.txt names them) and are not removed
#   A FILE without a slash is looked for in work/p2-guests/. More qemu args: -no-reboot, -prom-env boot-args=-v, ...
#   FAST_INSTALL=<folder>  the install folder of another QEMU than work/p16-qemu/$(uname -m)/install; it is taken as it is
# The first line printed is "record: <folder>"; the folder is runs/P2/<guest>/<UTC time>/ and holds
#   version.txt   the binary's --version, its path and sha256
#   machine.txt   the machine, the accelerator, the ssh forward
#   media.txt     per --cd: "<path> sha256 <sha256> <the record that gives the same sha256>". A medium with a _SOURCE.md
#                 beside it is refused when that record does not give its sha256; one made here (in work/p2-guests/) has
#                 no such record and says "made here"; any other is refused.
#   disks.txt     per --disk: "<base> sha256 <sha256> overlay <overlay>"
#   steps.json    the steps as run
#   command.txt   the full qemu command line; console.log its serial port and messages; trace.txt drive.py's events;
#                 monitor.txt the monitor's replies; screens/run_*.png the screendumps, run_stopped.png the last one when a
#                 step stopped the run (all but screens/ in logs/ as run.* while the guest runs)
# The display is -display none, not -nographic, under which OpenBIOS never opens the screen and a
# screendump is QEMU's placeholder, at 1024x768 on both machines (mac99's own 800x600 cuts off the Leopard installer's window; the
# G5 has 1024x768 by itself). The pointer is a usb-tablet with edge-inset=15, with which Mac OS X puts it where the click
# is (src/p16-qemu/patches/screamer/0020: without it the guest maps only the inner 85 % of the range). While the guest runs, common/tools/qemu/mon.py reaches it at the socket after "unix:" of the
# -monitor argument in logs/run.cmdline ("click X Y" too). SIGTERM or SIGINT to run.sh ends the guest and finishes the record.
# work/ and runs/ are the main checkout's, also when run.sh is a worktree's copy (they are git-ignored).
# Exits 0 when the guest ran and qemu ended with status 0; 1 when a step stopped the run, qemu failed or a check refused;
# 2 on a usage error. A step that stops the run (stop_on_timeout, a click that fails) ends the guest at once.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
fork=$main/work/p16-qemu/$(uname -m)
install=${FAST_INSTALL:-$fork/install}
images=$main/work/p2-guests
tools=/Volumes/osport/common/tools/qemu

usage() { sed -n '/^#   usage:/,/^#   A FILE/p' "$0" | sed 's/^# \{0,3\}//' >&2; exit 2; }
refuse() { echo "run: refused: $*" >&2; exit 1; }
sha256() { openssl dgst -sha256 -r "$1" | cut -d' ' -f1; }
image() { case $1 in */*) f=$1 ;; *) f=$images/$1 ;; esac
  [ -f "$f" ] && [ -r "$f" ] || refuse "cannot read $f"
  echo "$(cd "$(dirname "$f")" && pwd)/$(basename "$f")"; }

machine=mac99 steps= secs=600 every=0 boot= ssh= nvram= keep=0 restrict= guest= run=
disks=() cds=()
while [ $# -gt 0 ]; do
  case $1 in
    --keep) keep=1; shift; continue ;;
    --isolated) restrict=restrict=on,; shift; continue ;;
    --) shift; break ;;
    --machine|--steps|--secs|--every|--disk|--cd|--boot|--ssh|--nvram|--record) [ $# -ge 2 ] || usage ;;
    -*) usage ;;
    *) [ -z "$guest" ] || usage; guest=$1; shift; continue ;;
  esac
  case $1 in
    --machine) machine=$2 ;;
    --steps) steps=$2 ;;
    --secs) secs=$2 ;;
    --every) every=$2 ;;
    --disk) f=$(image "$2"); disks+=("$f") ;;
    --cd) f=$(image "$2"); cds+=("$f") ;;
    --boot) boot=$2 ;;
    --ssh) ssh=$2 ;;
    --nvram) nvram=$(image "$2") ;;
    --record) case $2 in /*) run=$2 ;; *) run=$PWD/$2 ;; esac ;;
  esac
  shift 2
done
[[ $guest =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || usage
[[ $secs =~ ^[0-9]+$ && $every =~ ^[0-9]+$ && $ssh =~ ^[0-9]*$ ]] || usage
[ ${#disks[@]} -le 2 ] && [ ${#cds[@]} -le 2 ] || usage
if [ -z "$boot" ]; then [ ${#disks[@]} -gt 0 ] && boot=c || boot=d; fi
case $boot in c|d) ;; *) usage ;; esac
case $machine in
  mac99) bin=qemu-system-ppc; opts=(-M mac99,via=pmu -m 2048 -g 1024x768x32) ;;
  g5) bin=qemu-system-ppc64; opts=(-M mac99,via=pmu -cpu 970fx -smp 2 -m 2048) ;;
  *) usage ;;
esac
[ -z "$nvram" ] || [ "$machine" = g5 ] || usage
if [ -n "$steps" ]; then
  python3 -I -c 'import json, sys; json.load(open(sys.argv[1]))' "$steps" 2>/dev/null || refuse "$steps is not a JSON file"
fi

if [ ! -f "$install/BUILD.txt" ]; then
  [ -z "${FAST_INSTALL:-}" ] || refuse "no QEMU built by src/p16-qemu/build.sh in $install"
  echo "run: no fork at $install; building it" >&2
  P16_WORK=$fork "$here/../p16-qemu/build.sh" >&2
fi
qemu=$install/bin/$bin

# The media, read-only, each with its sha256 from its record; without QEMU's file lock, which an image that macOS has
# attached (hdiutil attach -readonly) refuses, and which nothing that only reads needs
drives=()
media=
i=2
for f in ${cds[@]+"${cds[@]}"}; do
  sum=$(sha256 "$f")
  src=$(dirname "$f")/_SOURCE.md
  if [ -f "$src" ]; then
    grep -F -- "\`$(basename "$f")\`" "$src" | grep -qF "$sum" || refuse "$src does not give $f the sha256 $sum"
  elif [ "$(dirname "$f")" = "$images" ]; then src="made here"
  else refuse "$f has no _SOURCE.md beside it"; fi
  media+="$f sha256 $sum $src"$'\n'
  drives+=(-drive "file=${f//,/,,},format=raw,if=ide,index=$i,media=cdrom,readonly=on,file.locking=off")
  i=$((i + 1))
done

[ -n "$run" ] || run=$main/runs/P2/$guest/$(date -u +%Y%m%dT%H%M%SZ)
mkdir -p "$(dirname "$run")"
mkdir "$run" || refuse "the record $run is there already"
echo "record: $run"

{ "$qemu" --version | head -1; echo "$qemu sha256 $(sha256 "$qemu")"; } > "$run/version.txt"
printf %s "$media" > "$run/media.txt"
if [ -n "$steps" ]; then cp "$steps" "$run/steps.json"; else echo '[]' > "$run/steps.json"; fi

# The disks, each through an overlay
overlays=()
finish() {
  if [ -d "$run/logs" ]; then
    for p in cmdline:command.txt trace.txt:trace.txt console.log:console.log monitor.txt:monitor.txt; do
      [ ! -f "$run/logs/run.${p%%:*}" ] || mv "$run/logs/run.${p%%:*}" "$run/${p##*:}"
    done
    rmdir "$run/logs" 2>/dev/null || true
  fi
  [ $keep -eq 1 ] || [ ${#overlays[@]} -eq 0 ] || rm -f "${overlays[@]}"
}
trap finish EXIT
: > "$run/disks.txt"
i=0
for f in ${disks[@]+"${disks[@]}"}; do
  mkdir -p "$images/overlays"
  o=$images/overlays/$guest-$(date -u +%Y%m%dT%H%M%SZ)-$$-$i.qcow2
  fmt=$("$install/bin/qemu-img" info --output=json "$f" | python3 -I -c 'import json, sys; print(json.load(sys.stdin)["format"])')
  overlays+=("$o")
  "$install/bin/qemu-img" create -q -f qcow2 -F "$fmt" -b "$f" "$o"
  echo "$f sha256 $(sha256 "$f") overlay $o" >> "$run/disks.txt"
  if [ "$machine" = g5 ]; then
    drives+=(-drive "file=${o//,/,,},format=qcow2,if=none,id=sata$i" -device "ide-hd,bus=sata.$i,drive=sata$i")
  else
    drives+=(-drive "file=${o//,/,,},format=qcow2,if=ide,index=$i,media=disk")
  fi
  i=$((i + 1))
done
# QEMU opens it for writing; a copy of a read-only file is read-only and would be left aside for an empty NVRAM
[ -z "$nvram" ] || { cp "$nvram" "$run/nvram.img"; chmod u+w "$run/nvram.img"; }

[ -n "$ssh" ] || ssh=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
printf 'machine %s: %s %s\naccelerator tcg\nssh 127.0.0.1:%s\n' "$machine" "$bin" "${opts[*]}" "$ssh" > "$run/machine.txt"

cmd=("$qemu" "${opts[@]}" -accel tcg -display none -serial stdio
  -monitor unix:@SOCK@,server,nowait -qmp unix:@QMP@,server=on,wait=off
  -device usb-tablet,edge-inset=15 -nic "user,model=sungem,${restrict}hostfwd=tcp:127.0.0.1:$ssh-:22"
  ${drives[@]+"${drives[@]}"} -boot "$boot" "$@")

# drive.py ends by itself once qemu has: a signal ends qemu, whose pid is in the trace
end_guest() {
  q=$(sed -n 's/^\[ *[0-9.]*\] qemu pid //p' "$run/logs/run.trace.txt" 2>/dev/null)
  [ -z "$q" ] || kill "$q" 2>/dev/null || true
}
trap end_guest INT TERM
stopped() { grep -qE '^\[ *[0-9.]+\] stopped: ' "$run/${1:-logs/run.trace.txt}" 2>/dev/null; }
(cd "$run" && DRIVE_OUT=$run exec python3 -I "$tools/drive.py" run "$secs" "$every" "$run/steps.json" -- "${cmd[@]}") &
driver=$!
rc=0
while kill -0 $driver 2>/dev/null; do
  sleep 1
  stopped || continue
  # a step did not succeed: the screen where it stopped, and the end, without waiting for --secs
  sock=$(sed -n 's/.* unix:\(.*\),server,nowait .*/\1/p' "$run/logs/run.cmdline")
  python3 -I "$tools/mon.py" "$sock" "screendump $run/screens/run_stopped.png -f png" >/dev/null 2>&1 || true
  end_guest
  break
done
wait $driver && rc=0 || rc=$?
trap - INT TERM
finish
trap - EXIT

[ $rc -eq 0 ] || { echo "run: drive.py exited $rc" >&2; exit 1; }
grep -qE '^\[ *[0-9.]+\] end, rc=0$' "$run/trace.txt" \
  || { echo "run: qemu failed: $(tail -1 "$run/trace.txt")" >&2; tail -5 "$run/console.log" >&2; exit 1; }
if stopped trace.txt; then
  echo "run: a step did not succeed:" >&2
  grep -E '^\[ *[0-9.]+\]   (TIMEOUT|FAILED)' "$run/trace.txt" | tail -1 >&2
  exit 1
fi
