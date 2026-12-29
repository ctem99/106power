#!/bin/bash
# P7: the rehearsal of first.sh on this Mac: the same command against bench.py, a powernv8 of QEMU behind a service processor that the
# same ipmitool switches and whose console it carries. Its firmware starts petitboot's own Linux (op-build v2.7); it has a network card in
# QEMU's own network, where this Mac is 10.0.2.2, and no disk.
# Usage: src/p7-first/rehearse.sh [-p <processors>] [-m <memory>] [-q "<QEMU arguments>"] [-b "<options of bench.py>"] [-- <option of first.sh> ...]
#   -p  QEMU's -smp (10,sockets=1,cores=10,threads=1)     -m  its -m (8G)
#   REHEARSE_LID=<file>    another skiboot         REHEARSE_IMAGE=<file>  another petitboot
#   REHEARSE_QEMU=<file>   another QEMU than the project's fork
# The record is first.sh's, with bench/ beside: bench.txt (what the service processor was asked) and qemu.txt.
# Exits as first.sh does.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
smp=10,sockets=1,cores=10,threads=1 memory=8G more=() options=()
while getopts p:m:q:b: o; do
  case $o in
    p) smp=$OPTARG ;;
    m) memory=$OPTARG ;;
    q) read -ra more <<< "$OPTARG" ;;
    b) read -ra options <<< "$OPTARG" ;;
    *) sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2 ;;
  esac
done
shift $((OPTIND - 1))
[ "${1:-}" != -- ] || shift
case $(uname -m) in
  arm64) brew=/opt/homebrew ;;
  x86_64) brew=/usr/local ;;
  *) echo "rehearse: no host build for $(uname -m)" >&2; exit 2 ;;
esac
qemu=${REHEARSE_QEMU:-$main/work/p16-qemu/$(uname -m)/install/bin/qemu-system-ppc64}
lid=${REHEARSE_LID:-$brew/share/qemu/skiboot.lid}
image=${REHEARSE_IMAGE:-/Volumes/osport/resources/tools/ibmpower/op-build-releases/v2.7/zImage.epapr}
for f in "$qemu" "$lid" "$image"; do [ -s "$f" ] || { echo "rehearse: cannot read $f" >&2; exit 2; }; done

python=$main/work/p7/venv/bin/python
if [ ! -x "$python" ] || ! "$python" -c 'import pyghmi' 2> /dev/null; then
  python3 -m venv "$main/work/p7/venv"
  "$main/work/p7/venv/bin/pip" install -q pyghmi==1.6.20
fi

record=$main/runs/P7/first/$(date -u +%Y%m%dT%H%M%SZ)-qemu
port=$(python3 -I -c 'import socket; s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p7bench.XXXXXX")        # short: a unix socket path has at most 104 bytes on macOS
bench=''
end() {
  if [ -n "$bench" ]; then kill "$bench" 2> /dev/null || true; wait "$bench" 2> /dev/null || true; fi
  mkdir -p "$record/bench"
  cp "$tmp"/bench/*.txt "$record/bench/" 2> /dev/null || true
  rm -rf "$tmp"
}
trap end EXIT
trap 'exit 1' INT TERM
printf '#!/bin/sh\nexec ipmitool -I lanplus -C 3 -H 127.0.0.1 -p %s -U bench -P bench "$@"\n' "$port" > "$tmp/ipmi"
chmod +x "$tmp/ipmi"
"$python" "$here/bench.py" --port "$port" ${options[@]+"${options[@]}"} "$tmp/bench" -- "$qemu" -M powernv8 -m "$memory" -smp "$smp" \
  -bios "$lid" -kernel "$image" -append 'console=tty0 console=hvc0 quiet nowatchdog' -vga none -display none -net none -monitor none \
  -device e1000e,netdev=lan,bus=pcie.1,addr=0 -netdev user,id=lan ${more[@]+"${more[@]}"} 2> "$tmp/python.txt" &
bench=$!
until [ -e "$tmp/bench/ready" ]; do
  kill -0 "$bench" 2> /dev/null || { cat "$tmp/python.txt" >&2; exit 1; }
  sleep 0.2
done
"$here/first.sh" --ipmi "$tmp/ipmi" --serve 10.0.2.2 --slow 10 --record "$record" "$@"
