#!/bin/bash
# P6: builds the kernel of tag xnu-1228.15.4 on this Mac: RELEASE PPC, by the tag's own makefiles and /usr/bin/make,
# with the tools of src/p6-xnu/tools.sh (its head says how the makefiles are given them).
#   plain    the tag as it is
#   patched  with every src/p6-xnu/patches/*.patch, in name order (patch -p1 -F0: no fuzz, an offset is allowed)
# To both goes src/p6-xnu/host/*.patch, which changes makefiles and host tools alone, never kernel source.
#
# Usage: src/p6-xnu/build.sh [--host guest] [--whole] [plain|patched]
#   without a name: patched when there are patches, else plain      --whole: nothing of the build before is used again
#   --host guest             not on this Mac but in a Leopard 10.5.8 guest with Xcode 3.1.4, as the reference this Mac's build is
#                            compared with: src/p6-xnu/guest.sh, whose head says what it makes and where; hours, not minutes
#   XNU_BUILD_JOBS=<n>       compilers at once (default 4)
#   XNU_BUILD_PATCHES=<dir>  another folder than src/p6-xnu/patches
#   XNU_BUILD_DIR=<dir>      another folder than the one below
#   XNU_BUILD_OWN=yes        in a git worktree: a plain folder of its own too, plain-<name of the worktree>
# Prints the folder of the build and nothing else on stdout, so that a test can say
#   MD0_KERNEL=$(src/p6-xnu/build.sh patched)/mach_kernel tests/p6/md0_prompt.sh
# Exits 0 when the kernel there is that of the sources and patches of now; 1 when a step fails; 2 on a usage error.
#
# The folder is work/p6-xnu/plain or work/p6-xnu/patched of the main checkout, side by side; a git worktree has a patched one
# of its own, patched-<name of the worktree>, since rows with other patches build at the same time (that of a worktree that is
# gone is removed by the next run). A run waits while another one works in its folder. In it are
#   mach_kernel, mach_kernel.sys     the kernel, and the same with all its symbols: put there only by a build that ended well,
#                                    and gone from the start of the next one until it did
#   sha256.txt build.log changes.txt their sums; make's output; what this run built, why, and with which patches
#   xnu-1228.15.4/  xnu-1228.15.4.obj/  xnu-1228.15.4.sym/  the patched source, the objects (RELEASE_PPC/mach_kernel.sys.dSYM
#                                    has the source's lines), the makefiles' SYMROOT
#   basis, state                     what beside the source the build rests on; its last line: how far it came
# The panic messages hold the path of the source, so kernels built in two folders differ by that path.
#
# After a change. The tag is exported and patched afresh in each run and compared with the source in the folder byte by byte; only
# a file whose content differs is written, with the time of now, so that a patch taken away or a line put back counts as a change
# too. When nothing differs and the kernel there is whole, make is not started. When the files changed are C, C++, assembler or
# headers alone, the tag's makefiles compile what depends on them (their Makedep, which md makes) and link. Else all is built:
#   - there is no build, or the last one was killed or its volume went away (state "running")
#   - other tools, host patches, folder or build.sh, its comments apart (basis)
#   - a file added or taken away: it can hide another on the include path, or leave its object behind
#   - a changed file of another kind (makefiles, conf/files*, MASTER*, *.defs, *.exports, scripts) or a header that a *.defs
#     includes: the makefiles do not know all that depends on them
# When make stopped at an error, the dependencies of what it had compiled are put into Makedep before the next build; the
# makefiles do that only after a link. tests/p6/xnu_build.sh compares a kernel built after a change with one built whole.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
xnu=/Volumes/osport/resources/os/src/macosx/xnu
tag=xnu-1228.15.4
jobs=${XNU_BUILD_JOBS:-4}
patches=${XNU_BUILD_PATCHES:-$here/patches}

