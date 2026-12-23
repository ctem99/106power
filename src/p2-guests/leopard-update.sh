#!/bin/sh
# P2: the guest's side of the runs of src/p2-guests/leopard.sh and src/p2-guests/xcode.sh, which send it to the Leopard
# guest over ssh and run it as root there:
#   install <pkg>     starts /usr/sbin/installer on <pkg> with / as the target, in the background, so that a lost connection
#                     does not end it; its messages go to $dir/installer.txt, its status at the end to $dir/installer.rc.
#                     Then it restarts the guest itself: once the package's files are written, the launchd in memory can
#                     no longer make a session ("Bug: launchd_core_logic.c:6362" in system.log), so sshd ends each login
#                     with status 254 until a restart, and nobody could ask for one from outside
#   progress          the last line of the installer's messages, and after its end "exit <status>"; while the installer
#                     runs the package's scripts no login comes this far
#   messages, log     the installer's messages; the system's /var/log/install.log
#   state             one line per fact: boot (the time of this start), version (sw_vers -productVersion), pending (what of
#                     the update still waits for a start of the system, else "nothing"), desktop (yes when Finder and Dock
#                     run as `user`), busy (what still builds a cache, else "nothing"). It also gives what builds a cache the
#                     processor: kextcache, which kextd starts at the lowest priority, gets the ordinary one, and
#                     Spotlight's menu is stopped (SIGSTOP) until the next restart. While Spotlight indexes, the pulsing dot
#                     in its icon keeps WindowServer drawing, two thirds of the emulated processor (measured), and
#                     kextcache got next to nothing of the rest
#   indexing          looks for a minute how much of the processor Spotlight's indexing (mds, mdworker) takes: "indexing yes"
#                     from 3 s on, else "indexing no", each with the seconds
#   choose <mpkg> <package> ...   makes $chosen/<name of mpkg>, the installer package <mpkg> with none of its component
#                     packages but the named ones (their ids without com.apple.pkg.), each installed where the mpkg puts it
#   verify <package> [<folder>]   compares each file that the bill of materials of <package>, the id of an installed one or
#                     a flat package file, lists with the disk (in <folder>, default /), by its size and CRC, and prints
#                     "same <n>", "missing <path>" and "different <path>"
#   shutdown -r|-h    restarts the guest or shuts it down (Spotlight's menu going on, so that it can end)
#   clean             removes $dir and $chosen
# What an update cannot replace in the running system it leaves in /System/InstallAtStartup; at the next start launchctl
# runs /etc/rc.installer_cleanup (Install.framework's), which moves it into place, removes both and restarts once more. A
# LaunchDaemon com.apple.su.startup of the package does the last step and removes itself.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
dir=/private/var/root/p2-update  # /tmp is emptied at each start
chosen=/private/var/root/p2-chosen

# pids <extended regular expression>: of the processes whose command line has it
pids() { ps -axo pid,command | egrep "$1" | grep -v egrep | awk '{ print $1 }'; }
spotlight_menu='/Spotlight\.app/Contents/MacOS/Spotlight'

case $1 in
install)
  [ -f "$2" ] || { echo "no package $2" >&2; exit 1; }
  rm -rf $dir
  mkdir $dir
  pkg=$2 me=$0 nohup sh -c 'installer -verboseR -pkg "$pkg" -target / > '$dir'/installer.txt 2>&1
echo $? > '$dir'/installer.rc
sync
sh "$me" shutdown -r' > /dev/null 2>&1 < /dev/null &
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
  for p in $(pids '^ *[0-9]+ ([^ ]*/)?kextcache '); do renice 0 -p $p; done > /dev/null 2>&1
  for p in $(pids "$spotlight_menu"); do kill -STOP $p; done 2> /dev/null
  ;;
indexing)
  used() { ps -axo time,command | egrep '/(mds|mdworker)( |$)' | grep -v egrep \
    | awk '{ n = split($1, t, ":"); s = 0; for (i = 1; i <= n; i++) s = s * 60 + t[i]; sum += s } END { print sum + 0 }'; }
  before=$(used)
  sleep 60
  echo "$before $(used)" | awk '{ d = $2 - $1; if (d < 0) d = -d; print "indexing " (d >= 3 ? "yes" : "no") " " d }'
  ;;
choose)
  mpkg=$2
  shift 2
  rm -rf $chosen
  mkdir -p $chosen/parts
  cd $chosen/parts
  xar -xf "$mpkg" || exit 1
  names=$(echo "$*" | sed 's/\./\\./g;s/ /|/g')
  for p in "$@"; do
    grep -q "<pkg-ref id=[\"']com\.apple\.pkg\.$p[\"'].*file:" Distribution || { echo "no package $p in $mpkg" >&2; exit 1; }
  done
  sed '/<pkg-ref id=/!s/^/K/' Distribution | egrep "^K|com\.apple\.pkg\.($names)[\"']" | sed 's/^K//' > new
  mv new Distribution
  xar -cf "$chosen/$(basename "$mpkg")" * || exit 1
  ln -s "$(dirname "$mpkg")/Packages" $chosen/Packages  # where the Distribution's file: addresses point
  ;;
verify)
  bom=/Library/Receipts/boms/$2.bom
  if [ -f "$2" ]; then (cd $dir && xar -xf "$2" Bom) && bom=$dir/Bom; fi
  [ -f "$bom" ] || { echo "no $bom" >&2; exit 1; }
  cd "${3:-/}" || exit 1
  lsbom -f -p csf "$bom" | sed 's/	/ /;s/	/ /' | sort > $dir/want
  sed 's/^[0-9]* [0-9]* //' $dir/want | tr '\n' '\0' | xargs -0 cksum 2> /dev/null | sort > $dir/have
  echo "same $(comm -12 $dir/want $dir/have | wc -l | tr -d ' ')"
  comm -23 $dir/want $dir/have | sed 's/^[0-9]* [0-9]* //' | while IFS= read -r f; do
    if [ -f "$f" ]; then echo "different $f"; else echo "missing $f"; fi
  done
  ;;
shutdown)
  sync
  for p in $(pids "$spotlight_menu"); do kill -CONT $p; done 2> /dev/null
  # as a job of launchd's, so that ssh can end first: a process left behind by the login loses its way to launchd when ssh
  # has ended, and shutdown, which asks launchd for the restart, then ends without one. The job is gone with the restart
  launchctl submit -l p2.shutdown -- /bin/sh -c 'sleep 3; shutdown "$1" now; sleep 600' sh "$2"
  ;;
clean)
  rm -rf $dir $chosen
  ;;
*)
  sed -n '/^#   install/,/^#   clean/s/^#   //p' "$0" >&2
  exit 2
  ;;
esac
