#!/bin/bash
# Builds the Power Mac G5's own kernel extensions for the 64-bit kernel of src/p20-xnu, from Apple's published source.
#
# Usage: src/p40-g5/build.sh -K HEADERS -F FAMILIES -o OUT [-j N] [NAME ...]
#   -K HEADERS   the EXPORT_HDRS folder of the kernel they are for, built by src/p20-xnu/build.sh
#   -F FAMILIES  the folder in which src/p20-xnu/drivers.sh has built the families: their NAME.source hold the headers
#   -o OUT       gets for each kext NAME.kext and NAME.build
#   -j N         compile jobs at once (default 2)
#   NAME         only these kexts
# The file "kexts" beside this script lists the kexts with their sources and options. Each project is exported from its tag in Apple's
# repository at each build (git archive), and every patches/PROJECT/*.patch is applied in the order of the names; a patch that needs
# fuzz fails. src/p2-kextbuild/kext.sh compiles for ppc64. With "strict" a warning fails the build, among them the conversion of a
# 64-bit value to 32 bits (-Wshorten-64-to-32); warnings about formats and about an assignment used as a truth value are off.
# The 64-bit kernel has no com.apple.kernel.* libraries: OSBundleLibraries_ppc64 names com.apple.kpi.bsd, .iokit, .libkern, .mach,
# .private and .unsupported in their place, and the other libraries of OSBundleLibraries.
# com.apple.kpi.private is given to a kext with Apple's copyright notice in the form of 10.6 only (libkern/kxld/kxld_copyright.c):
# NSHumanReadableCopyright gets that form with the years of the notice in the Info.plist or in the first source file.
#
# A line of "kexts" is a key and its value, which goes to the line's end; "#" begins a comment line. The lines after "kext"
# belong to that kext, and the kexts are built in the order given:
#   kext NAME                    its CFBundleName
#   tag PROJECT TAG              the source: a tag of the repository of that name
#   plist PATH[:TARGET]          its Info.plist, as kext.sh's -p takes it, in the source
#   fill NAME=VALUE              the value of ${NAME} in the Info.plist (repeatable)
#   strict                       the warnings above
#   also PROJECT TAG PATH DEST   a file or folder of another source (a tag or a commit), unpatched, put at DEST of an include folder
#                                (repeatable)
#   uses PROJECT TAG FOLDER DEST the headers of another source of the list, with its patches: those of its FOLDER, put into DEST of
#                                the include folder (repeatable)
#   without PATH                 a file removed from the source: a copy of a header that "uses" supplies (repeatable)
#   -I, -D, -C, -r, -M VALUE     an option for kext.sh (repeatable)
#   file PATH                    a file to compile (repeatable; linked in this order)
# Prints the paths of the kexts. Exits 0 when all are built, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sources=/Volumes/osport/resources/os/src/macosx

usage() { echo "build: $*" >&2; sed -n '4s/^# //p' "$0" >&2; exit 2; }
fail() { echo "build: $*" >&2; exit 1; }

headers='' families='' out='' jobs=2
while getopts :K:F:o:j: o; do
  case $o in K) headers=$OPTARG ;; F) families=$OPTARG ;; o) out=$OPTARG ;; j) jobs=$OPTARG ;; *) usage "option -$OPTARG" ;; esac
done
shift $((OPTIND - 1))
[ -n "$headers" ] && [ -n "$families" ] && [ -n "$out" ] || usage "-K, -F and -o are needed"
for f in IOPCIFamily IOStorageFamily; do [ -d "$families/$f.source" ] || fail "no $f.source in $families (src/p20-xnu/drivers.sh)"; done
only=" $* "
mkdir -p "$out"
out=$(cd "$out" && pwd)
families=$(cd "$families" && pwd)

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p40-g5.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT

