#!/bin/bash
# P36: the Leopard 10.5.8 disk for qemu powernv8: work/p2-guests/leopard-10.5.8.qcow2 with src/p36-leopard/profile.sh as
# /private/var/root/.profile, put in over ssh while the guest runs on mac99 (src/p2-guests/run.sh). The base is only read;
# what is made is an overlay of it, work/p36/leopard-10.5.8-<sum of profile.sh>.qcow2 of the main checkout, read-only: boot
# overlays of it. One that is there already is taken as it is; an older profile's is left.
# With --kernel64 it is the disk for the 64-bit kernel, in two layers, each made in a start of the guest of its own.
#   The lower one holds what takes the guest long: the programs that show or count processors are made to tell CPUs, chips, cores
# and threads apart by src/p36-leopard/levels.sh, run in the guest, with src/p20-kextd's programs of System Profiler's parts.
# work/p36/leopard-10.5.8-64-<sum of profile.sh, levels.sh and those programs' sources>.qcow2.
#   The upper one, an overlay of it, holds the kexts, the programs that load them and the kernel's types; the same name with -<sum of
# the kexts and those programs' sources> behind it. A changed kext costs this layer only. The kexts are those Leopard's programs load
# by their path in /System/Library/Extensions (extensions below), where Apple's have no code for that kernel; the programs Apple keeps
# in such a kext, load_smbfs and webdavfs_agent among them, stay in it. <folder> is what src/p20-xnu/drivers.sh made: they are taken
# from there, and from its System.kext the library com.apple.kpi.private, which kextload looks for on the disk and Leopard does not have.
# src/p20-kextd's kextd, kextload, kextunload and kextstat take the place of Mac OS X's own, which that kernel does not answer, and so
# does its program of System Profiler's Extensions list, which shows what that kernel has loaded; kextd's service gets the port over
# which that kernel asks it (service below). org.106power.serial-login.plist, a job of launchd's, gives a login on /dev/tty.serial, the
# machine's serial line, which that kernel alone has: without it the job does not start. All these are in this layer because Leopard's own
# kernel, on which the guest makes the layers, does not start from a disk that has them.
# <types> is what src/p36-leopard/types.py made of the kernel: DTrace reads the kernel's types in it. The disk's name does not say of
# which kernel they are, and a disk that is there keeps its own; src/p36-leopard/run.sh types puts a running kernel's in.
# With --system 10A96 or 10A190 it is the disk of that Snow Leopard build for the 64-bit kernel: work/p2-guests/snowleopard-<build>.qcow2
# and one layer over it, work/p37/snowleopard-<build>-64-<sum of profile.sh and the kexts>.qcow2, with the kexts, the types and the
# profile. The build's own kextd and tools are kept (src/p20-xnu/patches/2001-* to 2005-*). The layer is made in the build itself on the
# 64-bit kernel, started by src/p36-leopard/run.sh, with the bundle P36_BUNDLE where it is set.
# Usage: src/p36-leopard/disk.sh [--kernel64 [<folder> <types>]]
#        src/p36-leopard/disk.sh --system <build> --kernel64 <folder> <types>
#   prints the path of the disk and nothing else on stdout; with --kernel64 alone it is the lower layer. The first time takes
#   minutes, the lower layer far more on a busy Mac: the guest makes its shared cache of libraries again
# Record: runs/P2/leopard-10.5.8-profile/<UTC time>/ (run.sh's), with ssh.txt; the upper layer's: runs/P2/leopard-10.5.8-kexts/.
# Exits 0 when the disk is there; 1 when not; 2 on a usage error.
set -euo pipefail

bits='' kexts=''
extensions=(autofs.kext msdosfs.kext cddafs.kext ntfs.kext smbfs.kext webdav_fs.kext PPP.kext L2TP.ppp/Contents/PlugIns/L2TP.kext
  PPPoE.ppp/Contents/PlugIns/PPPoE.kext PPTP.ppp/Contents/PlugIns/PPTP.kext System.kext/PlugIns/Private.kext)
build=''
if [ "${1:-}" = --system ] && [ "${3:-}" = --kernel64 ] && [ $# -eq 5 ]; then
  case $2 in 10A96 | 10A190) build=$2; shift 2 ;; esac
