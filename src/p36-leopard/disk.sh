#!/bin/bash
# P36: the Leopard 10.5.8 disk for qemu powernv8: work/p2-guests/leopard-10.5.8.qcow2 with src/p36-leopard/profile.sh as
# /private/var/root/.profile, put in over ssh while the guest runs on mac99 (src/p2-guests/run.sh). The base is only read;
# what is made is an overlay of it, work/p36/leopard-10.5.8-<sum of profile.sh>.qcow2 of the main checkout, read-only: boot
# overlays of it. One that is there already is taken as it is; an older profile's is left.
# With --kernel64 it is the disk for the 64-bit kernel: src/p20-kextd's kextd, kextload, kextunload and kextstat take the
# place of Mac OS X's own, which that kernel does not answer, and so does its program of System Profiler's Extensions list,
# which shows what that kernel has loaded; kextd's service gets the port over which that kernel asks it (service below);
# work/p36/leopard-10.5.8-64-<sum of profile.sh, of the programs' sources and of those changes>-<sum of the kexts>.qcow2. The
# kexts are those Leopard's programs load by their path in /System/Library/Extensions (extensions below), where Apple's have
# no code for that kernel. <folder> is what src/p20-xnu/drivers.sh made: they are taken from there, and from its System.kext
# the library com.apple.kpi.private, which kextload looks for on the disk and Leopard does not have. The programs that show or
# count processors are made to tell CPUs, chips, cores and threads apart by src/p36-leopard/levels.sh, run in the guest. <types>
# is what src/p36-leopard/types.py made of the kernel: DTrace reads the kernel's types in it. The disk's name does not say of which
# kernel they are, and a disk that is there keeps its own; src/p36-leopard/run.sh types puts a running kernel's in.
# Usage: src/p36-leopard/disk.sh [--kernel64 <folder> <types>]
#   prints the path of the disk and nothing else on stdout. The first time takes minutes, with --kernel64 far more on a busy Mac: the guest
#   makes its shared cache of libraries again, and its cache of kexts before it shuts down
# Record: runs/P2/leopard-10.5.8-profile/<UTC time>/ (run.sh's), with ssh.txt.
# Exits 0 when the disk is there; 1 when not; 2 on a usage error.
set -euo pipefail

programs=''
extensions=(autofs.kext msdosfs.kext cddafs.kext ntfs.kext)
case "$#:${1:-}" in 0:) ;; 3:--kernel64) programs=1 kexts=$2 types=$3 ;; *) echo "usage: $0 [--kernel64 <folder> <types>]" >&2; exit 2 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
profile=$here/profile.sh
disk=$main/work/p36/leopard-10.5.8-$(shasum -a 256 "$profile" | cut -c1-12).qcow2
kextd=$here/../p20-kextd
# The guest's own com.apple.kextd.plist is edited: xnu-1504 asks for a kext that matches a device over host special port 15
# (osfmk/mach/host_special_ports.h, HOST_KEXTD_PORT), and launchd sets that port only for a service whose entry names it.
daemon=/System/Library/LaunchDaemons/com.apple.kextd.plist
entry=:MachServices:com.apple.KernelExtensionServer
service="for c in \"Delete $entry\" \"Add $entry dict\" \"Add $entry:HostSpecialPort integer 15\"; do
    /usr/libexec/PlistBuddy -c \"\$c\" $daemon || exit 1; done && chown root:wheel $daemon && chmod 644 $daemon &&
    ls -l $daemon && /usr/libexec/PlistBuddy -c Print $daemon"
