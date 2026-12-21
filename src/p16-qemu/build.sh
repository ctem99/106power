#!/bin/bash
# P16: builds the project's QEMU fork for this Mac: the release tarball of QEMU 11.1.4 with the patch series
# of src/p16-qemu/, for ppc-softmmu and ppc64-softmmu, into work/p16-qemu/$(uname -m)/ (work/ is ignored; host builds by
# architecture, /Volumes/osport/common/docs/Notes.md "Host").
#   tarball  R/tools/qemu/qemu-11.1.4/qemu-11.1.4.tar.xz (R: /Volumes/osport/resources), refused unless its sha256 is
#            TARBALL_SHA256 below, the value of R/tools/qemu/_SOURCE.md line 57 (gpg-verified there, lines 56-58)
#   series   src/p16-qemu/series: the patch folders under patches/ beside it, in the order they apply, one per line
#            (blank lines skipped); each folder's *.patch files apply in name order (LC_ALL=C) with patch -p1
#   Origin   every patch carries a line "Origin: <tree under R> <commit>" before its first diff line (D23: each patch
#            names the commit it comes from); a patch the project wrote itself carries "Origin: 106power <plan part>" (as
#            "Origin: 106power P6"); the whole series is checked before anything is unpacked
#   OpenBIOS the patch folder patches/openbios-ppc/ beside the series file, when it is there: its *.patch files (with
#            Origin lines, checked as above) apply in name order with patch -p1 to the tarball's roms/openbios, which is
#            then built in the docker image OPENBIOS_IMAGE below as /Volumes/osport/projects/106power/build/openbios-mini/
#            build.sh does (config/scripts/switch-arch qemu-ppc && make build-verbose); its obj-ppc/openbios-qemu.elf
#            replaces the tarball's pc-bios/openbios-ppc before configure, so the install's share/qemu/openbios-ppc is it.
#            The series file cannot name openbios-ppc (its patches are not for the QEMU tree).
#   G5       when the series names the folder g5 (the G5 machine series of cat7-qemu G5-openbios), the G5 machine's
#            firmware is built too: G5_OPENBIOS_TREE at G5_OPENBIOS_COMMIT below (cat7-openbios G5-openbios,
#            R/tools/openbios/_SOURCE.md line 14), taken with git archive into openbios-g5/ of the work folder and built
#            in the same docker image the same way; its obj-ppc/openbios-qemu.elf is installed as share/qemu/
#            openbios-ppc-g5, the name the series' hw/ppc/mac_newworld.c loads for the U3 machine (a 970 CPU) when no
#            -bios is given (patches/g5/0003, its Ported line), while mac99 with a G4 keeps openbios-ppc.
# Steps: the checks above; src/, build/ and install/ of the work folder removed and the tarball unpacked into src/; the
# patches applied, each first tried with --dry-run, stopping at the first that does not apply; OpenBIOS patched, built
# and put in place (above); with g5, the G5 OpenBIOS built (above); configure with the options
# of cat7-qemu G5-openbios README.rst "Building" (lines 64-69) for both targets and --prefix install/; make; make install;
# install/BUILD.txt written (as /Volumes/osport/common/qemu-aos-arm64/BUILD.txt): the tarball's sha256, each patch's name,
# sha256 and Origin line, the configure options, each binary's --version line and sha256, and with patches/openbios-ppc/
# the docker image's id and the installed openbios-ppc's sha256; with g5, the G5 OpenBIOS commit and the installed
# openbios-ppc-g5's sha256.
# Environment: P16_TARBALL names another tarball (still checked against TARBALL_SHA256), P16_SERIES another series file
# (its folders under patches/ beside it); both for tests/p16/build.sh. P16_WORK names another work folder in place of
# work/p16-qemu/$(uname -m) (src/p2-guests/run.sh in a worktree builds into the main checkout's). P16_JOBS sets how many
# compile jobs run at once (default: one per processor of this Mac).
# Needs: Xcode command line tools, Python 3.9 or later (QEMU's configure), and from Homebrew glib, pixman, pkgconf,
# ninja and libslirp (--enable-slirp); with patches/openbios-ppc/ or g5, docker with the image OPENBIOS_IMAGE; with g5, git
# and G5_OPENBIOS_TREE; with vgpu, shaderc and spirv-cross from Homebrew (the series' hw/display/meson.build requires
# both for the R300 fragment programs), and vulkan-loader with molten-vk when the device's renderer=vulkan is wanted
# (found by pkg-config, optional).
# Exits 0 when the fork is built and BUILD.txt written; 1 when a check refuses or a step fails; 2 on a usage error.
set -euo pipefail