fi
case "$#:${1:-}" in 0:) ;; 1:--kernel64) bits=64 ;; 3:--kernel64) bits=64 kexts=$2 types=$3 ;;
  *) echo "usage: $0 [[--system 10A96|10A190] --kernel64 [<folder> <types>]]" >&2; exit 2 ;; esac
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
pages=(SPHardwareReporter SPClusterReporter SPFirmwareReporter SPVitalProductDataReporter SPSensorsReporter SPAcceleratorsReporter)
reporter=/System/Library/SystemProfiler/SPExtensionsReporter.spreporter/Contents/MacOS/SPExtensionsReporter
[ -z "$bits" ] || disk=$main/work/p36/leopard-10.5.8-64-$({ cat "$profile" "$here/levels.sh"; cd "$kextd" && cat opaltree.h "${pages[@]/%/.m}"; } | shasum -a 256 | cut -c1-12).qcow2
fail() { echo "disk: $*" >&2; exit 1; }
# src/p39-cluster: the service powerclusterd, which does nothing without settings of a cluster, and its command, in the lower layer
cluster=$here/../p39-cluster
[ -z "$bits" ] || disk=${disk%-*}-$({ basename "$disk"; cat "$cluster"/*.[chm] "$cluster/build.sh" "$cluster"/*.plist; } | shasum -a 256 | cut -c1-12).qcow2
# the files, beside the kexts, whose sum is in the name of the upper layer
login=org.106power.serial-login.plist
sources() { cat "$kextd/build.sh" "$kextd"/*.[chm] "$kextd"/patches/*.patch "$here/$login"; echo "$service"; }
upper='' made=$disk
if [ -n "$build" ]; then
  disk=$main/work/p2-guests/snowleopard-$build.qcow2 made=$main/work/p37/snowleopard-$build-64.qcow2
  [ -s "$disk" ] || fail "cannot read $disk: src/p2-guests/snowleopard.sh $build makes it"
  sources() { cat "$profile"; }
fi
if [ -n "$kexts" ]; then
  kexts=$(cd "$kexts" && pwd) || fail "no folder of kexts"
  [ -s "$types" ] || fail "no types of the kernel"
  for k in "${extensions[@]}"; do [ -d "$kexts/$k" ] || fail "$kexts has no $k"; done
  files=$(cd "$kexts" && find "${extensions[@]}" -type f | LC_ALL=C sort)
  upper=${made%.qcow2}-$({ sources
    cd "$kexts" && while read -r f; do shasum -a 256 "$f"; done <<< "$files"; } | shasum -a 256 | cut -c1-12).qcow2
  [ ! -s "$upper" ] || { echo "$upper"; exit 0; }
fi
mkdir -p "$main/work/p36" "$(dirname "$made")"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p36disk.XXXXXX")
runner='' making=''
cleanup() {
  if [ -n "$making" ]; then "$here/run.sh" stop --now --system "$build" --folder "$making" > /dev/null 2>&1 || true; rm -rf "$making"; fi
  if [ -z "$build" ] && [ -n "$runner" ] && kill -0 "$runner" 2>/dev/null; then kill "$runner"; wait "$runner" 2>/dev/null || true; fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
secret=$main/work/p2-guests/ssh/password
{ cat "$secret"; echo; } > "$tmp/secret"          # sudo -S takes a line

# layer <base> <disk> <name of the record> <check> <commands>: makes <disk>, an overlay of <base> in which the commands ran as root, in
# a folder with what is in $tmp/new; what they said is in $said, in which the function <check> looks
layer() {
  local base=$1 made=$2 name=$3 port record overlay
  rm -f "$tmp/run.txt"
  if [ -n "$build" ]; then
    making=$main/work/p37/making-$build
    mkdir "$making" 2> /dev/null || { making=''; fail "$main/work/p37/making-$build is there: another run makes this disk, or one was cut off"; }
    record=$main/runs/P37/disk/$(date -u +%Y%m%dT%H%M%SZ)-$build overlay=$making/$build.qcow2
    mkdir -p "$record"
    "$main/work/p16-qemu/$(uname -m)/install/bin/qemu-img" create -q -f qcow2 -F qcow2 -b "$base" "$overlay"
    "$here/run.sh" start --system "$build" --no-window --folder "$making" > "$tmp/run.txt" 2>&1 || { cat "$tmp/run.txt" >&2; fail "the guest did not start"; }
    port=$(python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["port"])' "$making/machine.json")
    runner=$(python3 -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["qemu"])' "$making/machine.json")
  else
    port=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
    "$here/../p2-guests/run.sh" --disk "$base" --isolated --keep --secs 21600 --ssh "$port" "$name" -- -icount shift=auto > "$tmp/run.txt" 2>&1 &
    runner=$!
  fi
  # one login for all commands: on a busy host the guest's sshd closes a login that takes it too long, and ssh ends without a word
  guest() {
    ssh -F "$main/work/p2-guests/ssh/config" -o ConnectTimeout=60 -o ServerAliveInterval=30 -o ControlMaster=auto -o ControlPersist=yes \
      -o ControlPath="$tmp/ssh.$port" -p "$port" leopard "$@"
  }
  # a login can succeed before sudo accepts the user: in 2 of 8 first starts of 10A96 it refused the member of admin for a time
  until guest "sudo -k; sudo -S -p '' true" < "$tmp/secret" 2> /dev/null; do
    kill -0 "$runner" 2>/dev/null || { cat "$tmp/run.txt" >&2; fail "the guest ended before it answered"; }
    sleep 5
  done
  [ -n "$build" ] || record=$(sed -n 's/^record: //p' "$tmp/run.txt")
  said=$record/ssh.txt
  {
    tar -C "$tmp/new" -cf - . | guest 'rm -rf /tmp/p36-new && mkdir /tmp/p36-new && tar -C /tmp/p36-new -xf -'
    guest "sudo -k; sudo -S -p '' sh -c 'cd /tmp/p36-new && $5 && cd / && rm -r /tmp/p36-new && diskutil list; sync'" < "$tmp/secret"
  } > "$said" 2>&1 || { cat "$said" >&2; fail "the files were not put in"; }
  "$4"
  guest 'sudo -k; sudo -S -p "" shutdown -h now' < "$tmp/secret" >> "$said" 2>&1 || true
  if [ -n "$build" ]; then
    runner=''
    if ! python3 -I "$here/machine.py" stop "$making" || ! grep -q '^qemu ended with status 0$' "$making/serial.txt"; then
      python3 -I "$here/machine.py" stop "$making" --now || true
      mv "$overlay" "$making/serial.txt" "$record/"
      fail "the guest did not shut down: its disk is in $record"
    fi
    cp "$making/serial.txt" "$record/"
    echo "$base overlay $overlay" > "$record/disks.txt"
  else
    wait "$runner" || { cat "$tmp/run.txt" >&2; fail "the guest did not end well"; }
    runner=''
    grep -q 'end, rc=0' "$record/trace.txt" || fail "the guest did not shut down: $record/trace.txt"
    overlay=$(sed -n 's/^.* overlay //p' "$record/disks.txt")
  fi
  chmod 444 "$overlay"
  # another run may have made it meanwhile: that one stays, since an overlay of it may be in use
  if ln "$overlay" "$made" 2> /dev/null; then echo "$made sha256 $(shasum -a 256 "$made" | cut -d' ' -f1)" >> "$record/disks.txt"; fi
  rm -f "$overlay"
  [ -s "$made" ] || fail "$made is not there"
}
arrived() { grep -qxF "$(cksum < "$1") $2" "$said" || fail "$2 arrived otherwise: $said"; }

# the programs of src/p20-kextd, in a folder of its own: other sources may be built beside
programs() { "$kextd/build.sh" "$tmp/programs" >&2 || fail "the programs are not built"; }

# the lower layer, or the whole disk of the 32-bit kernel
if [ ! -s "$disk" ]; then
  mkdir "$tmp/new"
  cp "$profile" "$tmp/new/profile"
  put='install -o root -g wheel -m 644 profile /private/var/root/.profile && cksum /private/var/root/.profile'
  if [ -n "$bits" ]; then
    programs
    for p in "${pages[@]}"; do cp "$tmp/programs/bin/$p" "$tmp/new/"; done
    cp "$here/levels.sh" "$tmp/new/"
    put="$put && /bin/bash levels.sh ."
  fi
  if [ -n "$bits" ]; then       # the cluster's service and command
    "$cluster/build.sh" "$tmp/cluster" >&2 || fail "the service of the cluster is not built"
    cp "$tmp"/cluster/bin/* "$cluster/org.106power.cluster.plist" "$tmp/new/"
    put="$put && install -o root -g wheel -m 555 powerclusterd /usr/libexec/ && install -o root -g wheel -m 555 powercluster /usr/bin/ &&
      install -o root -g wheel -m 644 org.106power.cluster.plist /Library/LaunchDaemons/ && cksum /usr/libexec/powerclusterd /usr/bin/powercluster"
  fi
  is_lower() {
    local f
    [ -z "$bits" ] || { arrived "$tmp/new/powerclusterd" /usr/libexec/powerclusterd; arrived "$tmp/new/powercluster" /usr/bin/powercluster; }
    arrived "$profile" /private/var/root/.profile
    [ -n "$bits" ] || return 0
    for f in "${pages[@]}"; do arrived "$tmp/new/$f" /Library/SystemProfiler/$f.spreporter/Contents/MacOS/$f; done
  }
  layer leopard-10.5.8.qcow2 "$disk" leopard-10.5.8-profile is_lower "$put"
  rm -rf "$tmp/new"
fi
[ -n "$upper" ] || { echo "$disk"; exit 0; }

mkdir -p "$tmp/new/Extensions"
cp "$types" "$tmp/new/types"
tar -C "$kexts" -cf - "${extensions[@]}" | tar -C "$tmp/new/Extensions" -xf -
[ -n "$build" ] || programs
[ -n "$build" ] || cp "$tmp"/programs/bin/{kextd,kextload,kextunload,kextstat,SPExtensionsReporter} "$here/$login" "$tmp/new/"
is_upper() {
  local f
  arrived "$types" /mach_kernel.ctfsys
  while read -r f; do arrived "$kexts/$f" "$f"; done <<< "$files"
  for f in smbfs.kext/Contents/Resources/load_smbfs webdav_fs.kext/Contents/Resources/{load_webdav,webdavfs_agent}; do
    grep -q " $f\$" "$said" || fail "Apple's $f is gone: $said"
  done
  [ -z "$build" ] || { arrived "$profile" /private/var/root/.profile; return; }
  arrived "$tmp/new/kextd" /usr/libexec/kextd
  arrived "$tmp/new/kextload" /sbin/kextload
  arrived "$tmp/new/kextunload" /sbin/kextunload
  arrived "$tmp/new/kextstat" /usr/sbin/kextstat
  arrived "$tmp/new/SPExtensionsReporter" "$reporter"
  arrived "$here/$login" "/Library/LaunchDaemons/$login"
  grep -q '^ *HostSpecialPort = 15$' "$said" || fail "kextd's service has no host port: $said"
}
# Leopard's kextd is ended first: when the folder of the extensions changes it writes its cache of them all again, over half an hour on
# a busy Mac, and shutdown waits for it; shutdown goes on when the service is not there. The folder's new date makes the next kextd read it
put="launchctl unload $daemon && install -o root -g wheel -m 644 types /mach_kernel.ctfsys && cksum /mach_kernel.ctfsys &&
  chown -R root:wheel Extensions && chmod -R u=rwX,go=rX Extensions && for k in ${extensions[*]}; do
    old=/System/Library/Extensions/\$k
    [ ! -d \$old/Contents/Resources ] || [ -d Extensions/\$k/Contents/Resources ] || cp -Rp \$old/Contents/Resources Extensions/\$k/Contents/ || exit 1
    rm -rf \$old && cp -Rp Extensions/\$k \$old || exit 1; done &&
  touch /System/Library/Extensions && (cd /System/Library/Extensions && cksum ${files//$'\n'/ } && find *.kext/Contents/Resources -perm -100 -type f | xargs ls -l)"
if [ -n "$build" ]; then
  cp "$profile" "$tmp/new/profile"
  # kextd stores its caches only in an existing folder, which 10A96 lacks; without them every kext is read at each start. kextd treats
  # Extensions.mkext and the kernelcache as current when they are 1 s newer than the folder of the extensions. Otherwise both are built
  # again, and the next shutdown is delayed until then
  layer "$disk" "$upper" "snowleopard-$build-kexts" is_upper "$put && mkdir -p /System/Library/Caches/com.apple.kext.caches/System/Library/Extensions &&
    then=\$(date -r \$((\$(stat -f %m /System/Library/Extensions) + 1)) +%Y%m%d%H%M.%S) &&
    for f in /System/Library/Extensions.mkext /System/Library/Caches/com.apple.kext.caches/Startup/*; do
      [ ! -f \$f ] || touch -t \$then \$f || exit 1; done &&
    install -o root -g wheel -m 644 profile /private/var/root/.profile && cksum /private/var/root/.profile"
else
  layer "$disk" "$upper" leopard-10.5.8-kexts is_upper "$put &&
  install -o root -g wheel -m 555 kextd /usr/libexec/ && install -o root -g wheel -m 555 kextload kextunload /sbin/ &&
  install -o root -g wheel -m 555 kextstat /usr/sbin/ && install -o root -g wheel -m 755 SPExtensionsReporter $reporter &&
  install -o root -g wheel -m 644 $login /Library/LaunchDaemons/ &&
  cksum /usr/libexec/kextd /sbin/kextload /sbin/kextunload /usr/sbin/kextstat $reporter /Library/LaunchDaemons/$login && $service"
fi
echo "$upper"