reporter=/System/Library/SystemProfiler/SPExtensionsReporter.spreporter/Contents/MacOS/SPExtensionsReporter
[ -z "$programs" ] || disk=$main/work/p36/leopard-10.5.8-64-$({ cat "$profile" "$here/levels.sh" "$kextd/build.sh" "$kextd"/*.[cm] "$kextd"/patches/*.patch; echo "$service"; } | shasum -a 256 | cut -c1-12).qcow2
fail() { echo "disk: $*" >&2; exit 1; }
if [ -n "$programs" ]; then
  extensions+=(System.kext/PlugIns/Private.kext)
  kexts=$(cd "$kexts" && pwd) || fail "no folder of kexts"
  [ -s "$types" ] || fail "no types of the kernel"
  for k in "${extensions[@]}"; do [ -d "$kexts/$k" ] || fail "$kexts has no $k"; done
  files=$(cd "$kexts" && find "${extensions[@]}" -type f | LC_ALL=C sort)
  disk=${disk%.qcow2}-$(cd "$kexts" && while read -r f; do shasum -a 256 "$f"; done <<< "$files" | shasum -a 256 | cut -c1-12).qcow2
fi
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
mkdir "$tmp/new"
cp "$profile" "$tmp/new/profile"
put='install -o root -g wheel -m 644 profile /private/var/root/.profile'
if [ -n "$programs" ]; then
  "$kextd/build.sh" "$tmp/programs" >&2 || fail "the programs are not built"      # a folder of its own: other sources may be built beside
  cp "$tmp"/programs/bin/* "$here/levels.sh" "$tmp/new/"
  cp "$types" "$tmp/new/types"
  put="$put && install -o root -g wheel -m 555 kextd /usr/libexec/ && install -o root -g wheel -m 555 kextload kextunload /sbin/ &&
    install -o root -g wheel -m 555 kextstat /usr/sbin/ && install -o root -g wheel -m 755 SPExtensionsReporter $reporter &&
    cksum $reporter && $service && /bin/bash levels.sh SPHardwareReporter types"
fi
if [ -n "$programs" ]; then      # the folder's new date makes kextd read it again
  mkdir "$tmp/new/Extensions"
  tar -C "$kexts" -cf - "${extensions[@]}" | tar -C "$tmp/new/Extensions" -xf -
  put="$put && chown -R root:wheel Extensions && chmod -R u=rwX,go=rX Extensions && for k in ${extensions[*]}; do
    rm -rf /System/Library/Extensions/\$k && cp -Rp Extensions/\$k /System/Library/Extensions/\$k || exit 1; done &&
    touch /System/Library/Extensions && (cd /System/Library/Extensions && cksum ${files//$'\n'/ })"
fi

port=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
"$here/../p2-guests/run.sh" --disk leopard-10.5.8.qcow2 --isolated --keep --secs 21600 --ssh "$port" leopard-10.5.8-profile \
  -- -icount shift=auto > "$tmp/run.txt" 2>&1 &
runner=$!
secret=$main/work/p2-guests/ssh/password
# one login for all commands: on a busy host the guest's sshd closes a login that takes it too long, and ssh ends without a word
guest() {
  ssh -F "$main/work/p2-guests/ssh/config" -o ConnectTimeout=60 -o ServerAliveInterval=30 -o ControlMaster=auto -o ControlPersist=yes \
    -o ControlPath="$tmp/ssh" -p "$port" leopard "$@"
}
until guest true 2> /dev/null; do
  kill -0 "$runner" 2>/dev/null || { cat "$tmp/run.txt" >&2; fail "the guest ended before it answered"; }
  sleep 5
done
record=$(sed -n 's/^record: //p' "$tmp/run.txt")
{ cat "$secret"; echo; } > "$tmp/secret"          # sudo -S takes a line
{
  tar -C "$tmp/new" -cf - . | guest 'rm -rf /tmp/new && mkdir /tmp/new && tar -C /tmp/new -xf -'
  guest "sudo -k; sudo -S -p '' sh -c 'cd /tmp/new && $put && cd / && rm -r /tmp/new && ls -a /private/var/root &&
    ls -l /usr/libexec/kextd /sbin/kextload /sbin/kextunload /usr/sbin/kextstat && cksum /private/var/root/.profile /usr/libexec/kextd /sbin/kextload /sbin/kextunload /usr/sbin/kextstat; diskutil list; sync'" < "$tmp/secret"
} > "$record/ssh.txt" 2>&1 || { cat "$record/ssh.txt" >&2; fail "the files were not put in"; }
arrived() { grep -qxF "$(cksum < "$1") $2" "$record/ssh.txt" || fail "$2 arrived otherwise: $record/ssh.txt"; }
arrived "$profile" /private/var/root/.profile
if [ -n "$programs" ]; then
  arrived "$tmp/new/kextd" /usr/libexec/kextd
  arrived "$tmp/new/kextload" /sbin/kextload
  arrived "$tmp/new/kextunload" /sbin/kextunload
  arrived "$tmp/new/kextstat" /usr/sbin/kextstat
  arrived "$tmp/new/SPExtensionsReporter" "$reporter"
  arrived "$tmp/new/SPHardwareReporter" /Library/SystemProfiler/SPHardwareReporter.spreporter/Contents/MacOS/SPHardwareReporter
  arrived "$types" /mach_kernel.ctfsys
  grep -q '^ *HostSpecialPort = 15$' "$record/ssh.txt" || fail "kextd's service has no host port: $record/ssh.txt"
  while read -r f; do arrived "$kexts/$f" "$f"; done <<< "$files"
fi
guest 'sudo -k; sudo -S -p "" shutdown -h now' < "$tmp/secret" >> "$record/ssh.txt" 2>&1 || true
wait "$runner" || { cat "$tmp/run.txt" >&2; fail "the guest did not end well"; }
runner=''
grep -q 'end, rc=0' "$record/trace.txt" || fail "the guest did not shut down: $record/trace.txt"
overlay=$(sed -n 's/^.* overlay //p' "$record/disks.txt")
chmod 444 "$overlay"
mv "$overlay" "$disk"
echo "$disk sha256 $(shasum -a 256 "$disk" | cut -d' ' -f1)" >> "$record/disks.txt"
echo "$disk"