fail() { echo "build: $*" >&2; exit 1; }
usage() { echo "usage: $0 [--host guest] [--whole] [plain|patched]" >&2; exit 2; }
if [ "${1:-}" = --host ]; then
  [ "${2:-}" = guest ] || usage
  shift 2
  exec "$here/guest.sh" "$@"
fi
whole='' name=''
for a in "$@"; do
  case $a in
    --whole) whole="asked for" ;;
    plain|patched) [ -z "$name" ] || usage; name=$a ;;
    *) usage ;;
  esac
done
[[ $jobs =~ ^[1-9][0-9]*$ ]] || usage
export LC_ALL=C              # the order of the patches; this Mac's sed stops at a byte that is no UTF-8 (osfmk/ppc/hw_vm.s)
shopt -s nullglob
host=("$here"/host/*.patch)
list=("$patches"/*.patch)
if [ -z "$name" ]; then if [ ${#list[@]} -gt 0 ]; then name=patched; else name=plain; fi; fi
if [ $name = plain ]; then list=(); elif [ ${#list[@]} -eq 0 ]; then fail "no patches in $patches"; fi
all=(${host[@]+"${host[@]}"} ${list[@]+"${list[@]}"})

main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
work=$main/work/p6-xnu
dir=${XNU_BUILD_DIR:-}
worktree=''
if [ -z "$dir" ]; then
  dir=$work/$name
  if [ "$root" != "$main" ] && { [ $name = patched ] || [ -n "${XNU_BUILD_OWN:-}" ]; }; then
    worktree=$root dir=$work/$name-$(basename "$root")
  fi
fi
tools=$("$here/tools.sh") || fail "no tools (src/p6-xnu/tools.sh)"
mkdir -p "$(dirname "$dir")"
dir=$(cd "$(dirname "$dir")" && pwd)/$(basename "$dir")
src=$dir/$tag obj=$dir/$tag.obj sym=$dir/$tag.sym
if [ -e "$dir" ] && [ ! -f "$dir/basis" ]; then fail "$dir is not from build.sh"; fi

# take LOCK [try]: one run at a time, by the kernel's lock on the file, which lasts as long as this shell or a compiler it started
# has descriptor 9 open: a run that was killed or a Mac that restarted leaves none behind. Whoever holds it removes the file.
take() {
  while :; do
    exec 9> "$1" || fail "cannot make $1"
    if ! /usr/bin/lockf -s -t 0 9; then
      [ "${2:-}" != try ] || return 1
      echo "build: waiting for the run that builds in ${1%.lock}" >&2
      /usr/bin/lockf -s 9 || fail "no lock on $1"
    fi
    # else it is a file that the run before has removed
    if [ "$(/usr/bin/stat -f %i "$1" 2> /dev/null || true)" = "$(/usr/bin/stat -f %i /dev/fd/9)" ]; then return 0; fi
  done
}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/p6-xnu-build.XXXXXX")
lock=''
finish() { rm -rf "${tmp:?}"; [ -z "$lock" ] || rm -f "$lock"; }
trap finish EXIT
trap 'exit 1' INT TERM
set -E
trap 'echo "build: stopped at line $LINENO: $BASH_COMMAND" >&2' ERR       # no silent end
take "$dir.lock"
lock=$dir.lock

for d in "$work"/patched-*/ "$work"/plain-*/; do
  d=${d%/}
  of=$(cat "$d/worktree" 2> /dev/null || true)
  if [ -n "$of" ] && [ ! -e "$of" ] && [ "$d" != "$dir" ]; then
    (if take "$d.lock" try; then            # in a shell of its own, whose end gives the lock back
      echo "build: $d goes, as its worktree did" >&2
      rm -rf "${d:?}" "$d.lock"
    fi)
  fi
done

# the source as it is to be
new=$tmp/$tag
mkdir "$new"
git -C "$xnu" archive "$tag" | /usr/bin/bsdtar -xf - -C "$new"
for p in ${all[@]+"${all[@]}"}; do
  /usr/bin/patch -s -N -E -p1 -F0 -d "$new" < "$p" > "$tmp/patch.txt" 2>&1 \
    || fail "$p does not apply: $(paste -sd ' ' - < "$tmp/patch.txt")"
done
find "$new" -name '*.orig' -delete            # patch leaves one where a hunk applied at an offset; the tag has none

basis=$(cat "$tools/stamp" "$main/work/p2-kextbuild/versions.txt"; { sed '/^# /d' "$here/build.sh"; cat ${host[@]+"${host[@]}"} /dev/null; } | shasum -a 256; echo "$dir")
mkdir -p "$dir"
volume() { python3 -I "$here/volume.py" "$@"; }
on=$(volume id "$dir")
gone() { fail "the volume of $dir went away on the way; what was written last may be lost, so the next run builds whole"; }
state=$(tail -1 "$dir/state" 2> /dev/null || echo none)
case $state in done|failed) ;; none) whole=${whole:-"no build here"} ;; *) whole=${whole:-"the last build was cut off"} ;; esac
[ "$(cat "$dir/basis" 2> /dev/null || true)" = "$basis" ] || whole=${whole:-"other tools, host patches, folder or build.sh"}
[ -z "$worktree" ] || echo "$worktree" > "$dir/worktree"

