#!/bin/bash
# P6: builds the kernel of tag xnu-1228.15.4 with Apple's compilers of its time: gcc 4.0.1, as and ld64 of Xcode 3.1.4 in the
# Leopard 10.5.8 guest on qemu's mac99. It is the reference the kernel of src/p6-xnu/build.sh is held against
# (tests/p6/xnu_reference.sh). build.sh --host guest calls it.
#   plain    the tag as it is, the makefiles too: what the guest lacks (relpath, seg_hack, the CTF tools, kextsymboltool and
#            libkld.a) is built there from the tool sources src/p6-xnu/tools.sh names and lies where the makefiles look for it.
#            WERROR= alone is given, as there
#   patched  with every src/p6-xnu/patches/*.patch, as build.sh applies them
# The source and the tools' sources go to a case-sensitive disk image, the second disk of the guest; the guest writes to
# overlays of both images, never to them. It is reached over ssh alone, no other machine from it, and mounts the disk at the
# folder where build.sh builds on this Mac, so that the kernel's messages name the same paths.
#
# Usage: src/p6-xnu/build.sh --host guest [--whole] [plain|patched]      (without a name: patched)
#   XNU_BUILD_PATCHES=<dir>  another folder than src/p6-xnu/patches
#   XNU_BUILD_DIR=<dir>      another folder than the one below
# Prints the folder of the build on stdout. It is work/p6-xnu/guest-plain or guest-patched of the main checkout, with
# mach_kernel, mach_kernel.sys, sha256.txt, build.log, changes.txt and xnu-1228.15.4.obj/ as build.sh has them, and basis: the
# sha256 of what the build rests on. When that is the one of now nothing is built, unless --whole asks for it. The record of the
# guest is runs/P2/xnu-<name>/<UTC time>/. Hours, as each compiler runs under emulation.
# Exits 0 when the kernel there is that of the sources and patches of now; 1 when a step fails; 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
xnu=/Volumes/osport/resources/os/src/macosx/xnu
tag=xnu-1228.15.4
patches=${XNU_BUILD_PATCHES:-$here/patches}
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
images=$main/work/p2-guests
work=$main/work/p6-xnu
base=$images/leopard-10.5.8-xcode.qcow2
fail() { echo "guest build: $*" >&2; exit 1; }
say() { echo "$(date -u +%H:%M:%SZ) $*" >&2; }

name='' whole=''
for a in "$@"; do
  case $a in
    --whole) whole=yes ;;
    plain|patched) [ -z "$name" ] || exit 2; name=$a ;;
    *) echo "usage: src/p6-xnu/build.sh --host guest [--whole] [plain|patched]" >&2; exit 2 ;;
  esac
