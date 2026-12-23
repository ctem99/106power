#!/bin/bash
# P2: builds the PowerPC kernel extensions an Apple 10.6 build lacks, from Apple's source of 10.5.8 brought to that build.
#
# Usage: src/p2-snowleopard/build.sh BUILD SET [-o OUT] [-j N] [-S]
#        src/p2-snowleopard/build.sh --host guest [--whole]
#   BUILD    10A96 or 10A190
#   SET      a file of sets/ here, which names the kexts, their sources and options
#   -o OUT   gets for each kext NAME.kext and NAME.build (default: work/p2-snowleopard/BUILD of the main checkout)
#   -j N     compile jobs at once (default 2)
#   -S       nothing is compiled: OUT, a new folder, gets what the build of the same kexts elsewhere needs: source/TAG, include/NAME,
#            and per kext NAME.parts/ as kext.sh -S makes it, with source, the TAG, and beside, the kexts of "beside" below
#   --host guest   every set for both builds with Xcode 3.1.4 in a Leopard guest instead: src/p2-snowleopard/guest.sh
# Each project is taken from its tag in Apple's repository at each build (git archive), and every patches/PROJECT/*.patch is
# applied in name order; one that needs fuzz or an offset fails (macOS's patch tells of an offset only with --verbose). Then
# src/p2-kextbuild/kext.sh builds each kext for ppc with the Kernel.framework headers of the 10.6 SDK on the build's own DVD,
# and refuses one that does not link there. Nothing of Apple's but the patches' context is kept here.
#
# A line of a set is a key and its value, which goes to the line's end; "#" begins a comment line. The lines after "kext"
# belong to that kext, and the kexts are built in the order given:
#   kext NAME                    its CFBundleName
#   tag PROJECT TAG              the source: a tag of the repository of that name
#   plist PATH[:TARGET]          its Info.plist, as kext.sh's -p takes it, in the source
#   also PROJECT TAG PATH DEST   a file or folder of another source, unpatched, put at DEST of an include folder (repeatable)
#   beside NAME                  a kext it links against that BUILD lacks: of this set, or built into OUT before (repeatable)
#   -I, -D, -C, -r, -M VALUE     an option for kext.sh (repeatable)
#   file PATH                    a file to compile (repeatable; linked in this order)
# Prints per kext, tab-separated: name, tag, the tag's commit, patches ("none" without one), version, sha256 of the binary,
# path; the same line is NAME.build/made.txt. Exits 0 when all are built, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
sources=/Volumes/osport/resources/os/src/macosx

usage() { echo "build: $*" >&2; sed -n '4,5s/^# //p' "$0" >&2; exit 2; }
fail() { echo "build: $*" >&2; exit 1; }

if [ "${1:-}" = --host ]; then
  [ "${2:-}" = guest ] || usage "--host takes guest"
  shift 2
  exec "$here/guest.sh" "$@"
fi
[ $# -ge 2 ] || usage "BUILD and SET are needed"
build=$1 set=$2 out='' jobs=2 elsewhere=''
shift 2
while getopts :o:j:S o; do
  case $o in o) out=$OPTARG ;; j) jobs=$OPTARG ;; S) elsewhere=yes ;; *) usage "option -$OPTARG" ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] || usage "$1"
case $build in 10A96|10A190) ;; *) usage "no build $build" ;; esac
[[ $set =~ ^[a-z0-9]+$ ]] && [ -f "$here/sets/$set" ] || usage "no set $set in $here/sets"
[ -z "$elsewhere" ] || [ -n "$out" ] || usage "-S needs -o"
out=${out:-$main/work/p2-snowleopard/$build}
mkdir -p "$out"
out=$(cd "$out" && pwd)

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-sl-build.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT
top=$tmp
[ -z "$elsewhere" ] || top=$out

# export PROJECT TAG FOLDER [PATH]
export_tag() {
  git -C "$sources/$1" rev-parse -q --verify "refs/tags/$2" > /dev/null || fail "no tag $2 in $sources/$1"
  mkdir -p "$3"
  git -C "$sources/$1" archive "refs/tags/$2" ${4+"$4"} | tar -xf - -C "$3" || fail "$2 is not exported"
}

