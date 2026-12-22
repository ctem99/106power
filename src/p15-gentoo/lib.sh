# P15: shared helpers of the install scripts in src/p15-gentoo/ (sourced, not run).
# p15_start <name> sends the script's output to runs/P15/<name>.<UTC time>.log as well as to the terminal; the folder is
# runs/P15/ two levels above this one (the checkout or the folder the scripts were brought in), or P15_RUNS when set.
# p15_refuse <text> stops with exit 3; p15_write <path> writes its standard input to <path>, refusing content with a "#"
# line and logging the file's former content first, so that no file is written over unread.

p15_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
p15_runs=${P15_RUNS:-$p15_root/runs/P15}
p15_name=

p15_start() {
  p15_name=$1
  mkdir -p "$p15_runs"
  p15_log=$p15_runs/$p15_name.$(date -u +%Y%m%dT%H%M%SZ).log
  exec 3>&1 4>&2
  exec > >(tee -a "$p15_log") 2>&1
  p15_tee=$!
  trap 'p15_failed $LINENO "$BASH_COMMAND"' ERR
  echo "== $p15_name start $(date -u +%Y-%m-%dT%H:%M:%SZ), log $p15_log"
}

p15_failed() {
  echo "$p15_name FAILED at line $1: $2"
}

p15_refuse() {
  echo "REFUSED: $*"
  p15_close
  exit 3
}

p15_done() {
  echo "$p15_name DONE $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  p15_close
}

p15_close() {
  trap - ERR
  exec 1>&3 2>&4 3>&- 4>&-
  wait "$p15_tee" 2>/dev/null || true
}

p15_write() {
  local path=$1 content old
  content=$(cat)
  if printf '%s\n' "$content" | grep -qE '^[[:space:]]*#'; then
    p15_refuse "content for $path has a # line"
  fi
  if [ -e "$path" ] || [ -L "$path" ]; then
    if ! old=$(cat -- "$path"); then
      echo "cannot read $path, not writing over it"
      return 1
    fi
    echo "-- former $path:"
    printf '%s\n' "$old"
  else
    echo "-- $path is new"
  fi
  mkdir -p "$(dirname "$path")"
  printf '%s\n' "$content" > "$path"
  echo "-- written $path:"
  cat -- "$path"
}