done
name=${name:-patched}
export LC_ALL=C
shopt -s nullglob
list=()
[ $name = plain ] || list=("$patches"/*.patch)
[ $name = plain ] || [ ${#list[@]} -gt 0 ] || fail "no patches in $patches"
dir=${XNU_BUILD_DIR:-$work/guest-$name}
[ ! -e "$dir" ] || [ -f "$dir/basis" ] || fail "$dir is not from guest.sh"

# the tools' sources: the lines of tools.sh that name them, for those built in the guest; seg_hack from Apple's own cctools
sources=$(grep -E '^(sdk|os)=|^source_of (boot-72|dtrace|iberty|kst-117.4|iokituser|kld) ' "$here/tools.sh")
sources+=$'\nsource_of cctools "$sdk/cctools" cctools-698.1 include libstuff misc/seg_hack.c'
sources+=$'\nsource_of iokituser "$os/IOKitUser" IOKitUser-388.53.30 kext.subproj/KXKext.h kext.subproj/KXKextRepository.h'
basis=$({ echo "$tag"; grep -F "$(basename "$base")" "$root/src/p2-guests/images.sha256"; echo "$sources"
  sed '/^ *# /d' "$here/guest.sh" "$here/guest-build.sh"; cat ${list[@]+"${list[@]}"} /dev/null; } | shasum -a 256)
if [ -z "$whole" ] && [ "$(cat "$dir/basis" 2> /dev/null || true)" = "$basis" ] \
  && (cd "$dir" && shasum -s -a 256 -c sha256.txt 2> /dev/null); then echo "$dir"; exit 0; fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6-xnu-guest.XXXXXX")
mnt='' runner='' disk=''
finish() {
  [ -z "$mnt" ] || hdiutil detach -quiet "$mnt" || echo "guest build: $mnt is still attached" >&2
  if [ -n "$runner" ]; then kill "$runner" 2> /dev/null || true; wait "$runner" 2> /dev/null || true; fi
  rm -rf "${tmp:?}"
  [ -z "$disk" ] || rm -f "${disk:?}"
}
trap finish EXIT
trap 'exit 1' INT TERM
set -E
trap 'echo "guest build: stopped at line $LINENO: $BASH_COMMAND" >&2' ERR

# the disk
R=/Volumes/osport/resources
source_of() {
  local to=$tmp/mnt/tools/$1 repository=$2 commit=$3
  shift 3
  mkdir -p "$to"
  git -C "$repository" archive "$commit" "$@" | /usr/bin/bsdtar -xf - -C "$to"
}
disk=$images/xnu-$name-$$.img
hdiutil create -quiet -size 4g -fs "Case-sensitive HFS+" -volname XNU -type UDIF -layout SPUD "$tmp/disk.dmg"
mv "$tmp/disk.dmg" "$disk"
mkdir "$tmp/mnt"
hdiutil attach -quiet -nobrowse -imagekey diskimage-class=CRawDiskImage -mountpoint "$tmp/mnt" "$disk"
mnt=$tmp/mnt
eval "$sources"
mkdir "$mnt/$tag"
git -C "$xnu" archive "$tag" | /usr/bin/bsdtar -xf - -C "$mnt/$tag"
for p in ${list[@]+"${list[@]}"}; do
  /usr/bin/patch -s -N -E -p1 -F0 -d "$mnt/$tag" < "$p" > "$tmp/patch.txt" 2>&1 \
    || fail "$p does not apply: $(paste -sd ' ' - < "$tmp/patch.txt")"
done
find "$mnt/$tag" -name '*.orig' -delete
hdiutil detach -quiet "$mnt"
mnt=''

# the guest
"$root/src/p2-guests/run.sh" --secs 172800 --isolated --disk "$base" --disk "$disk" "xnu-$name" -- -icount shift=auto \
  > "$tmp/out" 2> "$tmp/err" &
runner=$!
until rec=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$rec" ] && [ -s "$rec/logs/run.trace.txt" ]; do
  kill -0 $runner 2> /dev/null || fail "the guest did not start: $(tail -3 "$tmp/err")"
  sleep 1
done
say "record: $rec"
port=$(sed -n 's/^ssh 127.0.0.1://p' "$rec/machine.txt")
ssh=(ssh -F "$images/ssh/config" -o ServerAliveInterval=60 -o ServerAliveCountMax=10 -p "$port" leopard)
in_guest() {
  "${ssh[@]}" 'cat > /private/tmp/guest-build.sh' < "$here/guest-build.sh" 2>> "$tmp/ssh.err" \
    && "${ssh[@]}" "sudo -H -S -p '' sh /private/tmp/guest-build.sh$(printf " '%s'" "$@")" < "$images/ssh/password" 2>> "$tmp/ssh.err"
}
alive() { kill -0 $runner 2> /dev/null || fail "the guest has ended: $rec"; }
end=$((SECONDS + 1800))
until "${ssh[@]}" true < /dev/null 2> /dev/null; do alive; [ $SECONDS -lt $end ] || fail "no login: $rec"; sleep 5; done
there=$work/$name
in_guest mount "$there" > "$rec/guest.txt" || fail "no disk in the guest: $rec/guest.txt"
say "the tools"
in_guest tools "$there" "$tag" >> "$rec/guest.txt" || fail "the tools do not build: $rec/guest.txt"
say "the kernel"
start=$SECONDS
in_guest build "$there" "$tag" || fail "make does not start: $rec"
last='' now=''
until grep -q '^exit ' <<< "$now"; do
  alive
  sleep 20
  if now=$(in_guest progress "$there") && [ "$now" != "$last" ]; then echo "$((SECONDS - start)) $now" >> "$rec/progress.txt"; last=$now; fi
done
took=$((SECONDS - start))
say "make ended after $took s: $(tail -1 <<< "$now")"
mkdir -p "$dir"
echo unfinished > "$dir/basis"
rm -f "${dir:?}"/{mach_kernel,mach_kernel.sys,sha256.txt}
rm -rf "${dir:?}/${tag:?}.obj"
in_guest products "$there" "$tag" | /usr/bin/bsdtar -xf - -C "$dir" || fail "the products do not come back: $rec"
in_guest shutdown || true
wait $runner || say "the guest did not end by itself: $rec"
runner=''
grep -qx 'exit 0' <<< "$now" || { grep -E '(: error|: undefined|not defined|No rule to make|\*\*\*)' "$dir/build.log" | head -20 >&2
  fail "make failed: $dir/build.log"; }
cp "$dir/$tag.obj/RELEASE_PPC/mach_kernel" "$dir/$tag.obj/RELEASE_PPC/mach_kernel.sys" "$dir/"
{ echo "built in the guest: $rec"
  for p in ${list[@]+"${list[@]}"}; do echo "patch $(shasum -a 256 "$p" | cut -d' ' -f1) $(basename "$(dirname "$p")")/$(basename "$p")"; done
  echo "make took $took s, 1 job"
} > "$dir/changes.txt"
(cd "$dir" && shasum -a 256 mach_kernel mach_kernel.sys > sha256.txt)
echo "$basis" > "$dir/basis"
echo "$dir"
