#!/bin/bash
# P36: builds Mesa's r300 driver for Mac OS X 10.5 on PowerPC, over RadeonAccel.kext (src/p36-accel), with Firebrand's build.
#   Firebrand  R/soft/macosx/ppc/firebrand (R: /Volumes/osport/resources), commit 8e91246: radeonni/, with firebrand/*.patch
#   Mesa       26.2.4, R/soft/linux/ppc/mesa-26.2.4, with Firebrand's patches, then mesa/patches/*.patch; mesa/winsys is the
#              radeon_winsys over the kext's user client
#   compiler   powerpc-apple-darwin9 GCC 15.3 of toolchain.sh, with the MacOSX10.5.sdk of Xcode 3.1.4
#   work       the main checkout's work/p36-gl/: firebrand/ (the sources put together), build/ (Firebrand's build folder), build.log
# What is there and still right is kept: Mesa's tree until a patch changes, the rest by ninja.
# Needs: from Homebrew python3, ninja and bison; the network once, for the Python packages Firebrand names.
# Usage: src/p36-gl/build.sh model [ppc|ppc64]     r300_model of src/p36-r300, for the guest
# Usage: src/p36-gl/build.sh bundle [ppc|ppc64|fat]     RadeonAccelGL.bundle, the OpenGL driver, for /System/Library/Extensions
#   P36_JOBS: compile jobs at once, 6 if not set
# Prints the path of what it built. Exits 0 when it is built; 1 when a step fails; 2 on a usage or read error.
set -euo pipefail

usage() { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
[ $# -ge 1 ] && [ $# -le 2 ] || usage
slice=${2:-ppc}
case "$1-$slice" in *-ppc|*-ppc64|bundle-fat) ;; *) usage ;; esac
case "$1" in
  model) only=src/gallium/targets/r300-model/r300_model ;;
  bundle) only= ;;
  *) usage ;;
esac
here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
resources=/Volumes/osport/resources
firebrand=$resources/soft/macosx/ppc/firebrand
commit=8e91246
mesa=$resources/soft/linux/ppc/mesa-26.2.4/mesa-26.2.4.tar.xz
work=$main/work/p36-gl
toolchain=/Volumes/osport/common/gcc-darwin9-$(uname -m)
bison=$(brew --prefix bison)/bin
for f in "$mesa" "$firebrand/radeonni/build-gl.sh" "$toolchain/BUILD.txt" "$bison/bison"; do
  [ -r "$f" ] || { echo "build: cannot read $f" >&2; exit 2; }
done
mkdir -p "$work/build/dl"
log=$work/build.log
step() { # runs a command, its output in the log
  "$@" >> "$log" 2>&1 || { echo "build: failed: $* (see $log)" >&2; /usr/bin/grep -E 'error|FAILED' "$log" | head -8 >&2; tail -4 "$log" >&2; exit 1; }
}
: > "$log"

rm -rf "$work/firebrand"
mkdir "$work/firebrand"
git -C "$firebrand" archive "$commit" radeonni | tar -C "$work/firebrand" -xf -
for p in "$here"/firebrand/*.patch; do step patch -d "$work/firebrand" -p1 --batch --forward -i "$p"; done
radeonni=$work/firebrand/radeonni
step /bin/cp -p "$here"/mesa/patches/*.patch "$radeonni/mesa/patches/"
step /bin/cp -pR "$here/mesa/r300-model" "$radeonni/mesa/r300-model"
step /bin/cp -p "$here"/../p36-r300/r300_model.c "$here"/mesa/winsys/accel_winsys.[ch] "$here/../p36-accel/AccelUser.h" "$radeonni/mesa/r300-model/"
step /bin/cp -p "$here"/mesa/target/r300_target.c "$here"/mesa/winsys/accel_winsys.[ch] "$here/../p36-accel/AccelUser.h" "$radeonni/mesa/target/"
ln -sf "$mesa" "$work/build/dl/"

# Apple's tools first, for the GNU ones the script does not expect; but not Apple's python3, too old for Mako 1.4.3
mkdir -p "$work/bin"
printf '#!/bin/sh\nexec "%s/bin/python3" "$@"\n' "$(brew --prefix)" > "$work/bin/python3"
chmod +x "$work/bin/python3"
export PATH="$work/bin:$bison:/usr/bin:/bin:/usr/sbin:/sbin:$(brew --prefix)/bin"
export LEOPARD_TOOLCHAIN=$toolchain LEOPARD_SDK=$toolchain/sdk.apple FIREBRAND_BUILD=$work/build JOBS=${P36_JOBS:-6}
# in another order of sorting the script's last check of the bundle ends on a line that is no library, and fails
export LC_ALL=C
export RDN_DRIVERS=r300,r600,softpipe RDN_ONLY=$only
step nice "$radeonni/build-gl.sh" "$slice"
if [ "$only" ]; then
  echo "$work/build/gl-build/$slice/mesa/$only"
  exit 0
fi
bundle=$work/RadeonAccelGL.bundle
rm -rf "$bundle"
mkdir -p "$bundle/Contents/MacOS"
cp "$here/Info.plist" "$bundle/Contents/"
cp "$work/build/gl/RadeonNIGLDriver.bundle/Contents/MacOS/RadeonNIGLDriver" "$bundle/Contents/MacOS/RadeonAccelGL"
echo "$bundle"