# Puts the source in place. The first line of the answer is "same", "changed" or "whole: <why>"; then the files.
python3 -I - "$new" "$src" > "$tmp/changes" <<'PY'
import os
import re
import sys
import time

new, old = sys.argv[1:]


def files(top):
    found = {}
    for folder, _, names in os.walk(top):
        for name in names:
            path = os.path.join(folder, name)
            found[os.path.relpath(path, top)] = path
    return found


def content(path):
    if os.path.islink(path):
        return os.readlink(path)
    with open(path, 'rb') as f:
        return f.read(), os.stat(path).st_mode & 0o111


def named_by_defs(tree):
    """The headers a *.defs includes, and what they include in turn, found by the end of their paths."""
    include = re.compile(rb'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
    todo = [p for p in tree if p.endswith('.defs')]
    found = set()
    while todo:
        with open(tree[todo.pop()], 'rb') as f:
            names = include.findall(f.read())
        for name in names:
            name = name.decode('latin-1')
            for p in tree:
                if (p == name or p.endswith('/' + name)) and p not in found:
                    found.add(p)
                    todo.append(p)
    return found


have, want = files(old), files(new)
added, gone = sorted(set(want) - set(have)), sorted(set(have) - set(want))
changed = sorted(p for p in set(want) & set(have) if content(want[p]) != content(have[p]))
why = None
if not have:
    why = 'no source here'
elif added or gone:
    why = 'files added or taken away'
else:
    mig = named_by_defs(want) if any(p.endswith('.h') for p in changed) else set()
    other = [p for p in changed if not p.endswith(('.c', '.cpp', '.s', '.h')) or p in mig]
    if other:
        why = 'changed: ' + ' '.join(other[:5]) + (' ...' if len(other) > 5 else '')
if have and (added or gone or changed):
    time.sleep(1.1)     # make 3.81 compares whole seconds on some volumes: later than any object made so far
for p in gone + changed:
    os.remove(have[p])
for p in added + changed:
    to = os.path.join(old, p)
    os.makedirs(os.path.dirname(to), exist_ok=True)
    if os.path.islink(want[p]):
        os.symlink(os.readlink(want[p]), to)
        continue
    with open(want[p], 'rb') as f, open(to, 'wb') as g:     # with the time of now, not the tag's
        g.write(f.read())
    os.chmod(to, 0o755 if os.stat(want[p]).st_mode & 0o111 else 0o644)
print('whole: ' + why if why else 'changed' if changed else 'same')
if have:
    for kind, paths in (('added', added), ('gone', gone), ('changed', changed)):
        for p in paths:
            print(kind, p)
PY
answer=$(sed -n 1p "$tmp/changes")
case $answer in whole:*) whole=${whole:-${answer#whole: }} ;; esac

products() { (cd "$dir" && [ -s sha256.txt ] && shasum -s -a 256 -c sha256.txt 2> /dev/null); }
if [ -z "$whole" ] && [ "$answer" = same ] && [ "$state" = "done" ] && products; then echo "$dir"; exit 0; fi

rm -f "$dir"/{mach_kernel,mach_kernel.sys,sha256.txt}
{ if [ -n "$whole" ]; then echo "built whole: $whole"; else echo "built what depends on the changes"; fi
  sed 1d "$tmp/changes"
  for p in ${all[@]+"${all[@]}"}; do echo "patch $(shasum -a 256 "$p" | cut -d' ' -f1) $(basename "$(dirname "$p")")/$(basename "$p")"; done
} > "$dir/changes.txt"
if [ -z "$whole" ] && [ "$state" = failed ]; then       # as makedefs/MakeInc.rule and conf/Makefile.template do after a link
  while read -r d; do
    (cd "$d" && "$tools/usr/bin/md" -u Makedep -f -d *.d) > /dev/null || fail "md in $d"
  done < <(find "$obj" -name '*.d' -type f -exec dirname {} + | sort -u)
fi
# From here to "done" no later run relies on what is here. A volume that drops off may lose what was written last, though the
# write succeeded, and may be back before make notices: the state changes only when the volume is the one of the start, and what
# was written is on the disk before the state says so.
came() {      # came <state>: how far it came
  [ "$(volume id "$dir" 2> /dev/null || true)" = "$on" ] || gone
  volume flush "$dir/state"
  echo "$1" >> "$dir/state"
  volume flush "$dir/state"
  if [ "$(volume id "$dir" 2> /dev/null || true)" != "$on" ]; then
    { rm -f "$dir"/{mach_kernel,mach_kernel.sys,sha256.txt}; echo running >> "$dir/state"; } 2> /dev/null || true
    gone
  fi
}
: > "$dir/state"
came running
echo "$basis" > "$dir/basis"
if [ -n "$whole" ]; then rm -rf "${obj:?}" "${sym:?}"; mkdir "$obj" "$sym"; fi

args=()
while read -r a; do args+=("$a"); done < "$tools/1228.args"
start=$SECONDS rc=0
# Nothing of the caller's environment reaches the makefiles, which take ARCH_CONFIGS, CFLAGS, TARGET and more from it.
# TZ: the version string has the date in UTC. WERROR: gcc 4.2 warns where the tag's own compiler did not.
(cd "$src" && env -i HOME="$HOME" TMPDIR="$tmp" LC_ALL=C TZ=UTC PATH="$tools/usr/bin:/usr/bin:/bin:/usr/sbin:/sbin" \
  SRCROOT="$src" OBJROOT="$obj" SYMROOT="$sym" DSTROOT="$dir/$tag.dst" \
  /usr/bin/make "${args[@]}" WERROR= MAKEJOBS="--jobs=$jobs" TARGET_CONFIGS="RELEASE PPC DEFAULT" all) \
  > "$dir/build.log" 2>&1 || rc=$?
if [ $rc -ne 0 ]; then
  grep -E '(: error|: undefined|not defined|No such file|No rule to make|\*\*\*)' "$dir/build.log" | head -20 >&2 || true
  if [ $rc -eq 2 ]; then came failed; fi              # make's own end at an error; else it was killed
  fail "make ended with status $rc: $dir/build.log"
fi
for f in mach_kernel mach_kernel.sys; do
  [ "$obj/RELEASE_PPC/$f" -nt "$dir/basis" ] || fail "make ended without making $f: $dir/build.log"
  cp "$obj/RELEASE_PPC/$f" "$dir/.$f"
done
echo "make took $((SECONDS - start)) s, $jobs jobs" >> "$dir/changes.txt"
(cd "$dir" && for f in mach_kernel mach_kernel.sys; do mv ".$f" "$f"; done && shasum -a 256 mach_kernel mach_kernel.sys > sha256.txt)
came "done"
echo "$dir"
