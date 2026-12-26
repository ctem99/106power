#!/bin/bash
# Starts Leopard 10.5.4 on mac99 with the emulated Radeon 9700 (src/p4-cards/mac99_radeon.sh), on an overlay of its own, with
# src/p36-accel's kext and 2D plug-in and build.sh's RadeonAccelGL.bundle in place of Apple's drivers, which stay installed.
# The programs of programs/ (DrawSpeed, GLWindow, BehindDock) are put into the guest's folder made/. When the desktop is there
# the command to reach the guest is printed, screen.png is taken, and the guest runs until it is shut down or this is ended.
# Usage: src/p36-gl/guest.sh [apple] [g5]
#   apple                 the unchanged system with the programs alone, to compare with
#   g5                    Leopard 10.5.8 on the G5 machine (src/p2-guests/run.sh --machine g5) with the card in its AGP slot and 64 MiB,
#                         under the firmware of g5-firmware.sh; GLWindow64, the ppc64 one, is with the programs
#   P4_INSTALL=<folder>   a QEMU of src/p16-qemu/build.sh with card-system-blit in its series; default the project's
#   GUEST_KEEP=1          the overlay stays in the record
# Record: the main checkout's runs/P36/guest/<UTC time>/: build.txt, runner.txt, restarts.txt, screen.png, guest/.
# Exits 0 when the guest ended after its desktop was there; 1 when a step fails; 2 on a usage or read error.
set -euo pipefail

kind=ours machine=g4
case "$*" in '') ;; apple) kind=apple ;; g5) machine=g5 ;; 'apple g5') kind=apple machine=g5 ;; *) sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)")
command -v magick > /dev/null || { echo "guest: no magick" >&2; exit 2; }
record=$main/runs/P36/guest/$(date -u +%Y%m%dT%H%M%SZ)
base=$main/work/p2-guests/leopard-10.5.4.qcow2
[ $machine = g4 ] || base=$main/work/p2-guests/leopard-g5-10.5.8.qcow2
sshconfig=$main/work/p2-guests/ssh/config
password=$main/work/p2-guests/ssh/password
for f in "$base" "$sshconfig" "$password"; do [ -s "$f" ] || { echo "$(basename "$0"): cannot read $f" >&2; exit 2; }; done
guest=$record/guest runner= port=

