#!/bin/bash
# P2: the guest's side of src/p2-snowleopard/guest.sh, which sends it over ssh to a Leopard 10.5.8 guest with Xcode 3.1.4 and runs
# it there as root:
#   mount <folder>     mounts the disk whose volume is KEXTS at <folder>; ends what takes the processor from the compilers
#   build <folder>     starts the build of every <folder>/<build>/<name>.parts in the background, into <folder>/made/<build>/<name>/:
#                      each file by gcc-4.0 with the options of the parts and the driver's own, from its source folder; then
#                      kmod_info.c, and all with Xcode's libkmodc++.a (libkmod.a when no object has constructors) and
#                      libcc_kext.a into one relocatable object
#   progress <folder>  how many files were compiled, the last command, and after the end "exit <status>"
#   products <folder>  a tar of <folder>/made on stdout
#   shutdown           shuts the guest down
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C TZ=UTC
umask 022
dir=$2
made=$dir/made
driver="gcc-4.0 -arch ppc -static"

run() { echo "$*" >> "$out/commands.txt"; "$@" >> "$out/messages.txt" 2>&1; }
lines() { list=(); while IFS= read -r l; do [ -z "$l" ] || list[${#list[@]}]=$l; done < "$1"; }

# compile <file> <object>: the assembly stays beside the object
compile() {
  local language=() s
  s=$(basename "${1%.*}").s
  case $1 in *.s|*.S) language=(-x assembler-with-cpp) ;; *) language=(-save-temps) ;; esac
  run $driver "${options[@]}" "${language[@]}" -c "$1" -o "$2" || return 1
  if [ "${language[0]}" = -save-temps ]; then mv "$s" "${2%.o}.s"; rm -f "${s%.s}.ii" "${s%.s}.i"; fi
}

kext() {      # kext <build> <name>
  local parts=$dir/$1/$2.parts n=0 f object objects=() libraries=(-lkmod)
  out=$made/$1/$2
  mkdir -p "$out"
  lines "$parts/options"; options=("${list[@]}")
  lines "$parts/files"
  cd "$dir/$1/source/$(cat "$parts/source")" || return 1
  for f in "${list[@]}"; do
    n=$((n + 1))
    object=$out/$(printf %03d $n)-$(basename "${f%.*}").o
    compile "$f" "$object" || return 1
    objects[${#objects[@]}]=$object
  done
  cd "$parts" && compile kmod_info.c "$out/kmod_info.o" || return 1
  if nm -u "${objects[@]}" | grep -qx .constructors_used; then libraries=(-lkmodc++ -lkmod); fi
  run $driver -nostdlib -r -o "$out/$2" "${objects[@]}" "$out/kmod_info.o" "${libraries[@]}" -lcc_kext
}

all() {
  local p b n status=0
  for p in "$dir"/*/*.parts; do
    b=$(basename "$(dirname "$p")") n=$(basename "$p" .parts)
    if ! kext "$b" "$n"; then
      status=1
      { echo "$n for $b:"; tail -20 "$made/$b/$n/messages.txt"; } >> "$made/failed.txt"
    fi
  done
  sync
  echo $status > "$dir/build.rc"
}

case $1 in
mount)
  mdutil -a -i off > /dev/null 2>&1
  launchctl unload -w /System/Library/LaunchDaemons/com.apple.metadata.mds.plist 2> /dev/null
  killall Spotlight 2> /dev/null
  pmset -a sleep 0 displaysleep 0 disksleep 0 > /dev/null 2>&1
  disk=$(diskutil list | awk '$2 ~ /^Apple_HFS/ && $3 == "KEXTS" { print $NF }')
  [ -n "$disk" ] || { echo "guest: no disk with the volume KEXTS"; diskutil list; exit 1; }
  diskutil unmount "/dev/$disk" > /dev/null 2>&1
  mkdir -p "$dir"
  mount -t hfs "/dev/$disk" "$dir" || exit 1
  ls "$dir"
  gcc-4.0 --version | head -1
  ;;
build)
  mkdir -p "$made"
  : > "$made/failed.txt"
  (trap '' HUP; all) > /dev/null 2>&1 < /dev/null &
  ;;
progress)
  echo "$(find "$made" -name '*.o' | wc -l | tr -d ' ') objects, $(ls -t "$made"/*/*/commands.txt 2> /dev/null | head -1)"
  [ ! -s "$dir/build.rc" ] || echo "exit $(cat "$dir/build.rc")"
  ;;
products)
  cd "$dir" && gnutar -cf - -C "$made" .
  ;;
shutdown)
  shutdown -h now
  ;;
*)
  echo "guest: no such command: $1"
  exit 2
  ;;
esac
