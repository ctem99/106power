#!/bin/sh
# P2: the guest's side of src/p2-guests/community.sh, which sends it to the Leopard guest over ssh and runs it as root there:
#   erase <name>           the second disk, blank until now, gets an Apple partition map with one Journaled HFS+ volume <name>
#   restore <image> <md5>  starts, in the background: a copy of the image on Leopard's own disk, as imagescan writes its
#                          checksums into the image; its md5 compared; asr imagescan; asr restore --erase to that volume
#   progress               the step it is at with asr's last words; at the end "exit <status>"
#   messages               all of asr's messages
#   bless                  blesses the restored volume with its own BootX, and says what is blessed
# From erase on neither kextd nor Spotlight runs, which would write caches and an index of Leopard's making to the volume.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
dir=/private/var/root/p2-community
fail() { echo "$*"; exit 1; }

case $1 in
erase)
  root=$(df / | sed -n 's,^/dev/\(disk[0-9]*\)s.*,\1,p')
  disk=
  for d in $(diskutil list 2> /dev/null | sed -n 's,^/dev/,,p'); do
    [ $d != $root ] && [ "$(diskutil list $d 2> /dev/null | grep -c '^ *[0-9]*:')" -eq 1 ] && disk="$disk $d"
  done
  [ "$(echo $disk | wc -w)" -eq 1 ] || fail "not one blank disk but:$disk"
  rm -rf $dir
  mkdir $dir
  diskutil partitionDisk $disk 1 APMFormat "Journaled HFS+" "$2" 100% 2> /dev/null || fail "$disk is not partitioned"
  diskutil list $disk | sed -n 's,.* Apple_HFS .* \(disk[0-9]*s[0-9]*\)$,/dev/\1,p' > $dir/target
  tries=0
  until mount | grep -q "^$(cat $dir/target) on /Volumes/$2 (hfs, .*journaled"; do
    tries=$((tries + 1))
    [ $tries -le 60 ] || { mount; fail "$2 is not mounted as a journaled volume"; }
    sleep 1
  done
  # only once the new volume is mounted: unloaded before, the disk is not mounted, and asr's erase of it ends with "timed out"
  launchctl unload /System/Library/LaunchDaemons/com.apple.kextd.plist
  launchctl unload /System/Library/LaunchDaemons/com.apple.metadata.mds.plist
  killall kextcache 2> /dev/null
  diskutil list $disk
  ;;
restore)
  [ -f "$2" ] || fail "no image $2"
  cat > $dir/run.sh <<END
step() { echo "== \$*"; "\$@" || { echo "exit \$?"; exit 1; }; }
echo began > $dir/began
step cp "$2" $dir/image.dmg
step test "\$(openssl md5 < $dir/image.dmg | sed 's/.* //')" = $3
step asr imagescan --source $dir/image.dmg
step asr restore --source $dir/image.dmg --target $(cat $dir/target) --erase --noprompt
sync
echo "exit 0"
END
  nohup sh $dir/run.sh > $dir/messages.txt 2>&1 < /dev/null &
  # when the login ends before nohup has begun its work, the end of the login ends it too
  until [ -f $dir/began ]; do sleep 1; done
  ;;
progress)
  { grep '^== ' $dir/messages.txt | tail -1 | cut -c1-60
    tr '\r' '\n' < $dir/messages.txt | grep -v '^$' | tail -1 | cut -c1-200; } | paste -s -d ' ' -
  grep '^exit ' $dir/messages.txt || true
  ;;
messages)
  cat $dir/messages.txt
  ;;
bless)
  target=$(cat $dir/target)
  mount | grep -q "^$target on " || diskutil mount $target
  volume=$(mount | sed -n "s,^$target on \(.*\) (.*,\1,p")
  core="$volume/System/Library/CoreServices"
  [ -f "$core/BootX" ] || fail "no BootX in $volume"
  bless --folder "$core" --file "$core/BootX" 2> /dev/null || fail "$volume is not blessed"
  mount | grep "^$target on "
  bless --info "$volume" 2> /dev/null
  ls -ln "$core/BootX"
  diskutil info $target
  ;;
*)
  sed -n '/^#   erase/,/^export/s/^#   //p' "$0" >&2
  exit 2
  ;;
esac
