#!/bin/bash
# Builds the programs that load kernel extensions for Mac OS X 10.5.8 on the 64-bit kernel: kextd, kextload, kextunload and
# kextstat of kext_tools-180.2.1, with the kext library of IOKitUser-514.16.50 linked in, 32-bit PowerPC, for 10.5.
# Mac OS X 10.5.8's own (kext_tools-117.4) ask the kernel by kmod_control(), which xnu-1504 answers with "not supported", and
# judge an extension by the processor they run on, not by the kernel. With them come the programs of parts of System Profiler:
# the Extensions list, SPExtensionsReporter.m, on the same library, and those of an IBM machine, on opaltree.h: Hardware (SPHardwareReporter.m), Memory
# (SPMemorySlotsReporter.m), Cluster, Firmware, Vital Product Data, Sensors and Accelerators (SP<name>Reporter.m).
#
# The sources are read from the archive of Apple's published source and changed by patches/ in order; compat.c holds what
# the library asks for and 10.5 has not.
#
# Usage: src/p20-kextd/build.sh <folder>
#   The programs are in <folder>/bin, the changed sources in <folder>/src. A folder made from the same sources is left as it is.
# Exits 0 when all are there, 1 when a step fails, 2 on usage.
set -euo pipefail

[ $# -eq 1 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
apple=/Volumes/osport/resources/os/src/macosx
darwin=$apple/apple.powerpc.darwin10/src/powerpc
kit=$main/work/p2-kextbuild
sdk=$kit/sdk/10A190 libs=$main/work/p36/MacOSX10.5.sdk gcc=$kit/gcc/usr/libexec/gcc
fail() { echo "p20-kextd: $*" >&2; exit 1; }

sum=$(cat "$here/build.sh" "$here"/*.[chm] "$here"/patches/*.patch | shasum -a 256 | cut -c1-64)
mkdir -p "$1"; out=$(cd "$1" && pwd)
[ "$(cat "$out/stamp" 2>/dev/null)" != "$sum" ] || exit 0
for d in "$sdk" "$libs" "$gcc" "$kit/ld64/ld64" "$darwin"; do [ -e "$d" ] || fail "$d is not there"; done
tools=$("$root/src/p6-xnu/tools.sh") || fail "no mig"

rm -rf "$out/src" "$out/include" "$out/made" "$out/bin" "$out/stamp"
mkdir -p "$out"/{src/kext_tools,src/IOKitUser,src/xnu,include/IOKit/storage/RAID,include/System,include/CoreFoundation,include/mach,made,bin}
git -C "$apple/kext_tools" archive kext_tools-180.2.1 | tar x -C "$out/src/kext_tools"
git -C "$apple/IOKitUser" archive IOKitUser-514.16.50 kext.subproj | tar x -C "$out/src/IOKitUser"
git -C "$apple/xnu" archive xnu-1504.15.3 libkern/libkern libkern/kxld/kxld_copyright.c libkern/kxld/kxld_util.h osfmk/kextd \
  osfmk/mach/host_priv.defs osfmk/mach/kmod.h iokit/IOKit/IOKitServer.h | tar x -C "$out/src/xnu"
for p in "$here"/patches/*.patch; do patch -s -d "$out/src" -p1 < "$p" || fail "$p does not fit"; done
ln -s ../../src/IOKitUser/kext.subproj "$out/include/IOKit/kext"
ln -s ../../src/xnu/libkern/libkern "$out/include/System/libkern"
ln -s ../../src/xnu/osfmk/kextd "$out/include/System/kextd"
ln -s ../src/xnu/libkern/libkern/{kxld,kxld_types}.h "$out/include/"
ln -s ../../src/xnu/iokit/IOKit/IOKitServer.h "$out/include/IOKit/"
cp "$darwin/AppleRAID-4.0.6/AppleRAIDUserLib.h" "$out/include/IOKit/storage/RAID/"
cp "$darwin"/CF-550.43/{CFPriv,CFBundlePriv,CFRuntime}.h "$out/include/CoreFoundation/"

cd "$out/made"
flags=(-D__APPLE__ -D__MACH__ -mmacosx-version-min=10.5)
includes=(-I"$out/made" -I"$out/include" -I"$out/include/mach" -I"$out/src/kext_tools" -I"$out/src/IOKitUser/kext.subproj")
mig() { # mig <defs> <option> ...
  local defs=$1; shift
  PATH=$tools/usr/bin:$PATH "$tools/1504/usr/bin/mig" -arch ppc -isysroot "$sdk" "${flags[@]}" "${includes[@]}" "$@" "$defs" > "$out/made/mig.txt" 2>&1 \
    || { tail -20 "$out/made/mig.txt" >&2; fail "mig does not take $defs"; }
}
k=$out/src/kext_tools i=$out/src/IOKitUser/kext.subproj x=$out/src/xnu
mig "$k/kextd_mach.defs" -user kextd_machUser.c -server kextd_machServer.c -header kextd_mach.h -sheader kextd_machServer.h
mig "$k/kextmanager.defs" -user kextmanagerUser.c -server kextmanagerServer.c -header kextmanager.h -sheader kextmanagerServer.h
mig "$i/kextmanager_mig.defs" -user kextmanager_migUser.c -server /dev/null -header kextmanager_mig.h
mig "$x/osfmk/mach/host_priv.defs" -user host_privUser.c -server /dev/null -header "$out/include/mach/host_priv.h"

compile() { # compile <file.c> <object> <flag> ...
  local c=$1 o=$2; shift 2
  local cc1=cc1; [ "${c%.m}" = "$c" ] || cc1=cc1obj
  arch -x86_64 "$gcc/powerpc-apple-darwin10/4.2.1/$cc1" -quiet -nostdinc "${includes[@]}" \
    -isystem "$kit/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/include" -isystem "$sdk/usr/include" "-F$sdk/System/Library/Frameworks" \
    "${flags[@]}" "$@" -m32 -fPIC -Os -std=gnu99 -Wall "$c" -o "$o.s" 2> "$o.txt" || { grep -m12 'error' "$o.txt" >&2; fail "$c is not compiled"; }
  arch -x86_64 "$gcc/darwin/ppc/as" -arch ppc -o "$o" "$o.s"
}
library=()
for f in OSKext OSKextVersion fat_util macho_util misc_util printPList_new KextManager; do compile "$i/$f.c" "$f.o" -DcreateUTF8CStringForCFString=kextLibraryUTF8CString; library+=("$f.o"); done
for f in "$here/compat.c" "$x/libkern/kxld/kxld_copyright.c" kextmanager_migUser.c host_privUser.c "$k/kext_tools_util.c"; do o=$(basename "$f" .c).o; compile "$f" "$o" -I"$x/libkern/kxld"; library+=("$o"); done
compile "$here/volumes.c" volumes.o -DKEXTD
daemon=(volumes.o)
for f in kextd_main kextd_request kextd_personalities kextd_mig_server kextd_usernotification kextd_serialize_kextload fork_program; do
  compile "$k/$f.c" "$f.o" -DKEXTD; daemon+=("$f.o")
done
for f in kextd_machServer kextmanagerServer; do compile "$f.c" "$f.o"; daemon+=("$f.o"); done
for f in kextload_main kextunload_main kextstat_main; do compile "$k/$f.c" "$f.o"; done

link() { # link <program> <start> <object or option> ...
  local p=$1 start=$2; shift 2
  arch -x86_64 "$kit/ld64/ld64" -arch ppc -macosx_version_min 10.5 -dead_strip -syslibroot "$libs" -o "$out/bin/$p" "$libs/usr/lib/$start" "$@" "${library[@]}" \
    -framework CoreFoundation -framework IOKit -framework Security -framework SystemConfiguration -lbsm -lz -lSystem "$kit/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/libgcc.a" 2> "$p.txt" \
    || { head -40 "$p.txt" >&2; fail "$p is not linked"; }
}
link kextd crt1.10.5.o "${daemon[@]}"
link kextload crt1.10.5.o kextload_main.o
link kextunload crt1.10.5.o kextunload_main.o
link kextstat crt1.10.5.o kextstat_main.o
for r in SPExtensionsReporter SPHardwareReporter SPMemorySlotsReporter SPClusterReporter SPFirmwareReporter SPVitalProductDataReporter SPSensorsReporter \
  SPAcceleratorsReporter; do
  compile "$here/$r.m" $r.o
  link $r bundle1.o -bundle -exported_symbol .objc_class_name_$r $r.o -F"$libs/System/Library/PrivateFrameworks" -framework SPSupport -framework Foundation -framework IOKit -lobjc
done
echo "$sum" > "$out/stamp"
