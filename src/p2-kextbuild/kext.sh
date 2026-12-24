#!/bin/bash
# P2: builds one PowerPC kernel extension on this Mac with the tools toolchain.sh puts into work/p2-kextbuild/.
#
# Usage: src/p2-kextbuild/kext.sh -s SOURCE -p PLIST -H HEADERS -o OUT [option ...] FILE ...
#   -s SOURCE   the source folder; FILE, -I and -r are relative to it
#   -p PLIST    the Info.plist, with its values filled in (a "$(...)" or "${...}" left in it is refused), or
#               PROJECT.pbxproj:TARGET, the one a Project Builder project holds for that target (productSettingsXML)
#   -H HEADERS  10A96 or 10A190: the Kernel.framework headers of the 10.6 SDK on that DVD; or a folder with such headers
#               (IOKit/IOLib.h in it, in its Headers, or in its System/Library/Frameworks/Kernel.framework/Headers)
#   -o OUT      gets NAME.kext (NAME: PLIST's CFBundleName) and NAME.build: objects, commands.txt, messages.txt
#   -b BUILD    the system the kext is for, 10A96, 10A190 or 10.5.8: `parts.py link` must report nothing for it there
#               (default: HEADERS when it names a DVD; without one only the form of OSBundleLibraries is checked)
#   -k KEXT     a kext that is loaded beside it, for that check (repeatable; see parts.py)
#   -I DIR      an include folder (repeatable)      -D NAME[=VALUE]  a macro (repeatable)
#   -C OPTION   one more option of cc1 and cc1plus (repeatable)
#   -r PATH     a file or folder for Contents/Resources (repeatable)
#   -M START:STOP  start and stop functions of a kext that is no IOKit driver (either may be empty)
#   -a ARCH     ppc (default) or ppc64
#   -K HEADERS  for ppc64, the kernel it is for: the EXPORT_HDRS folder of a build of src/p20-xnu/build.sh. They come before those
#               of -H, which is 10A190 where it is not given
#   -j N        compile jobs at once (default 4)
#   -S          nothing is compiled: OUT gets NAME.parts/ with Info.plist, kmod_info.c and, a line each, options and files: what
#               Apple's compiler driver is given to build the same kext elsewhere. What the driver adds by itself is not among them
#   FILE        .c, .cpp, .cc, .cxx, .s or .S; the objects are linked in the order given
# Exits 0 with the path of the kext, 1 when a step fails (then OUT has no NAME.kext), 2 on usage.
#
# Options of the compiler: with -mkernel comes what kernel code needs: long calls, no floating point registers and no
# AltiVec in the kernel's code, no builtins, no common symbols, for C++ -fapple-kext without RTTI and exceptions
# (Apple's source gcc_42-5564, gcc/config: rs6000/rs6000.c lines 1240-1258 and 2355-2358, darwin.h lines 280-293,
# darwin.c lines 2499-2510; the disc's compiler is build 5621). A long call is a branch to a stub in the same function
# that jumps to any 32-bit address, with PPC_RELOC_JBSR, which the kernel's loader turns into a direct branch where that
# reaches; a short one reaches 32 MB, and a kext lies farther from the kernel than that. What gcc's driver adds for
# -mkernel is given here: -D__STATIC__ and `as -static` (darwin.h lines 162 and 300), for C++
# -D__private_extern__=extern (darwin.h line 305). -force_cpusubtype_ALL is what xnu passes for ppc (xnu-1228.15.4
# makedefs/MakeInc.def lines 307 and 333).
# For ppc64 the options are given one by one in place of -mkernel, whose long calls reach only addresses of 31 bits: a kext lies at an
# address of 64. The code is position-independent: what the kext has itself lies less than 2 GiB off, what it refers to elsewhere
# it finds by pointers that the kernel's loader fills in, and for a call the loader makes a stub in the kext (libkern/kxld as
# changed by src/p20-xnu/patches). No system has libraries for ppc64 kexts, so that OSBundleLibraries is checked in its form only.
# The compiler's library is left out: 64-bit code calls nothing in it.
# The kext is a relocatable object (MH_OBJECT), as Apple's ppc kexts of 10.5.8 and 10A190 are. Start and stop come from xnu's
# libkern/kmod: the C++ ones when an object has constructors (it refers to .constructors_used, .destructors_used), else the C
# ones. kmod_info is made of CFBundleIdentifier and CFBundleVersion.
# Two builds of the same source differ only where a source uses __DATE__ or __TIME__.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
parts=$root/src/p2-snowleopard/parts.py
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}

usage() { echo "kext: $*" >&2; sed -n '4s/^# //p' "$0" >&2; exit 2; }
fail() { echo "kext: $*" >&2; exit 1; }

