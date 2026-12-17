#!/bin/bash
# P16: builds the project's QEMU fork for this Mac: the release tarball of QEMU 11.1.4 with the patch series
# of src/p16-qemu/, for ppc-softmmu and ppc64-softmmu, into work/p16-qemu/$(uname -m)/ (work/ is ignored; host builds by
# architecture, /Volumes/osport/common/docs/Notes.md "Host").
#   tarball  R/tools/qemu/qemu-11.1.4/qemu-11.1.4.tar.xz (R: /Volumes/osport/resources), refused unless its sha256 is
#            TARBALL_SHA256 below, the value of R/tools/qemu/_SOURCE.md line 57 (gpg-verified there, lines 56-58)
#   series   src/p16-qemu/series: the patch folders under patches/ beside it, in the order they apply, one per line
#            (blank lines skipped); each folder's *.patch files apply in name order (LC_ALL=C) with patch -p1
#   Origin   every patch carries a line "Origin: <tree under R> <commit>" before its first diff line (D23: each patch
#            names the commit it comes from); the whole series is checked before anything is unpacked
# Steps: the checks above; src/, build/ and install/ of the work folder removed and the tarball unpacked into src/; the
# patches applied, each first tried with --dry-run, stopping at the first that does not apply; configure with the options
# of cat7-qemu G5-openbios README.rst "Building" (lines 64-69) for both targets and --prefix install/; make; make install;
# install/BUILD.txt written (as /Volumes/osport/common/qemu-aos-arm64/BUILD.txt): the tarball's sha256, each patch's name,
# sha256 and Origin line, the configure options, each binary's --version line and sha256.
# Environment: P16_TARBALL names another tarball (still checked against TARBALL_SHA256), P16_SERIES another series file
# (its folders under patches/ beside it); both for tests/p16/build.sh.
# Needs: Xcode command line tools, Python 3.9 or later (QEMU's configure), and from Homebrew glib, pixman, pkgconf,
# ninja and libslirp (--enable-slirp).
# Exits 0 when the fork is built and BUILD.txt written; 1 when a check refuses or a step fails; 2 on a usage error.
set -euo pipefail

VERSION=11.1.4
TARBALL_SHA256=2ec793f6eb71425797906837e05f7539df2ba580810d5bcfcbb06f2dc9b07458
CONFIGURE_OPTS=("--target-list=ppc-softmmu,ppc64-softmmu" --enable-cocoa --enable-slirp)
BINARIES=(qemu-system-ppc qemu-system-ppc64)

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tarball=${P16_TARBALL:-/Volumes/osport/resources/tools/qemu/qemu-$VERSION/qemu-$VERSION.tar.xz}
series=${P16_SERIES:-$here/series}
work=$root/work/p16-qemu/$(uname -m)

[ $# -eq 0 ] || { echo "usage: $0 (P16_TARBALL, P16_SERIES in the environment)" >&2; exit 2; }

refuse() { echo "build: refused: $*" >&2; exit 1; }
sha256() { shasum -a 256 "$1" | cut -d' ' -f1; }

# The tarball
[ -f "$tarball" ] && [ -r "$tarball" ] || refuse "cannot read tarball $tarball"
tar_sha=$(sha256 "$tarball")
[ "$tar_sha" = "$TARBALL_SHA256" ] || refuse "tarball $tarball has sha256 $tar_sha, not $TARBALL_SHA256 (R/tools/qemu/_SOURCE.md line 57)"

# The series: folders, patches, Origin lines, all checked before the work folder is touched
[ -f "$series" ] && [ -r "$series" ] || refuse "cannot read series $series"
patch_root=$(cd "$(dirname "$series")" && pwd)/patches
patches=()
while IFS= read -r folder || [ -n "$folder" ]; do
  [ -n "$folder" ] || continue
  [[ $folder =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || refuse "series $series: '$folder' is not a folder name"
  [ -d "$patch_root/$folder" ] || refuse "series $series names $folder, but $patch_root/$folder is not a folder"
  found=0
  while IFS= read -r p; do
    patches+=("$folder/$p"); found=1
  done < <(cd "$patch_root/$folder" && find . -maxdepth 1 -type f -name '*.patch' | sed 's|^\./||' | LC_ALL=C sort)
  [ $found -eq 1 ] || refuse "series folder $patch_root/$folder holds no *.patch file"
done < "$series"

# The Origin line of a patch: the first "Origin: " line before the first line that starts a diff ("diff " or "--- ")
origin_of() {
  awk '/^(diff |--- )/ { exit } /^Origin: / { print; exit }' "$1"
}
for p in ${patches[@]+"${patches[@]}"}; do
  f=$patch_root/$p
  [ -r "$f" ] || refuse "cannot read patch $f"
  o=$(origin_of "$f")
  [ -n "$o" ] || refuse "patch $p has no Origin line before its first diff (D23: Origin: <tree under R> <commit>)"
  [[ $o =~ ^Origin:\ [A-Za-z0-9._-][A-Za-z0-9._/-]*\ [0-9a-f]{7,40}$ ]] \
    || refuse "patch $p: '$o' is not 'Origin: <tree under R> <commit>'"
done

# Unpack
echo "build: tarball $tarball sha256 $tar_sha"
rm -rf "$work/src" "$work/build" "$work/install"
mkdir -p "$work/src" "$work/build"
tar -xJf "$tarball" -C "$work/src" --strip-components=1
[ -f "$work/src/configure" ] || refuse "the tarball did not unpack to a tree with configure"

# Apply
for p in ${patches[@]+"${patches[@]}"}; do
  f=$patch_root/$p
  if ! out=$(cd "$work/src" && patch -p1 --forward --batch --dry-run < "$f" 2>&1); then
    echo "$out" >&2
    refuse "patch $p does not apply; stopped there"
  fi
  (cd "$work/src" && patch -p1 --forward --batch --silent < "$f")
  echo "build: applied $p"
done

# Configure, build, install
jobs=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
(cd "$work/build" && "$work/src/configure" "${CONFIGURE_OPTS[@]}" --prefix="$work/install")
make -C "$work/build" -j"$jobs"
make -C "$work/build" install

# The record
{
  echo "qemu $VERSION, built by 106power src/p16-qemu/build.sh"
  echo "tarball $(basename "$tarball") sha256 $tar_sha"
  echo "series $series"
  for p in ${patches[@]+"${patches[@]}"}; do
    echo "$p sha256 $(sha256 "$patch_root/$p") $(origin_of "$patch_root/$p")"
  done
  echo "configure ${CONFIGURE_OPTS[*]} --prefix=$work/install"
  for b in "${BINARIES[@]}"; do
    x=$work/install/bin/$b
    [ -x "$x" ] || refuse "make install made no $x"
    echo "$b $("$x" --version | head -1)"
    echo "$b sha256 $(sha256 "$x")"
  done
} > "$work/install/BUILD.txt.part"
mv "$work/install/BUILD.txt.part" "$work/install/BUILD.txt"
echo "build: built $work/install (BUILD.txt)"
