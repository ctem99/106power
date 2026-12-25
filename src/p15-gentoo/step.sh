#!/bin/bash
# P15: what drive.sh types on the install ISO's live system. A step runs apart from the console, so that it goes on when
# the line to it is lost; its output and exit code are read again from files. Logs are kept on the new boot partition
# (p15/), so that an install begun before a restart of the live system is taken up again.
# Usage: step.sh state          mounts an install begun earlier, then prints "state <step> <new|running|done|failed>"
#        step.sh disk           00-disk.sh --dry-run, then the selected disk as "disk <name>: <value>" lines
#        step.sh keep           copies the logs written so far to the new boot partition (after 00-disk.sh)
#        step.sh start <step>   starts <step>.sh (01 to 04)
#        step.sh wait <step>    prints the step's last line every five minutes until the step or a line typed here ends it
#        step.sh restart        unmounts the new install and restarts the machine
# Exit: 0 done, 1 failed, 2 usage, 3 refused, 4 ended by a line typed.
set -Euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

T=/mnt/gentoo
kept=$T/boot/p15
run=$p15_root/run
steps="00-disk 01-stage3 02-base 03-kernel 04-desktop"
target=0:2:2

refuse() { echo "REFUSED: $*"; exit 3; }
finished() { grep -qs "^$1 DONE " "$kept/$1".*.log "$p15_runs/$1".*.log; }
running() { [ -s "$run/$1.pid" ] && [ ! -e "$run/$1.exit" ] && kill -0 "$(cat "$run/$1.pid")" 2>/dev/null; }
part() { lsblk -nr -o KNAME,PARTN "/dev/$1" | awk -v n="$2" '$2 == n {print "/dev/" $1}'; }

# An install 00-disk.sh made is known by its log on the boot partition, which is looked at without writing to the disk.
take() {
  local k look found=
  mountpoint -q "$T" && return 0
  k=$(lsblk -dnr -o KNAME,HCTL | awk -v a="$target:" 'index($2, a) == 1 {print $1}')
  [ -n "$k" ] && [ -n "$(part "$k" 2)" ] || return 0
  look=$(mktemp -d)
  if mount -t ext4 -o ro,noload "$(part "$k" 2)" "$look" 2>/dev/null; then
    grep -qs "^00-disk DONE " "$look"/p15/00-disk.*.log && found=1
    umount "$look"
  fi
  rmdir "$look"
  [ -n "$found" ] || return 0
  mkdir -p "$T"
  mount "$(part "$k" 4)" "$T" && mkdir -p "$T/boot" && mount "$(part "$k" 2)" "$T/boot" && swapon "$(part "$k" 3)" &&
    echo "install at SCSI $target ($k) taken up again"
}

known() { case " $steps " in *" ${1:-} "*) ;; *) sed -n 's/^# \(Usage\)/\1/p' "$0" >&2; exit 2 ;; esac; }

case ${1:-} in
  state)
    take || exit 1
    for s in $steps; do
      if finished "$s"; then echo "state $s done"
      elif running "$s"; then echo "state $s running"
      elif [ -e "$run/$s.pid" ]; then echo "state $s failed"
      else echo "state $s new"; fi
    done
    ;;
  disk)
    out=$("$here/00-disk.sh" --dry-run 2>&1); code=$?
    printf '%s\n' "$out"
    [ $code -eq 0 ] || exit $code
    k=$(printf '%s\n' "$out" | sed -n 's/^dry run: selected \([^ ]*\) at SCSI .*/\1/p')
    [ -b "/dev/$k" ] || exit 1
    echo "disk name: $k"
    for c in HCTL MODEL SIZE; do
      echo "disk ${c,,}: $(lsblk -dnb -o $c "/dev/$k" | xargs)"
    done
    # lsblk leaves the serial number out where udev gives it only as the SCSI one
    echo "disk serial: $(udevadm info --query=property --name="/dev/$k" | sed -n 's/^ID_SCSI_SERIAL=//p;s/^ID_SERIAL_SHORT=//p' | head -n 1 | xargs)"
    echo "disk partitions: $(lsblk -nr -o PARTN,SIZE,FSTYPE,LABEL "/dev/$k" | awk '$1 ~ /^[0-9]+$/ && NF > 1 {$1 = $1; printf "%s%s", c, $0; c = "; "}')"
    ;;
  keep)
    mountpoint -q "$T/boot" || refuse "$T/boot is not mounted"
    mkdir -p "$kept" && cp -p -- "$p15_runs"/*.log "$kept/" && sync
    ;;
  start)
    s=${2:-}; known "$s"
    [ "$s" != 00-disk ] || refuse "00-disk.sh asks for the address and is run on the console"
    mountpoint -q "$T/boot" || refuse "$T/boot is not mounted"
    ! running "$s" || refuse "$s is running"
    ! finished "$s" || refuse "$s is done"
    if [ "$s" = 01-stage3 ]; then
      # what a 01-stage3.sh that was cut off left on the new root
      find "$T" -mindepth 1 -maxdepth 1 ! -name lost+found ! -name boot -exec rm -rf --one-file-system {} +
    fi
    mkdir -p "$run" "$kept"
    rm -f "$run/$s.exit"
    export P15_RUNS=$kept P15_AUTHORIZED_KEYS=$p15_root/authorized_keys
    # shellcheck disable=SC2016
    setsid bash -c '"$1/$2.sh" > "$3/$2.out" 2>&1; echo $? > "$3/$2.exit"' step "$here" "$s" "$run" < /dev/null > /dev/null 2>&1 &
    echo $! > "$run/$s.pid"
    echo "$s started"
    ;;
  wait)
    s=${2:-}; known "$s"
    next=0
    while running "$s"; do
      if read -r -t 5 _; then echo "$s goes on"; exit 4; fi
      if [ $SECONDS -ge $next ]; then
        line=$(tail -c 4000 "$run/$s.out" | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1 | tr -cd '[:print:]' | cut -c1-100)
        echo "$s $(date -u +%H:%M:%S): $line"
        next=$((SECONDS + 300))
      fi
    done
    if finished "$s"; then grep -h "^$s DONE " "$kept/$s".*.log | tail -n 1; exit 0; fi
    tail -n 30 "$run/$s.out" | tr -d '\r' | cut -c1-200
    echo "$s ended without its DONE line, exit $(cat "$run/$s.exit" 2>/dev/null || echo unknown); its log is in $kept"
    exit 1
    ;;
  restart)
    sync
    swapoff -a
    umount -R "$T" || umount -R -l "$T"
    sync
    reboot
    ;;
  *) sed -n 's/^# \(Usage\)/\1/p' "$0" >&2; exit 2 ;;
esac