source='' plist='' headers='' out='' build='' start='' stop='' jobs=4 arch=ppc of_kernel='' elsewhere=''
beside=() includes=() options=() resources=()
while getopts :s:p:H:o:b:k:I:D:C:r:M:j:a:K:S o; do
  case $o in
    s) source=$OPTARG ;; p) plist=$OPTARG ;; H) headers=$OPTARG ;; o) out=$OPTARG ;; b) build=$OPTARG ;;
    k) beside+=("$OPTARG") ;; I) includes+=(-I "$OPTARG") ;; D) options+=("-D$OPTARG") ;; C) options+=("$OPTARG") ;;
    r) resources+=("$OPTARG") ;; j) jobs=$OPTARG ;; a) arch=$OPTARG ;; K) of_kernel=$OPTARG ;;
    S) elsewhere=yes ;;
    M) case $OPTARG in *:*) start=${OPTARG%%:*} stop=${OPTARG#*:} ;; *) usage "-M takes START:STOP" ;; esac ;;
    *) usage "option -$OPTARG" ;;
  esac
done
shift $((OPTIND - 1))
if [ -n "$of_kernel" ]; then
  [ "$arch" = ppc64 ] || usage "-K is for ppc64"
  headers=${headers:-10A190}
  for d in osfmk libkern iokit pexpert bsd security; do
    [ -d "$of_kernel/$d" ] || usage "no folder $of_kernel/$d"
    includes+=(-I "$(cd "$of_kernel/$d" && pwd)")
  done
fi
[ -n "$source" ] && [ -n "$plist" ] && [ -n "$headers" ] && [ -n "$out" ] || usage "-s, -p, -H and -o are needed"
[ $# -gt 0 ] || usage "no source file"
[[ $jobs =~ ^[1-9][0-9]*$ ]] || usage "-j $jobs"
case $arch in ppc|ppc64) ;; *) usage "-a $arch" ;; esac
[ -z "$elsewhere" ] || [ "$arch${resources[*]+r}" = ppc ] || usage "-S is for ppc and takes no -r"
[ "$arch" = ppc ] || [ -z "$build" ] || usage "-b is for ppc: no system has libraries for ppc64 kexts"
[ -d "$source" ] || usage "no folder $source"
source=$(cd "$source" && pwd)
for f in "$@"; do
  [ -f "$source/$f" ] || usage "no file $source/$f"
  case $f in *.c|*.cpp|*.cc|*.cxx|*.s|*.S) ;; *) usage "$f is no .c, .cpp, .cc, .cxx, .s or .S" ;; esac
done
for r in ${resources[@]+"${resources[@]}"}; do [ -e "$source/$r" ] || usage "no $source/$r"; done

[ -f "$tools/versions.txt" ] || fail "no tools in $tools: run src/p2-kextbuild/toolchain.sh"
gcc=$tools/gcc/usr/libexec/gcc
cc1=$gcc/powerpc-apple-darwin10/4.2.1/cc1
cc1plus=$gcc/powerpc-apple-darwin10/4.2.1/cc1plus
as=$gcc/darwin/$arch/as
ld64=$tools/ld64/ld64
libcc_kext=$tools/gcc/usr/lib/gcc/powerpc-apple-darwin10/4.2.1/libcc_kext.a

case $headers in
  10A96|10A190)
    [ -d "$tools/sdk/$headers" ] || fail "no SDK of $headers in $tools: run src/p2-kextbuild/toolchain.sh $headers"
    [ "$arch" = ppc64 ] || build=${build:-$headers}
    headers=$tools/sdk/$headers ;;
esac
case $build in ''|10A96|10A190|10.5.8) ;; *) usage "-b $build" ;; esac
kernel=
for d in "$headers" "$headers/Headers" "$headers/System/Library/Frameworks/Kernel.framework/Headers"; do
  if [ -f "$d/IOKit/IOLib.h" ]; then kernel=$(cd "$d" && pwd -P); break; fi
done
[ -n "$kernel" ] || usage "no IOKit/IOLib.h in $headers"
# Darwin 9 is 10.5, Darwin 10 is 10.6
darwin=$(awk '$2 == "VERSION_MAJOR" { print $3; exit }' "$kernel/libkern/version.h")
[[ $darwin =~ ^[0-9]+$ ]] && [ "$darwin" -ge 5 ] || fail "$kernel/libkern/version.h names no VERSION_MAJOR"
minimum=10.$((darwin - 4))

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-kext.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT

# The Info.plist, checked: what the kernel and kextd read has to be there and readable. Then name, executable, identifier,
# version, a line each.
python3 -B - "$plist" "$tmp/Info.plist" "$(dirname "$parts")" > "$tmp/fields" <<'PY' || exit 1
import json, plistlib, re, subprocess, sys
from xml.parsers.expat import ExpatError
sys.path.insert(0, sys.argv[3])
import parts
def bad(text):
    sys.exit("kext: %s: %s" % (sys.argv[1], text))