VERSION=11.1.4
TARBALL_SHA256=2ec793f6eb71425797906837e05f7539df2ba580810d5bcfcbb06f2dc9b07458
CONFIGURE_OPTS=("--target-list=ppc-softmmu,ppc64-softmmu" --enable-cocoa --enable-slirp)
BINARIES=(qemu-system-ppc qemu-system-ppc64)
OPENBIOS_IMAGE=aos41femac/openbios-builder:bookworm
OPENBIOS_FOLDER=openbios-ppc
G5_FOLDER=g5
G5_OPENBIOS_TREE=/Volumes/osport/resources/tools/openbios/cat7-openbios
G5_OPENBIOS_COMMIT=de698b8e0edc03800dfe454dc369cc4d67a97866
G5_FIRMWARE=openbios-ppc-g5

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tarball=${P16_TARBALL:-/Volumes/osport/resources/tools/qemu/qemu-$VERSION/qemu-$VERSION.tar.xz}
series=${P16_SERIES:-$here/series}
work=${P16_WORK:-$root/work/p16-qemu/$(uname -m)}

[ $# -eq 0 ] || { echo "usage: $0 (P16_TARBALL, P16_SERIES, P16_WORK, P16_JOBS in the environment)" >&2; exit 2; }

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
g5=0
while IFS= read -r folder || [ -n "$folder" ]; do
  [ -n "$folder" ] || continue
  [[ $folder =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || refuse "series $series: '$folder' is not a folder name"
  [ "$folder" != "$OPENBIOS_FOLDER" ] || refuse "series $series names $OPENBIOS_FOLDER, whose patches are for roms/openbios"
  [ -d "$patch_root/$folder" ] || refuse "series $series names $folder, but $patch_root/$folder is not a folder"
  [ "$folder" != "$G5_FOLDER" ] || g5=1
  found=0
  while IFS= read -r p; do
    patches+=("$folder/$p"); found=1
  done < <(cd "$patch_root/$folder" && find . -maxdepth 1 -type f -name '*.patch' | sed 's|^\./||' | LC_ALL=C sort)
  [ $found -eq 1 ] || refuse "series folder $patch_root/$folder holds no *.patch file"
done < "$series"

# The OpenBIOS patches, when patches/openbios-ppc/ is there
ob_patches=()
if [ -d "$patch_root/$OPENBIOS_FOLDER" ]; then
  while IFS= read -r p; do
    ob_patches+=("$OPENBIOS_FOLDER/$p")
  done < <(cd "$patch_root/$OPENBIOS_FOLDER" && find . -maxdepth 1 -type f -name '*.patch' | sed 's|^\./||' | LC_ALL=C sort)
  [ ${#ob_patches[@]} -gt 0 ] || refuse "folder $patch_root/$OPENBIOS_FOLDER holds no *.patch file"
fi
if [ ${#ob_patches[@]} -gt 0 ] || [ $g5 -eq 1 ]; then
  command -v docker >/dev/null || refuse "the OpenBIOS builds need docker, which is not on PATH"
  ob_image_id=$(docker image inspect "$OPENBIOS_IMAGE" --format '{{.Id}}' 2>/dev/null) \
    || refuse "the OpenBIOS builds need the docker image $OPENBIOS_IMAGE, which docker does not have"
fi
if [ $g5 -eq 1 ]; then
  git -C "$G5_OPENBIOS_TREE" cat-file -e "$G5_OPENBIOS_COMMIT^{commit}" 2>/dev/null \
    || refuse "$G5_FOLDER needs commit $G5_OPENBIOS_COMMIT of $G5_OPENBIOS_TREE, which git cannot find"
fi

# The Origin line of a patch: the first "Origin: " line before the first line that starts a diff ("diff " or "--- ")
origin_of() {
  awk '/^(diff |--- )/ { exit } /^Origin: / { print; exit }' "$1"
}
for p in ${patches[@]+"${patches[@]}"} ${ob_patches[@]+"${ob_patches[@]}"}; do
  f=$patch_root/$p
  [ -r "$f" ] || refuse "cannot read patch $f"
  o=$(origin_of "$f")
  [ -n "$o" ] || refuse "patch $p has no Origin line before its first diff (D23: Origin: <tree under R> <commit>)"
  [[ $o =~ ^Origin:\ 106power\ P[1-9][0-9]*$ || $o =~ ^Origin:\ [A-Za-z0-9._-][A-Za-z0-9._/-]*\ [0-9a-f]{7,40}$ ]] \
    || refuse "patch $p: '$o' is not 'Origin: <tree under R> <commit>' nor 'Origin: 106power <plan part>'"
done

# Unpack
echo "build: tarball $tarball sha256 $tar_sha"
rm -rf "$work/src" "$work/build" "$work/install" "$work/openbios-g5"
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

# OpenBIOS: patched, built in docker, put in place of the tarball's pc-bios/openbios-ppc
if [ ${#ob_patches[@]} -gt 0 ]; then
  ob_src=$work/src/roms/openbios
  [ -d "$ob_src/config/scripts" ] || refuse "the tarball has no OpenBIOS tree at roms/openbios"
  for p in "${ob_patches[@]}"; do
    f=$patch_root/$p
    if ! out=$(cd "$ob_src" && patch -p1 --forward --batch --dry-run < "$f" 2>&1); then
      echo "$out" >&2
      refuse "patch $p does not apply to roms/openbios; stopped there"
    fi
    (cd "$ob_src" && patch -p1 --forward --batch --silent < "$f")
    echo "build: applied $p to roms/openbios"
  done
  echo "build: OpenBIOS in $OPENBIOS_IMAGE $ob_image_id"
  docker run --rm --platform linux/amd64 -v "$ob_src:/src" -w /src "$OPENBIOS_IMAGE" \
    sh -c 'config/scripts/switch-arch qemu-ppc && make build-verbose'
  ob_elf=$ob_src/obj-ppc/openbios-qemu.elf
  [ -s "$ob_elf" ] || refuse "the OpenBIOS build made no $ob_elf"
  cp "$ob_elf" "$work/src/pc-bios/openbios-ppc"
  echo "build: pc-bios/openbios-ppc is the built $ob_elf, sha256 $(sha256 "$ob_elf")"
fi

# The G5 machine's OpenBIOS: cat7-openbios G5-openbios, taken with git archive and built in docker
if [ $g5 -eq 1 ]; then
  g5_src=$work/openbios-g5
  mkdir -p "$g5_src"
  git -C "$G5_OPENBIOS_TREE" archive "$G5_OPENBIOS_COMMIT" | tar -x -C "$g5_src"
  [ -d "$g5_src/config/scripts" ] || refuse "git archive of $G5_OPENBIOS_COMMIT gave no OpenBIOS tree"
  echo "build: G5 OpenBIOS $G5_OPENBIOS_TREE $G5_OPENBIOS_COMMIT in $OPENBIOS_IMAGE $ob_image_id"
  docker run --rm --platform linux/amd64 -v "$g5_src:/src" -w /src "$OPENBIOS_IMAGE" \
    sh -c 'config/scripts/switch-arch qemu-ppc && make build-verbose'
  g5_elf=$g5_src/obj-ppc/openbios-qemu.elf
  [ -s "$g5_elf" ] || refuse "the G5 OpenBIOS build made no $g5_elf"
  echo "build: the G5 OpenBIOS is $g5_elf, sha256 $(sha256 "$g5_elf")"
fi

# Configure, build, install
jobs=${P16_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 4)}
(cd "$work/build" && "$work/src/configure" "${CONFIGURE_OPTS[@]}" --prefix="$work/install")
make -C "$work/build" -j"$jobs"
make -C "$work/build" install
if [ $g5 -eq 1 ]; then
  cp "$g5_elf" "$work/install/share/qemu/$G5_FIRMWARE"
fi

# The record
{
  echo "qemu $VERSION, built by 106power src/p16-qemu/build.sh"
  echo "tarball $(basename "$tarball") sha256 $tar_sha"
  echo "series $series"
  for p in ${patches[@]+"${patches[@]}"}; do
    echo "$p sha256 $(sha256 "$patch_root/$p") $(origin_of "$patch_root/$p")"
  done
  for p in ${ob_patches[@]+"${ob_patches[@]}"}; do
    echo "$p sha256 $(sha256 "$patch_root/$p") $(origin_of "$patch_root/$p")"
  done
  if [ ${#ob_patches[@]} -gt 0 ]; then
    installed=$work/install/share/qemu/openbios-ppc
    cmp -s "$installed" "$ob_elf" || refuse "make install did not install the built OpenBIOS as $installed"
    echo "openbios-ppc built from the tarball's roms/openbios with $OPENBIOS_FOLDER/ in $OPENBIOS_IMAGE $ob_image_id"
    echo "openbios-ppc sha256 $(sha256 "$installed")"
  fi
  if [ $g5 -eq 1 ]; then
    g5_installed=$work/install/share/qemu/$G5_FIRMWARE
    cmp -s "$g5_installed" "$g5_elf" || refuse "the G5 OpenBIOS is not installed as $g5_installed"
    echo "$G5_FIRMWARE built from tools/openbios/cat7-openbios $G5_OPENBIOS_COMMIT (git archive) in $OPENBIOS_IMAGE $ob_image_id"
    echo "$G5_FIRMWARE sha256 $(sha256 "$g5_installed")"
  fi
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
