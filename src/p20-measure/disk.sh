#!/bin/bash
# Makes the memory disk that measures where the time of a kernel goes when many processors ask it at once: the single user's shell with
# programs/*.c, remap, pipes and the stress programs beside them, and the names of the kernel's places.
#
# Usage: src/p20-measure/disk.sh <build folder of src/p20-xnu/build.sh> [<commands>]
#   <commands>  a file with a command a line, which the shell runs at its start (src/p6-root/commands/profile.sh), for QEMU; without it
#               the shell comes at once, for src/p7-first/first.sh --disk
# On the machine: src/p7-first/first.sh --kernel <build folder> --set text --disk <this disk> --checks src/p20-measure/checks.tsv
# On this Mac:    tools/fast/boot.sh --drivers <package> --disk <this disk> --qemu "-smp 20,cores=20,threads=1 -m 4G" <kernel>
# On a system with a disk: the folder beside the disk, of its name without .img, has measure and names; as the superuser there
#                 measure -n names -x "<command of the shell>"
# Needs work/p6-root/root-commands.img (src/p6-root/mkroot.sh --commands) and the compiler of src/p2-kextbuild.
# Prints the disk's path, work/p20-measure/disk-<sum>.img of the main checkout; it is kept, and made anew when something it is made of
# has changed. Exits 0; 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -ge 1 ] && [ $# -le 2 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
kernel=$1/xnu-1504.15.3.obj/RELEASE_PPC/mach_kernel.sys commands=${2:-}
first=$main/work/p6-root/root-commands.img
work=$main/work/p20-measure
fail() { echo "disk: $*" >&2; exit 1; }
for f in "$kernel" "$first" ${commands:+"$commands"}; do [ -s "$f" ] || { echo "disk: cannot read $f" >&2; exit 2; }; done
mkdir -p "$work"
programs=("$here"/programs/*.c "$root"/src/p6-root/{remap/remap,commands/pipes,commands/primes,dcbz/dcbz,dcbz/dcbz64}.c)
disk=$work/disk-$(shasum -a 256 "$first" "$kernel" "${programs[@]}" "$0" ${commands:+"$commands"} | cut -d' ' -f1 | shasum -a 256 | cut -c1-16).img
if [ -s "$disk" ]; then echo "$disk"; exit 0; fi

tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/p20measure.XXXXXX")" && pwd -P)
cleanup() {
  if grep -qF " on $tmp/mnt " <<< "$(mount)"; then
    hdiutil detach -quiet "$tmp/mnt" || hdiutil detach -quiet -force "$tmp/mnt" || { echo "disk: still mounted: $tmp/mnt" >&2; return; }
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

sdk=$("$root/src/p2-kextbuild/sdk.sh") || fail 'no SDK'
tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
gcc=$tools/gcc/usr/libexec/gcc lib=usr/lib/gcc/powerpc-apple-darwin9/4.0.1
mkdir "$tmp/bin" "$tmp/mnt"
for source in "${programs[@]}"; do
  name=$(basename "$source" .c)
  case $name in
    *64) arch=ppc64 code=(-m64 -fPIC) libs="$sdk/$lib/ppc64" shared=() ;;
    *) arch=ppc code=(-mdynamic-no-pic) libs="$sdk/$lib" shared=(-lgcc_s.10.5) ;;
  esac
  arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/cc1obj" -quiet -nostdinc -isystem "$sdk/$lib/include" -isystem "$sdk/usr/include" \
    -D__APPLE__ -D__MACH__ -O2 -Wall -mmacosx-version-min=10.5 "${code[@]}" -std=gnu99 "$source" -o "$tmp/$name.s" &&
    arch -x86_64 "$gcc/darwin/$arch/as" -arch $arch -force_cpusubtype_ALL -o "$tmp/$name.o" "$tmp/$name.s" &&
    arch -x86_64 "$tools/ld64/ld64" -arch $arch -dynamic -macosx_version_min 10.5 -syslibroot "$sdk" -o "$tmp/bin/$name" \
      "$sdk/usr/lib/crt1.10.5.o" "$tmp/$name.o" "-L$libs" ${shared[@]+"${shared[@]}"} -lgcc -lSystem || fail "$name does not build"
done

# The first line is kern.version's, by which the program knows its kernel; then address and name, in order. Places that only mark an
# instruction to be patched are left out, and of names of one place the last in the alphabet stays
LC_ALL=C strings -a "$kernel" > "$tmp/all"
LC_ALL=C sed -n '/^Darwin Kernel Version /{p;q;}' "$tmp/all" > "$tmp/names"
[ -s "$tmp/names" ] || fail "no version in $kernel"
python3 -I "$root/src/p6-gdb/names.py" --list "$kernel" > "$tmp/all" || fail "no names in $kernel"
LC_ALL=C awk 'NF == 2 && $2 !~ /(Patch_|\.eh$|^\.L|^__func__)/ { sub(/^(0x)?0*/, "", $1); if ($1 != "") printf "%16s %s\n", $1, $2 }' "$tmp/all" |
  LC_ALL=C sort | awk '{ if (NR > 1 && $1 != at) print at, name; at = $1; name = $2 } END { print at, name }' >> "$tmp/names"

cp "$first" "$tmp/disk.img"
chmod 644 "$tmp/disk.img"
hdiutil attach -quiet -nobrowse -owners off -imagekey diskimage-class=CRawDiskImage -mountpoint "$tmp/mnt" "$tmp/disk.img"
rm "$tmp/mnt/private/var/root/.profile" "$tmp/mnt/private/var/root/commands"
if [ -n "$commands" ]; then
  cat "$commands" > "$tmp/mnt/private/var/root/commands"
  cat "$root/src/p6-root/commands/profile.sh" > "$tmp/mnt/private/var/root/.profile"
fi
cp -f "$tmp/bin"/* "$tmp/mnt/usr/local/bin/"
chmod 755 "$tmp/mnt/usr/local/bin"/*
mkdir -p "$tmp/mnt/usr/local/share"
cp "$tmp/names" "$tmp/mnt/usr/local/share/kernel.names"
rm -rf "$tmp/mnt/.fseventsd" "$tmp/mnt/.Trashes" "$tmp/mnt/.Spotlight-V100"
hdiutil detach -quiet "$tmp/mnt"
chmod 444 "$tmp/disk.img"
# the same program and names for a system that starts from a disk of its own
mkdir -p "${disk%.img}"
cp -f "$tmp/bin/measure" "$tmp/names" "${disk%.img}/"
mv "$tmp/disk.img" "$disk"
echo "$disk"