path, colon, target = sys.argv[1].rpartition(":")
try:
    if colon and path.endswith(".pbxproj"):
        objects = json.loads(subprocess.run(["plutil", "-convert", "json", "-o", "-", path], check=True,
                                            stdout=subprocess.PIPE).stdout)["objects"]
        found = [o["productSettingsXML"] for o in objects.values() if o.get("name") == target and "productSettingsXML" in o]
        if len(found) != 1:
            bad("%d targets %s with an Info.plist" % (len(found), target))
        data = found[0].encode()
    else:
        data = open(sys.argv[1], "rb").read()
    info = plistlib.loads(data)
except (OSError, subprocess.CalledProcessError, ValueError, KeyError, ExpatError, plistlib.InvalidFileException) as e:
    bad(e)
left = re.search(rb"\$[({]\w+[)}]", data)
if left:
    bad("%s is not filled in" % left[0].decode())
fields = []
for key in ("CFBundleName", "CFBundleExecutable", "CFBundleIdentifier", "CFBundleVersion"):
    value = info.get(key)
    if not isinstance(value, str) or not re.fullmatch(r"\w[\w.+-]*", value):
        bad("%s is %r" % (key, value))
    fields.append(value)
if info.get("CFBundlePackageType") != "KEXT":
    bad("CFBundlePackageType is %r" % info.get("CFBundlePackageType"))
for key, value in zip(("CFBundleIdentifier", "CFBundleVersion"), fields[2:]):
    if len(value) > 63:         # KMOD_MAX_NAME is 64, with the zero
        bad("%s is longer than 63 characters" % key)
if parts.version(fields[3]) is None:
    bad("CFBundleVersion %s is no kext version" % fields[3])
libraries = info.get("OSBundleLibraries")
if not isinstance(libraries, dict) or not libraries:
    bad("no OSBundleLibraries")
for name, value in list(libraries.items()) + [pair for arch in ("ppc", "ppc64") for pair in (info.get("OSBundleLibraries_" + arch) or {}).items()]:
    if parts.version(value) is None:
        bad("OSBundleLibraries: %s has no version (%r)" % (name, value))
open(sys.argv[2], "wb").write(data)
print("\n".join(fields))
PY
{ read -r name; read -r executable; read -r identifier; read -r version; } < "$tmp/fields"

kmod_info() {
  echo '#include <mach/mach_types.h>'
  for f in _start _stop $start $stop; do echo "extern kern_return_t $f(kmod_info_t *ki, void *data);"; done
  echo "__attribute__((visibility(\"default\"))) KMOD_EXPLICIT_DECL($identifier, \"$version\", _start, _stop)"
  echo "__private_extern__ kmod_start_func_t *_realmain = ${start:-0};"
  echo "__private_extern__ kmod_stop_func_t *_antimain = ${stop:-0};"
  echo '__private_extern__ int _kext_apple_cc = __APPLE_CC__;'
}

mkdir -p "$out"
out=$(cd "$out" && pwd)
common=(-quiet -nostdinc ${includes[@]+"${includes[@]}"} -isystem "$kernel" "-I$kernel/IOKit"
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -D__MACH__ -D__APPLE__ -D__STATIC__
  -Os "-mmacosx-version-min=$minimum")
for_cxx=(-D__private_extern__=extern)
library=("$libcc_kext")
as_static=(-static)
if [ "$arch" = ppc ]; then
  common+=(-mkernel)
else
  # the headers know PowerPC by __ppc__ alone
  common+=(-D__ppc__ -m64 -mcpu=970 -mno-altivec -msoft-float -fPIC -fno-builtin -fno-common -fno-stack-protector)
  for_cxx+=(-fapple-kext -fno-rtti -fno-exceptions -fcheck-new)
  library=()
  # position-independent code calls through stubs, a section -static refuses; of them `ld64 -r` leaves branches to the functions alone
  as_static=()
fi

if [ -n "$elsewhere" ]; then
  to=$out/$name.parts
  mkdir "$to"
  cp "$tmp/Info.plist" "$to/"
  kmod_info > "$to/kmod_info.c"
  for x in "${common[@]}" ${options[@]+"${options[@]}"}; do
    case $x in -quiet|-D__MACH__|-D__APPLE__|-D__STATIC__) ;; *) printf '%s\n' "$x" ;; esac
  done > "$to/options"
  printf '%s\n' "$@" > "$to/files"
  echo "$to"
  exit 0
fi

work=$out/$name.build
# only what an earlier build left is replaced
for d in "$work" "$out/$name.kext"; do
  if [ -e "$d" ] && [ ! -f "$work/commands.txt" ]; then fail "$d is not from kext.sh"; fi
