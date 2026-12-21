#!/bin/sh
# P2: the guest's side of src/p2-guests/leopard.sh's update run, which sends it to the Leopard guest over ssh and runs it
# as root there:
#   install <pkg>     starts /usr/sbin/installer on <pkg> with / as the target, in the background, so that a lost connection
#                     does not end it; its messages go to $dir/installer.txt, its status at the end to $dir/installer.rc
#   progress          the last line of the installer's messages, and after its end "exit <status>"
#   messages, log     the installer's messages; the system's /var/log/install.log
#   state             one line per fact: boot (the time of this start), version (sw_vers -productVersion), pending (what of
#                     the update still waits for a start of the system, else "nothing"), desktop (yes when Finder and Dock
#                     run as `user`), busy (what still builds a cache, else "nothing")
#   verify <id>       compares each file that the bill of materials of the package <id> lists with the disk, by its size and
#                     CRC, and prints "same <n>", "missing <path>" and "different <path>"
#   shutdown -r|-h    restarts the guest or shuts it down
#   clean             removes $dir
# What an update cannot replace in the running system it leaves in /System/InstallAtStartup; at the next start launchctl
# runs /etc/rc.installer_cleanup (Install.framework's), which moves it into place, removes both and restarts once more. A
# LaunchDaemon com.apple.su.startup of the package does the last step and removes itself.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
dir=/private/var/root/p2-update  # /tmp is emptied at each start

case $1 in
install)
  [ -f "$2" ] || { echo "no package $2" >&2; exit 1; }
  rm -rf $dir
  mkdir $dir
  pkg=$2 nohup sh -c 'installer -verboseR -pkg "$pkg" -target / > '$dir'/installer.txt 2>&1
echo $? > '$dir'/installer.rc
sync' > /dev/null 2>&1 < /dev/null &
  ;;
progress)
  grep '^installer:' $dir/installer.txt | tail -1
  [ ! -s $dir/installer.rc ] || echo "exit $(cat $dir/installer.rc)"
  ;;
messages)
  cat $dir/installer.txt
  ;;
log)
  cat /var/log/install.log
  ;;
state)
  echo "boot $(sysctl -n kern.boottime)"
  echo "version $(sw_vers -productVersion 2> /dev/null)"
  pending=
  for f in /System/InstallAtStartup /etc/rc.installer_cleanup /etc/com.apple.su.startup \
    /System/Library/LaunchDaemons/com.apple.su.startup.plist; do
    [ ! -e $f ] || pending="$pending $f"
  done
  echo "pending ${pending:-nothing}"
  ps -axo user,command > /private/tmp/p2-ps
  desktop=yes
  for a in Finder Dock; do
    grep -q "^user  *[^ ]*/$a\.app/Contents/MacOS/$a" /private/tmp/p2-ps || desktop=no
  done
  echo "desktop $desktop"
  busy=$(sed -n 's/^[^ ]* *\([^ ]*\).*/\1/p' /private/tmp/p2-ps | sed 's,.*/,,' \
    | egrep '^(kextcache|update_dyld_shared_cache|installer|translate|lsregister)$' | sort -u | tr '\n' ' ')
  echo "busy ${busy:-nothing}"
  rm -f /private/tmp/p2-ps
  ;;
verify)
  bom=/Library/Receipts/boms/$2.bom
  [ -f "$bom" ] || { echo "no $bom" >&2; exit 1; }
  cd /
  lsbom -f -p csf "$bom" | sed 's/	/ /;s/	/ /' | sort > $dir/want
  sed 's/^[0-9]* [0-9]* //' $dir/want | tr '\n' '\0' | xargs -0 cksum 2> /dev/null | sort > $dir/have
  echo "same $(comm -12 $dir/want $dir/have | wc -l | tr -d ' ')"
  comm -23 $dir/want $dir/have | sed 's/^[0-9]* [0-9]* //' | while IFS= read -r f; do
    if [ -f "$f" ]; then echo "different $f"; else echo "missing $f"; fi
  done
  ;;
shutdown)
  sync
  # in the background, so that ssh can end first
  (sleep 3; shutdown "$2" now) > /dev/null 2>&1 < /dev/null &
  ;;
clean)
  rm -rf $dir
  ;;
*)
  sed -n '/^#   install/,/^#   clean/s/^#   //p' "$0" >&2
  exit 2
  ;;
esac
