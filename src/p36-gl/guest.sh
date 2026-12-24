# P36: what accel.sh, r300_guest.sh and opengl.sh share, read by them with `.`: a Leopard 10.5.4 on mac99 with the emulated Radeon 9700, on an
# overlay of the test's own, into which src/p36-accel's kext and 2D plug-in are put. No test by itself.
# The test sets repo and main (the checkout and the main checkout), record (the folder of its record) and tmp (one of its own).
base=$main/work/p2-guests/leopard-10.5.4.qcow2
sshconfig=$main/work/p2-guests/ssh/config
password=$main/work/p2-guests/ssh/password
for f in "$base" "$sshconfig" "$password"; do [ -s "$f" ] || { echo "$(basename "$0"): cannot read $f" >&2; exit 2; }; done
guest=$record/guest runner= port=

yes() { if "$@" > /dev/null 2>&1; then echo yes; else echo no; fi; }
guest_start() {
  port=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
  # the guest's clock starts at 9 in the morning: iCal's icon in the Dock shows the day, which must not change while the test runs
  "$repo/src/p4-cards/mac99_radeon.sh" "$base" "$guest" "$port" 43200 -- -rtc "base=$(date -u +%Y-%m-%dT17:00:00)" > "$record/runner.txt" 2>&1 &
  runner=$!
}
guest_end() {
  hang_up
  if [ -n "$runner" ]; then
    kill "$(cat "$guest/pid" 2>/dev/null)" 2>/dev/null || true
    wait "$runner" 2>/dev/null || true
  fi
  [ -n "${ACCEL_KEEP:-}" ] || rm -f "$guest/disk.qcow2"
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
  # six times as many, as they only end a test that hangs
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
  # shutdown and reboot wait for kextcache, on a busy host longer than the rest of the test takes; the system call does not, and
  # without a new cache the loader reads the kexts from their folder
  root 'sync; sync; (sleep 3; perl -e "syscall(55, 0)") > /dev/null 2>&1 < /dev/null &' > /dev/null 2>&1 || true
  hang_up
  waited 2400 anew && waited 1200 desktop
}
guest_restart() { # until the desktop is there again and on the display
  # Without a cache of the kexts a slow guest starts its window server before the display's driver is there. It then runs without a
  # display until the next start. That is Leopard's own order of starting and none of what is tested, so the guest is started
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
  python3 -I - "$guest/mon.sock" "$tmp/shot.ppm" <<'P' && magick "$tmp/shot.ppm" "$1"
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
still() { # picture: two screendumps two guest seconds apart that are the same, but for the clock
  shot "$1" || return 1
  ask 'sleep 2' || return 1
  shot "$tmp/again.png" && [ "$(other "$1" "$tmp/again.png" 1024x746+0+22)" -eq 0 ]
}
other() { # two pictures, region: how many pixels in 1000 are others
  magick "$1" "$2" -alpha off -crop "$3" +repage -compose difference -composite -separate -evaluate-sequence max \
    -threshold 5% -format '%[fx:ceil(1000*mean)]' info: 2>/dev/null || echo 1000
}
window() { # a Finder window, moved four times
  ask "osascript -e 'tell application \"Finder\"' -e 'close windows' -e 'open folder \"Applications\" of startup disk' \
    -e 'set bounds of window 1 to {60, 200, 660, 560}' -e 'delay 3' -e 'repeat with x in {100, 150, 220, 300}' \
    -e 'set position of window 1 to {x, 200}' -e 'delay 1' -e 'end repeat' -e 'end tell'" > /dev/null
}