guest_start() {
  port=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
  if [ $machine = g5 ]; then
    # with 128 MiB the firmware stops; without bus= the card is on the HyperTransport bus, where the kernel does not get to the desktop
    FAST_INSTALL=${P4_INSTALL:-} "$repo/src/p2-guests/run.sh" --machine g5 --secs 43200 --isolated ${GUEST_KEEP:+--keep} --ssh "$port" \
      --nvram "${base%.qcow2}.nvram.img" --disk "$base" --record "$guest" gl64 -- -icount shift=auto -vga none \
      -bios "$firmware/openbios-ppc-g5" -L "$firmware" -device ati-radeon-9700,bus=pci.0,addr=10.0,vgamem_mb=64,renderer=metal,romfile= \
      -rtc "base=$(date -u +%Y-%m-%dT17:00:00)" > "$record/runner.txt" 2>&1 &
    runner=$!
    return
  fi
  # the guest's clock starts at 9 in the morning: iCal's icon in the Dock shows the day, which must not change meanwhile
  "$repo/src/p4-cards/mac99_radeon.sh" "$base" "$guest" "$port" 43200 -- -rtc "base=$(date -u +%Y-%m-%dT17:00:00)" > "$record/runner.txt" 2>&1 &
  runner=$!
}
guest_end() {
  hang_up
  if [ -n "$runner" ]; then
    if [ $machine = g5 ]; then kill "$runner"; else kill "$(cat "$guest/pid" 2>/dev/null)"; fi 2>/dev/null || true
    wait "$runner" 2>/dev/null || true
  fi
  [ -n "${GUEST_KEEP:-}" ] || rm -f "$guest/disk.qcow2"
}
# One connection carries all that is asked until the next start: on a busy host the guest takes minutes for a new one's keys, and its
# sshd gives up after two
ask() {
  ssh -F "$sshconfig" -o ConnectTimeout=60 -o ServerAliveInterval=30 -o ServerAliveCountMax=10 -o ControlMaster=auto -o ControlPersist=yes \
    -o ControlPath="$tmp/ssh" -p "$port" leopard "$@" 2> /dev/null
}
hang_up() { ssh -F "$sshconfig" -o ControlPath="$tmp/ssh" -O exit leopard > /dev/null 2>&1 || true; }
root() { { cat "$password"; echo; } | ask "sudo -k; sudo -S -p '' sh -c '$1'"; }
waited() { # seconds, command: until it holds or the guest ends. The seconds are those of a free host; one with other work is given
  # six times as many, as they only end a guest that hangs
  local end=$((SECONDS + 6 * $1)); shift
  until "$@"; do
    [ $SECONDS -lt $end ] && kill -0 "$runner" 2>/dev/null || return 1
    sleep 5
  done
}
desktop() { local p; p=$(ask 'ps axc -o command') || return 1; for x in Finder Dock WindowServer; do grep -qx "$x" <<< "$p" || return 1; done; }
guest_install() { # folder with the kext, the plug-in, RadeonAccelGL.bundle if it is there and the programs named after it: into the guest's
  # made/, all but the programs installed. Spotlight is turned off for good: on a busy host its indexing held up kextcache for hours
  local from=$1 drivers="RadeonAccel.kext RadeonAccelGA.plugin"; shift
  [ ! -d "$from/RadeonAccelGL.bundle" ] || drivers="$drivers RadeonAccelGL.bundle"
  root 'launchctl unload -w /System/Library/LaunchDaemons/com.apple.metadata.mds.plist' > /dev/null 2>&1 || true
  tar -C "$from" -cf - $drivers "$@" | ask 'mkdir -p made && cd made && tar xf -' &&
    root "cd made && chown -R root:wheel $drivers && chmod -R go-w $drivers && (cd /System/Library/Extensions && rm -rf $drivers) && mv $drivers /System/Library/Extensions && touch /System/Library/Extensions"
}
started=
anew() { local now; now=$(ask 'sysctl -n kern.boottime') && [ -n "$now" ] && [ "$now" != "$started" ]; }
display() { ask 'ioreg -l -w 0 -r -c IOFramebuffer' | grep -q IOFramebufferUserClient; }
restarted() { # one start of the guest, until the desktop is there again
  started=$(ask 'sysctl -n kern.boottime') && [ -n "$started" ] || return 1
  # shutdown and reboot wait for kextcache, on a busy host very long; the system call does not, and
  # without a new cache the loader reads the kexts from their folder
  root 'sync; sync; (sleep 3; perl -e "syscall(55, 0)") > /dev/null 2>&1 < /dev/null &' > /dev/null 2>&1 || true
  hang_up
  waited 2400 anew && waited 1200 desktop
}
guest_restart() { # until the desktop is there again and on the display
  # Without a cache of the kexts a slow guest starts its window server before the display's driver is there. It then runs without a
  # display until the next start. That is Leopard's own order of starting and no fault of the drivers, so the guest is started
  # again, once its cache is made or 20 minutes have gone, three times at most; restarts.txt tells how often.
  local n
  for n in 1 2 3; do
    restarted || return 1
    if waited 120 display; then echo "start $n: the window server has the display" >> "$record/restarts.txt"; return 0; fi
    echo "start $n: the window server runs without a display" >> "$record/restarts.txt"
    [ $n = 3 ] || waited 1200 ask '[ /System/Library/Extensions.mkext -nt /System/Library/Extensions ]' || true
  done
  return 1
}
shot() { # picture
  local sock=$guest/mon.sock
  [ $machine = g4 ] || sock=$guest/logs/run.sock
  python3 -I - "$sock" "$tmp/shot.ppm" <<'P' && magick "$tmp/shot.ppm" "$1"
import os, socket, sys, time
path = sys.argv[2]
if os.path.exists(path):
    os.unlink(path)
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.settimeout(60)
def prompt():
    got = b''
    while not got.endswith(b'(qemu) '):
        got += s.recv(65536)
prompt()
s.sendall(b'screendump "%s"\n' % path.encode())
prompt()
P
}
exec 3>&2        # what the user sees while the builds write into build.txt
fail() { echo "guest: $*; record: $record" >&3; exit 1; }

mkdir -p "$(dirname "$record")"
mkdir "$record"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36g.XXXXXX")        # short: a unix socket path has at most 104 bytes
cleanup() { guest_end; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM

mkdir "$tmp/made"
programs=(DrawSpeed GLWindow BehindDock)
{
  for p in "${programs[@]}"; do "$here/programs/build.sh" "$tmp/made/$p" "$here/programs/$p.m" || fail "$p does not build"; done
  if [ $machine = g5 ]; then
    "$here/programs/build.sh" "$tmp/made/GLWindow64" "$here/programs/GLWindow.m" ppc64 || fail "GLWindow64 does not build"
    programs+=(GLWindow64)
    firmware=$("$here/g5-firmware.sh") || fail "the G5's firmware does not build"
  fi
  if [ "$kind" = ours ]; then
    "$repo/src/p36-accel/build.sh" "$tmp/made" || fail "the kext does not build"
    bundle=$("$here/build.sh" bundle fat | tail -1) && [ -d "$bundle" ] || fail "the bundle does not build"
    cp -R "$bundle" "$tmp/made/RadeonAccelGL.bundle"
  fi
} > "$record/build.txt" 2>&1

guest_start
waited 2400 desktop || fail "no desktop"
if [ "$kind" = ours ]; then
  guest_install "$tmp/made" "${programs[@]}" || fail "the drivers are not installed"
  guest_restart || fail "no desktop with the project's drivers"
else
  tar -C "$tmp/made" -cf - "${programs[@]}" | ask 'mkdir -p made && cd made && tar xf -' || fail "the programs are not in the guest"
fi
shot "$record/screen.png" || fail "no picture"
echo "the desktop is there; record: $record"
echo "ssh -F $sshconfig -p $port leopard"
wait "$runner" || true
runner=