export_tag() { # PROJECT TAG|COMMIT FOLDER [PATH]
  local commit
  commit=$(git -C "$sources/$1" rev-parse -q --verify "refs/tags/$2^{commit}" || git -C "$sources/$1" rev-parse -q --verify "$2^{commit}") ||
    fail "no $2 in $sources/$1"
  mkdir -p "$3"
  git -C "$sources/$1" archive "$commit" ${4+"$4"} | tar -xf - -C "$3" || fail "$2 is not exported"
}
patched() { # PROJECT TAG: sets $source, the folder of the exported and patched project
  local p
  source=$tmp/source/$2
  [ ! -d "$source" ] || return 0
  export_tag "$1" "$2" "$source"
  for p in "$here/patches/$1"/*.patch; do
    [ -f "$p" ] || continue
    patch -s -d "$source" -p1 -F0 < "$p" > "$tmp/patch.txt" 2>&1 || { cat "$tmp/patch.txt" >&2; fail "$p does not apply"; }
  done
}

name=''
begin() { name=$1 project='' tag='' plist='' options=() files=() fill=() without=() include=$tmp/include/$1; mkdir -p "$include"; }
finish() {
  [ -n "$name" ] || return 0
  [ "$only" = '  ' ] || [[ $only == *" $name "* ]] || return 0
  [ -n "$tag" ] && [ -n "$plist" ] && [ "${#files[@]}" -gt 0 ] || fail "$name needs tag, plist and file"
  patched "$project" "$tag"
  local copy
  for copy in ${without[@]+"${without[@]}"}; do rm -f "$source/$copy"; done
  [ "${#fill[@]}" -eq 0 ] || sed -i '' "${fill[@]}" "$source/$plist"
  "$root/src/p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s "$source" -p "$source/$plist" -o "$out" -j "$jobs" \
    ${options[@]+"${options[@]}"} -I "$include" -I "$families/IOPCIFamily.source" -I "$families/IOStorageFamily.source" "${files[@]}" \
    > "$out/$name.txt" 2>&1 || { tail -40 "$out/$name.txt" >&2; fail "$name is not built"; }
  libraries "$out/$name.kext/Contents/Info.plist" "$source/${files[0]}"
  tail -1 "$out/$name.txt"
}
libraries() { # INFO.PLIST SOURCE: OSBundleLibraries_ppc64 from OSBundleLibraries, and the copyright notice in the form of 10.6
  python3 -I - "$@" <<'PY'
import plistlib, re, sys
with open(sys.argv[1], "rb") as f:
    info = plistlib.load(f)
libraries = {name: version for name, version in info.get("OSBundleLibraries", {}).items()
             if not name.startswith(("com.apple.kernel", "com.apple.kpi."))}
libraries.update({"com.apple.kpi." + part: "10.0" for part in ("bsd", "iokit", "libkern", "mach", "private", "unsupported")})
info["OSBundleLibraries_ppc64"] = libraries
notices = [info.get("NSHumanReadableCopyright", ""), info.get("CFBundleGetInfoString", ""), open(sys.argv[2], encoding="latin-1").read()]
years = next(m.group(1) for m in (re.search(r"Copyright\D{0,40}((?:19|20)\d\d(?:-(?:19|20)\d\d)?)", n) for n in notices) if m)
info["NSHumanReadableCopyright"] = "Copyright \u00a9 %s Apple Inc. All rights reserved." % years
with open(sys.argv[1], "wb") as f:
    plistlib.dump(info, f)
PY
}

while IFS= read -r line <&3 || [ -n "$line" ]; do
  key=${line%% *} value=${line#* }
  case $key in
    ''|'#'*) continue ;;
    kext) finish; begin "$value"; continue ;;
  esac
  [ -n "$name" ] || fail "kexts: $line"
  case $key in
    tag) read -r project tag <<< "$value" ;;
    plist) plist=$value ;;
    fill) fill+=(-e "s|\${${value%%=*}}|${value#*=}|g") ;;
    strict) options+=(-C -Wall -C -Wno-parentheses -C -Wno-format -C -Wshorten-64-to-32 -C -Werror) ;;
    also)
      read -r p t from to <<< "$value"
      rm -rf "${tmp:?}/also"
      export_tag "$p" "$t" "$tmp/also" "$from"
      mkdir -p "$(dirname "$include/$to")"
      mv "$tmp/also/$from" "$include/$to" ;;
    uses)
      read -r p t from to <<< "$value"
      patched "$p" "$t"
      mkdir -p "$include/$to"
      cp "$source/$from"/*.h "$include/$to/" ;;
    without) without+=("$value") ;;
    -[IDCrM]) options+=("$key" "$value") ;;
    file) files+=("$value") ;;
    *) fail "kexts: $line" ;;
  esac
done 3< "$here/kexts"
finish
