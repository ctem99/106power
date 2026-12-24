#!/bin/bash
# Boots a kernel, 32-bit or 64-bit, on qemu powernv8 as tools/fast/boot.sh does and says which functions it ran last and which it reached at all.
#
#   trace.sh [--until <function>|<0x address>] [--last <n>] [--cost] [--record <folder>] [<option of tools/fast/boot.sh> ...]
#            <kernel> [<option of tools/fast/boot.py> ...]
#
# QEMU's plugins execlog and drcov (src/p16-qemu/plugins.sh builds them for the QEMU that is used) watch the kernel's code
# from its first instruction on: not the firmware's, not that of programs, whose addresses are the same. The run ends where
# boot.py ends it (its head), or before the instruction at --until runs for the first time: "--until panic" names what
# led to a panic, which the machine's end does not, since a kernel that has panicked goes on running.
#   --last <n>    how many instructions of each processor are kept, in memory, 8 bytes each, raised to a power of two (default 1000000);
#                 nothing is written to the disk while the guest runs
#   --cost        boots once more without the plugins and writes what they cost into cost.txt (with --until a plugin that watches
#                 that one instruction ends the second boot at the same place)
#   --drivers, --disk, --args, --qemu   boot.sh's; FAST_INSTALL: another QEMU than the fork's, work/p16-qemu/<architecture>/install
# Records in <folder>, or the main checkout's runs/P6/trace/<UTC time>/:
#   last.txt          the last functions, the oldest first: how many instructions each ran at a stretch and from where; a loop once
#   instructions.txt  the last 1000 instructions, with their places
#   coverage.txt      each function of the kernel: reached or not, how much of it ran, its source file where <kernel>.sys lies
#                     beside the kernel (src/p6-xnu/build.sh leaves it there)
#   cost.txt, trace.txt (this script's commands), boot/ and with --cost boot-without/ (boot.sh's records)
# Kernel extensions are "outside the kernel", without names. Exits 0 when the texts are made and --until, if given, was reached,
# whatever became of the boot (boot/report.txt); 1 when not; 2 on a usage or read error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
export FAST_INSTALL=${FAST_INSTALL:-$main/work/p16-qemu/$(uname -m)/install}
until=- last=1000000 cost='' out='' more='' pass=()

fail() { echo "trace.sh: $*" >&2; exit 2; }
while [ $# -gt 0 ]; do
  case $1 in
    --cost) cost=1; shift; continue ;;
    --until | --last | --record | --qemu | --drivers | --disk | --args) [ $# -ge 2 ] || fail "$1 needs a value" ;;
    -*) fail "unknown option $1" ;;
    *) break ;;
  esac
  case $1 in --until) until=$2 ;; --last) last=$2 ;; --record) out=$2 ;; --qemu) more=$2 ;; *) pass+=("$1" "$2") ;; esac
  shift 2
done
[ $# -ge 1 ] || { sed -n '4,5p' "$0" | cut -c3- >&2; exit 2; }
kernel=$1; shift
[ -s "$kernel" ] || fail "cannot read $kernel"
[[ $last =~ ^[1-9][0-9]{0,8}$ ]] && [ "$last" -le $((1 << 28)) ] || fail "--last takes 1 to $((1 << 28))"

plan=$(python3 -I "$here/trace.py" plan "$kernel" "$until")
read -r entry from to stop <<< "$plan"
plugins=$("$root/src/p16-qemu/plugins.sh" "$FAST_INSTALL")
[ -n "$out" ] || out=$main/runs/P6/trace/$(date -u +%Y%m%dT%H%M%SZ)
[ ! -e "$out/boot" ] || fail "$out has a trace already"
mkdir -p "$out"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6trace.XXXXXX")
[[ $tmp$plugins != *[\ ,]* ]] || fail "a space or a comma in $tmp or $plugins"           # QEMU's options are split there
pid=''
cleanup() {
  if [ -n "$pid" ] && kill -0 "$pid" 2> /dev/null; then kill "$pid"; wait "$pid" 2> /dev/null || true; fi     # boot.sh ends its qemu
  rm -rf "$tmp"
}
trap cleanup EXIT
"$root/src/p36-leopard/layer.sh" "$tmp/layer.txt" > /dev/null \
  || { cat "$tmp/layer.txt" >&2; fail "the firmware layer does not build"; }              # here, so that --cost does not count it
trap 'exit 1' INT TERM

boot() { # record's name, QEMU's arguments, boot.py's options
  local name=$1 arguments=$2; shift 2
  local command=("$root/tools/fast/boot.sh" --record "$out/$name" ${pass[@]+"${pass[@]}"} --qemu "$arguments" "$kernel" "$@")
  { printf '%q ' "${command[@]}"; echo; } >> "$out/trace.txt"
  python3 -I "$here/trace.py" timed "$tmp/$name.time" "${command[@]}" > "$tmp/$name.said" 2>&1 &
  pid=$!
  wait "$pid" || true
  pid=''
  [ -s "$out/$name/report.txt" ] || { cat "$tmp/$name.said" >&2; echo "trace.sh: no boot, see $out/$name" >&2; exit 1; }
}
watch=begin=$entry,range=$from-$to,supervisor=on
log="-d plugin -D"
boot boot "$more $log $tmp/execlog -plugin $plugins/drcov.so,filename=$tmp/drcov,$watch -plugin $plugins/execlog.so,last=$last,$watch$(
  [ "$until" = - ] || echo ",until=$stop")" "$@"
python3 -I "$here/trace.py" texts "$kernel" "$tmp/execlog" "$tmp/drcov" "$out" > "$tmp/reached" || { cp "$tmp/execlog" "$out/" 2> /dev/null; exit 1; }

if [ -n "$cost" ]; then
  alone=$more
  [ "$until" = - ] || alone="$more $log $tmp/none -plugin $plugins/execlog.so,last=1,begin=$entry,range=${stop#0x}-$(printf %x $((stop + 4))),supervisor=on,until=$stop"
  boot boot-without "$alone" "$@"
  for name in boot boot-without; do
    printf '%-7s the plugins: %s\n' "$([ $name = boot ] && echo with || echo without)" "$(cat "$tmp/$name.time")"
  done > "$out/cost.txt"
fi
[ "$until" = - ] || grep -q '^until: reached$' "$tmp/execlog" || { echo "trace.sh: $until was not reached: $out"; exit 1; }
tail -20 "$out/last.txt" | cut -c1-160
cat "$tmp/reached" ${cost:+"$out/cost.txt"}
echo "record: $out"
