#!/bin/bash
# P15 step 5: the record of the new install, run on the booted new install, not on the install ISO's live system:
# refuses unless the running kernel is one of 03-kernel.sh's (release ending in -s822-64k or -s822-4k). Writes
# runs/P15/<UTC time>/ under the work directory (the folder two levels above this one, or P15_RUNS):
#   uname-a.txt                  uname -a
#   cmdline.txt                  /proc/cmdline, the kernel options
#   lsmod-kvm.txt                the kvm lines of lsmod
#   qemu-system-ppc-version.txt  qemu-system-ppc --version
#   id-user.txt                  id user
#   stage3-sha256.txt            the stage3's sha256 and name from the "sha256 OK" line of 01-stage3.sh's newest log
#                                (01-stage3.sh deletes the stage3 after unpacking it)
#   logs/                        the logs of 00-04 (runs/P15/0[0-4]-*.log, copied there by 02-04.sh)
# Each item is written even when another fails. Fails (exit 1) when a command fails, when no kvm_pr line is among the
# kvm lines, when a step of 00-04 has no log with its DONE line, or when the stage3's sha256 differs from 01-stage3.sh's
# STAGE3_SHA256. Run as user or as root; as root the record is given to user, as 02-04.sh do with runs/.
# Usage: 05-record.sh (no arguments). P15_CMDLINE=<file> reads the kernel options from <file> in place of /proc/cmdline
# (tests/p15/scripts.sh record). Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

PATH=$PATH:/usr/local/sbin:/usr/sbin:/sbin
cmdline=${P15_CMDLINE:-/proc/cmdline}
steps="00-disk 01-stage3 02-base 03-kernel 04-desktop"

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
p15_start 05-record
release=$(uname -r)
case $release in
  *-s822-64k|*-s822-4k) echo "running kernel $release" ;;
  *) p15_refuse "running kernel $release is not one of 03-kernel.sh's (-s822-64k, -s822-4k): boot the new install first" ;;
esac
want_sha=$(sed -n 's/^STAGE3_SHA256=//p' "$here/01-stage3.sh")
[ -n "$want_sha" ] || p15_refuse "no STAGE3_SHA256 in $here/01-stage3.sh"

rec=$p15_runs/$(date -u +%Y%m%dT%H%M%SZ)
[ ! -e "$rec" ] || p15_refuse "$rec exists already"
mkdir -p "$rec/logs"
echo "record folder $rec"
failed=0
bad() { echo "FAILED: $*"; failed=1; }

item() {
  local out=$1; shift
  if "$@" > "$rec/$out" 2>&1; then
    echo "-- $out ($*):"
  else
    bad "$* exited $? (output in $out)"
  fi
  cat -- "$rec/$out"
}
# shellcheck disable=SC2329  # called through item
kvm_lines() {
  local all
  all=$(lsmod) || return 1
  grep -E '^kvm' <<< "$all" || { echo "no kvm module loaded"; return 1; }
}

item uname-a.txt uname -a
item cmdline.txt cat -- "$cmdline"
item lsmod-kvm.txt kvm_lines
grep -q '^kvm_pr ' "$rec/lsmod-kvm.txt" || bad "no kvm_pr among the kvm modules (load it as root: modprobe kvm_pr)"
item qemu-system-ppc-version.txt qemu-system-ppc --version
item id-user.txt id user

for f in "$p15_runs"/0[0-4]-*.log; do
  if [ -f "$f" ]; then cp -p -- "$f" "$rec/logs/"; fi
done
for s in $steps; do
  found=$(grep -ls "^$s DONE " "$p15_runs/$s".*.log | tail -n 1) || true
  if [ -n "$found" ]; then echo "$s DONE in $(basename "$found")"; else bad "no log of $s with its DONE line in $p15_runs"; fi
done
echo "-- logs/:"
ls -l "$rec/logs"

sha_line=
for f in "$p15_runs"/01-stage3.*.log; do
  [ -f "$f" ] || continue
  l=$(grep -E '^sha256 OK [0-9a-f]{64} ' "$f" | tail -n 1) || continue
  sha_line=${l#sha256 OK }
done
if [ -n "$sha_line" ]; then
  printf '%s\n' "$sha_line" > "$rec/stage3-sha256.txt"
  echo "-- stage3-sha256.txt:"
  cat -- "$rec/stage3-sha256.txt"
  [ "${sha_line%% *}" = "$want_sha" ] || bad "stage3 sha256 ${sha_line%% *} is not 01-stage3.sh's $want_sha"
else
  echo "no sha256 OK line in a 01-stage3 log" > "$rec/stage3-sha256.txt"
  bad "no sha256 OK line in a log of 01-stage3 in $p15_runs"
fi

if [ $failed -ne 0 ]; then
  echo "05-record FAILED: the record in $rec is incomplete"
  p15_close
else
  p15_done
fi
cp -p -- "$p15_log" "$rec/"
if [ "$(id -u)" -eq 0 ] && id user > /dev/null 2>&1; then
  chown -R user:user "$rec" "$p15_log"
fi
exit $failed