done
rm -rf "${out:?}/${name:?}.build" "${out:?}/${name:?}.kext"
mkdir "$work"
: > "$work/commands.txt"
: > "$work/messages.txt"

run() { printf '%q ' "$@" >> "$command"; echo >> "$command"; "$@"; }
# compile FOLDER FILE OBJECT: run in the folder, so that __FILE__ does not depend on where it lies
compile() {
  local file=$2 object=$3 command=$3.command
  local assembly=${object%.o}.s
  cd "$1"
  case $file in
    *.c) run arch -x86_64 "$cc1" "${common[@]}" ${options[@]+"${options[@]}"} "$file" -o "$assembly" ;;
    *.s|*.S) run arch -x86_64 "$cc1" -E -lang-asm "${common[@]}" ${options[@]+"${options[@]}"} "$file" -o "$assembly" ;;
    *) run arch -x86_64 "$cc1plus" "${common[@]}" "${for_cxx[@]}" ${options[@]+"${options[@]}"} "$file" -o "$assembly" ;;
  esac && run arch -x86_64 "$as" -arch "$arch" ${as_static[@]+"${as_static[@]}"} -force_cpusubtype_ALL -o "$object" "$assembly"
}
gather() {      # the commands and messages of the objects, in their order
  local o
  for o in "$@"; do
    if [ -f "$o.command" ]; then cat "$o.command" >> "$work/commands.txt"; rm "$o.command"; fi
    cat "$o.messages" >> "$work/messages.txt"
    rm "$o.messages"
  done
}
failed() { cat "$work/messages.txt" >&2; fail "$*"; }

objects=() pids=() ok=yes n=0
collect() {
  local p
  for p in ${pids[@]+"${pids[@]}"}; do wait "$p" || ok=no; done
  pids=()
}
for f in "$@"; do
  n=$((n + 1))
  object=$work/$(printf '%03d' "$n")-$(basename "${f%.*}").o
  objects+=("$object")
  (compile "$source" "$f" "$object") > "$object.messages" 2>&1 &
  pids+=($!)
  [ "${#pids[@]}" -lt "$jobs" ] || collect
done
collect
gather "${objects[@]}"
[ "$ok" = yes ] || failed "a file does not compile"

# start, stop and kmod_info
nm -u "${objects[@]}" > "$tmp/undefined"
begin=c_start end=c_stop
if grep -qxF .constructors_used "$tmp/undefined"; then begin=cplus_start; fi
if grep -qxF .destructors_used "$tmp/undefined"; then end=cplus_stop; fi
kmod_info > "$work/kmod_info.c"
# a kext that counts its uses itself asks for its own number; libkmod answers in the later kernels only (libkern/kmod/c_start.c)
if grep -qxF _OSKextGetCurrentLoadTag "$tmp/undefined"; then
  echo '#include <libkern/OSKextLib.h>
__private_extern__ OSKextLoadTag OSKextGetCurrentLoadTag(void) { return (OSKextLoadTag)KMOD_INFO_NAME.id; }' >> "$work/kmod_info.c"
fi
options=()
for f in "$tools/kmod/$begin.c" "$tools/kmod/$end.c" "$work/kmod_info.c"; do
  object=$work/$(basename "$f" .c).o
  (compile "$(dirname "$f")" "$(basename "$f")" "$object") > "$object.messages" 2>&1 || ok=no
  gather "$object"
  [ "$ok" = yes ] || failed "$(basename "$f") does not compile"
  objects+=("$object")
done

bundle=$work/$name.kext/Contents
mkdir -p "$bundle/MacOS"
command=$work/commands.txt
run arch -x86_64 "$ld64" -arch "$arch" -r -o "$bundle/MacOS/$executable" "${objects[@]}" ${library[@]+"${library[@]}"} \
  >> "$work/messages.txt" 2>&1 || failed "ld64 does not link it"
cp "$tmp/Info.plist" "$bundle/Info.plist"
if [ "${#resources[@]}" -gt 0 ]; then
  mkdir "$bundle/Resources"
  for r in "${resources[@]}"; do cp -R "$source/$r" "$bundle/Resources/"; done
fi

if [ -n "$build" ]; then
  [ -f "$tools/media/unpacked" ] || fail "no media in $tools: run src/p2-kextbuild/toolchain.sh"
  python3 -B "$parts" link --media "$tools/media" "$work/$name.kext" "$build" ${beside[@]+"${beside[@]}"} \
    > "$work/link.txt" 2>&1 || { cat "$work/link.txt" >&2; fail "$name does not link on $build"; }
else
  echo "kext: link and OSBundleLibraries not checked against a system (no -b)" >&2
fi
mv "$work/$name.kext" "$out/$name.kext"
echo "$out/$name.kext"
