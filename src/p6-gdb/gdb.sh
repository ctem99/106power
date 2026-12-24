#!/bin/bash
# Starts the cross gdb 18.1 for powerpc64-linux-gnu on a ppc xnu kernel running in QEMU, with the kernel's function
# names (names.py) and the commands xnu-where, xnu-panic and xnu-regs (xnu.py).
#
#   gdb.sh <port> <kernel> [gdb's arguments]
#
# <port>: the TCP port on this Mac of QEMU's gdb stub (`-gdb tcp:127.0.0.1:<port>`, or 1234 with `-s`); attaching
# stops the machine. <kernel>: the ppc mach_kernel the machine runs, 32-bit or 64-bit, thin or fat; of a 64-bit one the
# offsets of its structures come from its build's assym.s (names.py's head). Further arguments go to gdb after
# the attach, so `-batch -x <script>` runs a script. Breakpoints in the kernel: `hbreak <function>`.
# Exits with gdb's status; 2 on wrong arguments, a missing tool or a port nobody listens on, 1 when the kernel
# has no names to give.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
if [ $# -lt 2 ] || [[ ! $1 =~ ^[0-9]+$ ]]; then
  echo "usage: gdb.sh <port> <kernel> [gdb's arguments]" >&2; exit 2
fi
port=$1; kernel=$2; shift 2

# Host builds by architecture (/Volumes/osport/common/docs/Notes.md "Host")
case $(uname -m) in
  arm64)  gdb=/Volumes/osport/common/gdb-ppc64-arm64/bin/powerpc64-linux-gnu-gdb ;;
  x86_64) gdb=/Volumes/osport/common/gdb-ppc64/bin/powerpc64-linux-gnu-gdb ;;
  *) echo "gdb.sh: no host build for $(uname -m)" >&2; exit 2 ;;
esac
[ -x "$gdb" ] || { echo "gdb.sh: not found or not executable: $gdb" >&2; exit 2; }
nc -z 127.0.0.1 "$port" 2>/dev/null || { echo "gdb.sh: nobody listens on TCP port $port" >&2; exit 2; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6gdb.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
python3 -I "$here/names.py" "$kernel" "$tmp/kernel.elf" "$tmp/layout.gdb"

# No shared libraries or system calls of Linux are looked for in the kernel (osabi none). A QEMU that this Mac keeps waiting can
# answer late; after gdb's own 2 s it would take an answer for that of a later question, and leave the machine stopped.
"$gdb" -nx -q -iex 'set osabi none' -iex 'set remotetimeout 600' -iex 'set pagination off' -iex 'set confirm off' \
  -iex 'set print asm-demangle on' -ex "file $tmp/kernel.elf" -ex "source $tmp/layout.gdb" -ex "source $here/xnu.py" \
  -ex "target remote 127.0.0.1:$port" "$@"
