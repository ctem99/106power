#!/bin/bash
# P36: the Leopard 10.5.8 disk for qemu powernv8: work/p2-guests/leopard-10.5.8.qcow2 with src/p36-leopard/profile.sh as
# /private/var/root/.profile, put in over ssh while the guest runs on mac99 (src/p2-guests/run.sh). The base is only read;
# what is made is an overlay of it, work/p36/leopard-10.5.8-<sum of profile.sh>.qcow2 of the main checkout, read-only: boot
# overlays of it. One that is there already is taken as it is; an older profile's is left.
# Usage: src/p36-leopard/disk.sh       prints the path of the disk and nothing else on stdout; about five minutes the first time
# Record: runs/P2/leopard-10.5.8-profile/<UTC time>/ (run.sh's), with ssh.txt.
# Exits 0 when the disk is there; 1 when not; 2 on a usage error.
set -euo pipefail

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
profile=$here/profile.sh
disk=$main/work/p36/leopard-10.5.8-$(shasum -a 256 "$profile" | cut -c1-12).qcow2
fail() { echo "disk: $*" >&2; exit 1; }
[ ! -s "$disk" ] || { echo "$disk"; exit 0; }
mkdir -p "$main/work/p36"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36disk.XXXXXX")
runner=''
cleanup() {
  if [ -n "$runner" ] && kill -0 "$runner" 2>/dev/null; then kill "$runner"; wait "$runner" 2>/dev/null || true; fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

port=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
"$here/../p2-guests/run.sh" --disk leopard-10.5.8.qcow2 --isolated --keep --secs 3600 --ssh "$port" leopard-10.5.8-profile \
  -- -icount shift=auto > "$tmp/run.txt" 2>&1 &
runner=$!
secret=$main/work/p2-guests/ssh/password
guest() { ssh -F "$main/work/p2-guests/ssh/config" -o ConnectTimeout=60 -o ServerAliveInterval=30 -p "$port" leopard "$@"; }
until guest true 2> /dev/null; do
  kill -0 "$runner" 2>/dev/null || { cat "$tmp/run.txt" >&2; fail "the guest ended before it answered"; }
  sleep 5
done
record=$(sed -n 's/^record: //p' "$tmp/run.txt")
{ cat "$secret"; echo; } > "$tmp/secret"          # sudo -S takes a line
{
  guest 'cat > /tmp/profile' < "$profile"
  guest 'sudo -k; sudo -S -p "" sh -c "install -o root -g wheel -m 644 /tmp/profile /private/var/root/.profile && rm /tmp/profile &&
    ls -l /private/var/root/.profile && cksum < /private/var/root/.profile; ls -a /private/var/root; diskutil list; sync"' < "$tmp/secret"
} > "$record/ssh.txt" 2>&1 || { cat "$record/ssh.txt" >&2; fail "the profile was not put in"; }
grep -qx "$(cksum < "$profile")" "$record/ssh.txt" || fail "the profile arrived otherwise: $record/ssh.txt"
guest 'sudo -k; sudo -S -p "" shutdown -h now' < "$tmp/secret" >> "$record/ssh.txt" 2>&1 || true
wait "$runner" || { cat "$tmp/run.txt" >&2; fail "the guest did not end well"; }
runner=''
grep -q 'end, rc=0' "$record/trace.txt" || fail "the guest did not shut down: $record/trace.txt"
overlay=$(sed -n 's/^.* overlay //p' "$record/disks.txt")
chmod 444 "$overlay"
mv "$overlay" "$disk"
echo "$disk sha256 $(shasum -a 256 "$disk" | cut -d' ' -f1)" >> "$record/disks.txt"
echo "$disk"
