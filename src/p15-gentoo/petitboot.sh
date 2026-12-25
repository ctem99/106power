# P15: run in petitboot's shell (BusyBox) by drive.sh, which serves it with lines before it that set url (where the files
# are served), kernel_sum and initrd_sum. Starts the first boot entry of the new install when 04-desktop.sh is done on it,
# else the install ISO's live system, fetched over the internet network. That needs no medium: image.squashfs lies in the
# initrd before the ISO's own archive, and genkernel's init takes the file named by loop= from its own root when it is there.
# Usage: sh petitboot.sh [install]     (install: waits for the new install's disk, starts nothing else)

start() {
  what=$1; shift
  echo "p15: starting $what"
  if ! kexec -l "$@" 2>/dev/null && ! kexec -s "$@"; then
    echo "p15: not started, kexec did not load $what"
    exit 1
  fi
  sync
  kexec -e 2>/dev/null || kexec -e -f
}

fetch() {
  wget -q -O "/tmp/$1" "$url/$1" && echo "$2  /tmp/$1" | sha256sum -c && return
  echo "p15: not started, $url/$1 did not come whole"
  exit 1
}

install() {
  for d in /var/petitboot/mnt/dev/*; do
    grep -qs '^04-desktop DONE ' "$d"/p15/04-desktop.*.log || continue
    eval "$(awk '
      $1 == "linux" && !l { l = 1; k = $2; $1 = $2 = ""; sub(/^ +/, ""); printf "kernel=\047%s\047 opts=\047%s\047 ", k, $0 }
      $1 == "initrd" && l { printf "initrd=\047%s\047", $2; exit }
      $1 == "}" && l { exit }' "$d/grub/grub.cfg")"
    [ -n "$kernel" ] && start "install $kernel" ${initrd:+--initrd="$d$initrd"} --append="$opts" "$d$kernel"
  done
  return 1
}

kernel= initrd= opts=
install
if [ "$1" = install ]; then
  n=0
  while [ $n -lt 100 ]; do sleep 3; n=$((n + 1)); install; done
  echo "p15: not started, no disk with a finished install seen"
  exit 1
fi
fetch kernel "$kernel_sum"
fetch initrd "$initrd_sum"
start "live system" --initrd=/tmp/initrd --append="looptype=squashfs loop=/image.squashfs cdroot console=hvc0" /tmp/kernel
