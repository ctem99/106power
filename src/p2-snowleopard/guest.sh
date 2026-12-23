#!/bin/bash
# P2: builds the kernel extensions of every file of sets/ here for 10A96 and 10A190 with Apple's compilers of their time: gcc 4.0.1,
# as and ld of Xcode 3.1.4 in the Leopard 10.5.8 guest on qemu's mac99. They are the reference the kexts of build.sh on this Mac
# are held against (tests/p2/sl_reference.sh). build.sh --host guest calls it.
# The sources, patched as for this Mac's build, the options and the headers of each build's 10.6 SDK (build.sh -S) go to a
# case-sensitive disk image, the second disk of the guest, where guest-build.sh compiles and links them, one compiler at a time;
# the guest writes to overlays of both images, never to them. It is reached over ssh alone, no other machine from it.
#
# Usage: src/p2-snowleopard/build.sh --host guest [--whole]
# Prints the folder of each build on stdout: work/p2-snowleopard/10A96-reference and 10A190-reference of the main checkout, each
# with NAME.kext and NAME.build/ (objects, their assembly, commands.txt, messages.txt, link.txt) per kext, record.txt, sha256.txt
# of the binaries, and basis: the sha256 of what the build rests on, the files of the image, the guest's own image and the two
# scripts. When that is the one of now nothing is built, unless --whole asks for it. `parts.py link` must find nothing for a
# kext. The record of the guest is runs/P2/sl-kexts-guest/<UTC time>/.
# Exits 0 when the kexts there are those of the sources and patches of now; 1 when a step fails; 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
images=$main/work/p2-guests
base=$images/leopard-10.5.8-xcode.qcow2
tools=${KEXTBUILD_DIR:-$main/work/p2-kextbuild}
builds=(10A96 10A190)
fail() { echo "guest build: $*" >&2; exit 1; }
say() { echo "$(date -u +%H:%M:%SZ) $*" >&2; }

