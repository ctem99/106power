#!/bin/bash
# P36: builds r300_model (r300_model.c), Mesa's r300 driver and its software driver in one program for this Mac.
#   Mesa     26.1.8, R/soft/linux/ppc/mesa-26.1.8/mesa-26.1.8 (R: /Volumes/osport/resources; origin and sha256 in the
#            _SOURCE.md beside it), copied to the work folder, with patches/*.patch and this folder's sources as
#            src/gallium/targets/r300-model
#   tools    meson, Mako and PyYAML of the versions below, by pip into a venv of the work folder
#   work     the main checkout's work/p36-r300/$(uname -m)/: mesa/, build/, venv/, build.log
# What is there and still right is kept: Mesa's copy until a patch changes, the rest by ninja.
# Needs: Xcode's command line tools; from Homebrew python3, ninja and bison (Mesa wants a newer one than macOS has).
# Usage: src/p36-r300/build.sh      (P36_JOBS: compile jobs at once, 3 if not set)
# Prints the program's path. Exits 0 when it is built; 1 when a step fails; 2 on a usage or read error.
set -euo pipefail

[ $# -eq 0 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
source=/Volumes/osport/resources/soft/linux/ppc/mesa-26.1.8/mesa-26.1.8
work=$main/work/p36-r300/$(uname -m)
bison=$(brew --prefix bison)/bin
packages="meson==1.9.1 Mako==1.4.3 PyYAML==6.0.5 packaging==26.4"
for f in "$source/VERSION" "$bison/bison"; do
  [ -r "$f" ] || { echo "build: cannot read $f" >&2; exit 2; }
done
mkdir -p "$work"
log=$work/build.log
step() { # runs a command, its output in the log
  "$@" >> "$log" 2>&1 || { echo "build: failed: $* (see $log)" >&2; tail -5 "$log" >&2; exit 1; }
}
: > "$log"

if [ "$(cat "$work/venv/packages" 2>/dev/null)" != "$packages" ]; then
  rm -rf "$work/venv"
  step python3 -m venv "$work/venv"
  step "$work/venv/bin/pip" install --disable-pip-version-check $packages
  echo "$packages" > "$work/venv/packages"
fi
export PATH="$bison:$work/venv/bin:$PATH"

patches=$(cat "$here"/patches/*.patch | shasum -a 256)
if [ "$(cat "$work/mesa/.patches" 2>/dev/null)" != "$patches" ]; then
  rm -rf "$work/mesa" "$work/build"
  step /bin/cp -Rc "$source" "$work/mesa"
  for p in "$here"/patches/*.patch; do step patch -d "$work/mesa" -p1 -i "$p"; done
  echo "$patches" > "$work/mesa/.patches"
fi
target=$work/mesa/src/gallium/targets/r300-model
mkdir -p "$target"
for f in "$here"/*.c "$here"/*.h "$here/meson.build"; do
  cmp -s "$f" "$target/$(basename "$f")" || step /bin/cp "$f" "$target/"
done

if [ ! -f "$work/build/build.ninja" ]; then
  rm -rf "$work/build"
  step meson setup "$work/build" "$work/mesa" --wrap-mode=nodownload -Dbuildtype=debugoptimized -Dc_std=c11 \
    -Dgallium-drivers=r300,softpipe -Dvulkan-drivers= -Dplatforms= -Degl=disabled -Dglx=disabled -Dgbm=disabled \
    -Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dllvm=disabled -Dzstd=disabled -Dvideo-codecs= \
    -Dgallium-va=disabled -Dxmlconfig=disabled -Dshader-cache=disabled -Dvalgrind=disabled -Dlibunwind=disabled \
    -Dspirv-tools=disabled
fi
step nice ninja -j"${P36_JOBS:-3}" -C "$work/build" src/gallium/targets/r300-model/r300_model
echo "$work/build/src/gallium/targets/r300-model/r300_model"