# patched PROJECT TAG: the project's folder with its patches, made once; its path in $source, their names in $patches
patched() {
  local p
  source=$top/source/$2 patches=
  if [ ! -d "$source" ]; then
    export_tag "$1" "$2" "$source"
    for p in "$here/patches/$1"/*.patch; do
      [ -f "$p" ] || continue
      patch --verbose -d "$source" -p1 -F0 < "$p" > "$tmp/patch.txt" 2>&1 ||
        { grep -v '^|' "$tmp/patch.txt" >&2; fail "$p does not apply"; }
      grep '^Hunk ' "$tmp/patch.txt" > "$tmp/hunks.txt" || fail "$p changes nothing"
      if grep -vE '^Hunk #[0-9]+ succeeded at [0-9]+\.$' "$tmp/hunks.txt" >&2; then fail "$p does not apply as it is"; fi
    done
  fi
  for p in "$here/patches/$1"/*.patch; do [ ! -f "$p" ] || patches=$patches${patches:+, }$(basename "$p"); done
}

name=
begin() { name=$1 project='' tag='' plist='' options=() files=() beside=(); include=$top/include/$1; mkdir -p "$include"; }
finish() {
  [ -n "$name" ] || return 0
  [ -n "$tag" ] && [ -n "$plist" ] && [ "${#files[@]}" -gt 0 ] || fail "$set: $name needs tag, plist and file"
  patched "$project" "$tag"
  if [ -n "$elsewhere" ]; then
    "$root/src/p2-kextbuild/kext.sh" -S -s "$source" -p "$source/$plist" -H "$build" -o "$out" \
      ${options[@]+"${options[@]}"} -I "$include" "${files[@]}" > /dev/null || fail "$name: its parts are not made"
    echo "$tag" > "$out/$name.parts/source"
    printf '%s\n' ${beside[@]+"${beside[@]}"} > "$out/$name.parts/beside"
    return
  fi
  echo "build: $name for $build" >&2
  "$root/src/p2-kextbuild/kext.sh" -s "$source" -p "$source/$plist" -H "$build" -o "$out" -j "$jobs" \
    ${options[@]+"${options[@]}"} -I "$include" "${files[@]}" > "$tmp/kext.txt" || fail "$name is not built"
  [ "$(cat "$tmp/kext.txt")" = "$out/$name.kext" ] || fail "$set calls it $name, its Info.plist $(cat "$tmp/kext.txt")"
  local info=$out/$name.kext/Contents/Info.plist binary
  binary=$out/$name.kext/Contents/MacOS/$(plutil -extract CFBundleExecutable raw -o - "$info")
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$tag" "$(git -C "$sources/$project" rev-parse "refs/tags/$tag^{commit}")" \
    "${patches:-none}" "$(plutil -extract CFBundleVersion raw -o - "$info")" "$(shasum -a 256 "$binary" | cut -d' ' -f1)" \
    "$out/$name.kext" | tee "$out/$name.build/made.txt"
}

while IFS= read -r line <&3 || [ -n "$line" ]; do
  key=${line%% *} value=${line#* }
  case $key in
    ''|'#'*) continue ;;
    kext) finish; begin "$value"; continue ;;
  esac
  [ -n "$name" ] && [ "$key" != "$line" ] || fail "$set: $line"
  case $key in
    tag) read -r project tag <<< "$value" ;;
    plist) plist=$value ;;
    also)
      read -r p t from to <<< "$value"
      rm -rf "${tmp:?}/also"
      export_tag "$p" "$t" "$tmp/also" "$from"
      mkdir -p "$(dirname "$include/$to")"
      mv "$tmp/also/$from" "$include/$to" ;;
    beside)
      beside+=("$value")
      [ -z "$elsewhere" ] || continue
      [ -d "$out/$value.kext" ] || fail "$name links against $value, which is not in $out"
      options+=(-k "$out/$value.kext") ;;
    -[IDCrM]) options+=("$key" "$value") ;;
    file) files+=("$value") ;;
    *) fail "$set: $line" ;;
  esac
done 3< "$here/sets/$set"
finish