whole=''
if [ "$*" = --whole ]; then whole=yes
elif [ $# -ne 0 ]; then echo "usage: src/p2-snowleopard/build.sh --host guest [--whole]" >&2; exit 2; fi
export LC_ALL=C
dir_of() { echo "$main/work/p2-snowleopard/$1-reference"; }
for b in "${builds[@]}"; do
  [ ! -e "$(dir_of "$b")" ] || [ -f "$(dir_of "$b")/basis" ] || fail "$(dir_of "$b") is not from guest.sh"
done

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-sl-guest.XXXXXX")
tmp=$(cd "$tmp" && pwd)
mnt='' runner='' disk=''
finish() {
  [ -z "$mnt" ] || hdiutil detach -quiet "$mnt" || echo "guest build: $mnt is still attached" >&2
  if [ -n "$runner" ]; then kill "$runner" 2> /dev/null || true; wait "$runner" 2> /dev/null || true; fi
  rm -rf "${tmp:?}"
  [ -z "$disk" ] || rm -f "${disk:?}"
}
trap finish EXIT
trap 'exit 1' INT TERM
set -E
trap 'echo "guest build: stopped at line $LINENO: $BASH_COMMAND" >&2' ERR

# what goes to the disk: a folder per build, the headers in sdk/
there=/kexts
stage=$tmp/stage
framework=System/Library/Frameworks/Kernel.framework
for b in "${builds[@]}"; do
  for s in "$here"/sets/*; do "$here/build.sh" "$b" "$(basename "$s")" -S -o "$stage/$b"; done
  mkdir -p "$stage/sdk/$b/$framework"
  cp -R "$tools/sdk/$b/$framework/." "$stage/sdk/$b/$framework"
done
sed -i '' "s|$tools/sdk/|$there/sdk/|; s|$stage/|$there/|" "$stage"/*/*.parts/options
if grep -E '^(-I)?/' "$stage"/*/*.parts/options | grep -vE "options:(-I)?$there/"; then fail "a path that the guest does not have"; fi
basis=$({ (cd "$stage" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256; find . -type l | sort)
  grep -F "$(basename "$base")" "$root/src/p2-guests/images.sha256"
  sed '/^ *# /d' "$here/guest.sh" "$here/guest-build.sh"; } | shasum -a 256)
fresh() { [ "$(cat "$1/basis" 2> /dev/null || true)" = "$basis" ] && (cd "$1" && shasum -s -a 256 -c sha256.txt 2> /dev/null); }
if [ -z "$whole" ] && fresh "$(dir_of 10A96)" && fresh "$(dir_of 10A190)"; then dir_of 10A96; dir_of 10A190; exit 0; fi

disk=$images/kexts-$$.img
hdiutil create -quiet -size 512m -fs "Case-sensitive HFS+" -volname KEXTS -type UDIF -layout SPUD "$tmp/disk.dmg"
mv "$tmp/disk.dmg" "$disk"
mkdir "$tmp/mnt"
hdiutil attach -quiet -nobrowse -imagekey diskimage-class=CRawDiskImage -mountpoint "$tmp/mnt" "$disk"
mnt=$tmp/mnt
cp -R "$stage/." "$mnt"
hdiutil detach -quiet "$mnt"
mnt=''

# the guest
: > "$tmp/out"
"$root/src/p2-guests/run.sh" --secs 86400 --isolated --disk "$base" --disk "$disk" sl-kexts-guest -- -icount shift=auto \
  > "$tmp/out" 2> "$tmp/err" &
runner=$!
until rec=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$rec" ] && [ -s "$rec/logs/run.trace.txt" ]; do
  kill -0 $runner 2> /dev/null || fail "the guest did not start: $(tail -3 "$tmp/err")"
  sleep 1
done
say "record: $rec"
port=$(sed -n 's/^ssh 127.0.0.1://p' "$rec/machine.txt")
ssh=(ssh -F "$images/ssh/config" -o ServerAliveInterval=60 -o ServerAliveCountMax=10 -p "$port" leopard)
in_guest() {
  "${ssh[@]}" 'cat > /private/tmp/guest-build.sh' < "$here/guest-build.sh" 2>> "$tmp/ssh.err" \
    && "${ssh[@]}" "sudo -H -S -p '' bash /private/tmp/guest-build.sh $1 $there" < "$images/ssh/password" 2>> "$tmp/ssh.err"
}
alive() { kill -0 $runner 2> /dev/null || fail "the guest has ended: $rec"; }
end=$((SECONDS + 1800))
until "${ssh[@]}" true < /dev/null 2> /dev/null; do alive; [ $SECONDS -lt $end ] || fail "no login: $rec"; sleep 5; done
in_guest mount > "$rec/guest.txt" || fail "no disk in the guest: $rec/guest.txt"
say "the kexts"
start=$SECONDS
in_guest build || fail "the build does not start: $rec"
last='' now=''
until grep -q '^exit ' <<< "$now"; do
  alive
  sleep 20
  if now=$(in_guest progress) && [ "$now" != "$last" ]; then echo "$((SECONDS - start)) $now" >> "$rec/progress.txt"; last=$now; fi
done
took=$((SECONDS - start))
say "the build ended after $took s: $(tail -1 <<< "$now")"
mkdir "$tmp/made"
in_guest products | /usr/bin/bsdtar -xf - -C "$tmp/made" || fail "the products do not come back: $rec"
in_guest shutdown || true
wait $runner || say "the guest did not end by itself: $rec"
runner=''
cp -R "$tmp/made" "$rec/"
grep -qx 'exit 0' <<< "$now" || { cat "$tmp/made/failed.txt" >&2; fail "not all are built: $rec/made"; }

for b in "${builds[@]}"; do
  dir=$(dir_of "$b")
  mkdir -p "$dir"
  echo unfinished > "$dir/basis"
  rm -rf "${dir:?}"/*.kext "${dir:?}"/*.build "${dir:?}"/{sha256,record}.txt
  for p in "$stage/$b"/*.parts; do
    name=$(basename "$p" .parts)
    executable=$(plutil -extract CFBundleExecutable raw -o - "$p/Info.plist")
    mkdir -p "$dir/$name.kext/Contents/MacOS"
    cp "$p/Info.plist" "$dir/$name.kext/Contents/"
    mv "$tmp/made/$b/$name" "$dir/$name.build"
    mv "$dir/$name.build/$name" "$dir/$name.kext/Contents/MacOS/$executable"
  done
  for p in "$stage/$b"/*.parts; do
    name=$(basename "$p" .parts) beside=()
    while read -r n; do [ -z "$n" ] || beside+=("$dir/$n.kext"); done < "$p/beside"
    python3 -B "$here/parts.py" link --media "$tools/media" "$dir/$name.kext" "$b" ${beside[@]+"${beside[@]}"} \
      > "$dir/$name.build/link.txt" 2>&1 || { cat "$dir/$name.build/link.txt" >&2; fail "$name does not link on $b"; }
  done
  { echo "built in the guest: $rec"; echo "both builds took $took s, 1 job"; } > "$dir/record.txt"
  (cd "$dir" && shasum -a 256 *.kext/Contents/MacOS/* > sha256.txt)
done
for b in "${builds[@]}"; do echo "$basis" > "$(dir_of "$b")/basis"; done
dir_of 10A96
dir_of 10A190
