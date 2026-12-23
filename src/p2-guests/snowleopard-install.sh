#!/bin/sh
# P2: the guest's side of src/p2-guests/snowleopard.sh, which sends it to the guest over ssh and runs it as root there. All but
# the last command run in the Leopard guest, whose second disk becomes the disk of a Snow Leopard build:
#   erase <name>      the disk, blank until now, gets an Apple partition map with one Journaled HFS+ volume <name>
#   packages <DVD>    starts, in the background, /usr/sbin/installer on the packages of the DVD mounted at <DVD>, one after
#                     another onto the volume, in the order of the outline in OSInstall.mpkg's Distribution. The mpkg itself
#                     cannot be used: its hostArchitectures names i386 only, so that the installer of a PowerPC system
#                     answers "Mac OS X cannot be installed on this computer". Left out, as in the Leopard guest: the printer
#                     drivers, AdditionalFonts and the translations; and BootCamp and OSUpgrade, which the mpkg installs only
#                     on an Intel Mac and over a Mac OS X 10.3 or later
#   progress          the packages installed so far, each with its status and seconds; at the end "all"
#   messages          the installer's messages, package by package
#   parts <folder>    puts the kexts of <folder>/Extensions, where each lies as in /System/Library/Extensions, into the volume,
#                     owner root:wheel; a kext that is there already is left and refused. Removes every kernel cache and mkext
#                     (made for another set of kexts), and blesses the volume with its own BootX, or, when it has none, with
#                     <folder>/bootx.bootinfo, which is refused when it has one
#   account <folder>  makes `user` of this Leopard guest a user of the volume, with its password, its automatic login and the
#                     key <folder>/authorized_keys, Remote Login on, and Setup Assistant marked as done
#   compare <DVD>     compares each file that the packages' bills of materials list with the volume, by its size and CRC, and
#                     prints per package "<package> same <n>", and "missing" or "different" with the path. The
#                     names that begin with "._" are left out: they stand for resource forks, which go into their files
# In the Snow Leopard guest itself, at its first start:
#   settings          no sleep, no screen saver, no scheduled Software Update; each is read back, and a line "bad: ..." and
#                     status 1 tell of one that is not so
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
volume="/Volumes/Snow Leopard"
dir=/private/var/root/p2-snowleopard
packages="BaseSystem Essentials BSD iPodSupport PodcastCapture Directory JavaTools AdditionalEssentials AdditionalSpeechVoices
  AsianLanguagesSupport MediaFiles MigrationAssistant Mail AddressBook iCal Automator DVDPlayer iTunes iChat Java Safari
  OxfordDictionaries X11User ACL OSInstall"
buddy=/usr/libexec/PlistBuddy
fail() { echo "$*"; exit 1; }
mounted() { mount | grep -q " on $volume (hfs, local, journaled)$" || fail "$volume is not mounted as a journaled volume with owners"; }

case $1 in
erase)
  root=$(df / | sed -n 's,^/dev/\(disk[0-9]*\)s.*,\1,p')
  disk=
  for d in $(diskutil list 2> /dev/null | sed -n 's,^/dev/,,p'); do
    [ $d != $root ] && [ "$(diskutil list $d 2> /dev/null | grep -c '^ *[0-9]*:')" -eq 1 ] && disk="$disk $d"
  done
  [ "$(echo $disk | wc -w)" -eq 1 ] || fail "not one blank disk but:$disk"
  diskutil partitionDisk $disk 1 APMFormat "Journaled HFS+" "$2" 100% 2> /dev/null || fail "$disk is not partitioned"
  mounted
  ;;
packages)
  mounted
  [ -d "$2/System/Installation/Packages" ] || fail "no packages in $2"
  rm -rf $dir
  mkdir $dir
  # until the next start no Spotlight, and no kextd, which makes an mkext of the volume at each change of its extensions
  # and holds up the shutdown until it is done
  launchctl unload /System/Library/LaunchDaemons/com.apple.metadata.mds.plist
  launchctl unload /System/Library/LaunchDaemons/com.apple.kextd.plist
  cat > $dir/run.sh <<END
echo began > $dir/began
for p in $(echo $packages); do
  began=\$(date +%s)
  installer -verboseR -pkg "$2/System/Installation/Packages/\$p.pkg" -target "$volume" > $dir/\$p.txt 2>&1
  echo "\$p status \$? seconds \$((\$(date +%s) - began))" >> $dir/done
done
echo all >> $dir/done
sync
END
  : > $dir/done
  nohup sh $dir/run.sh > /dev/null 2>&1 < /dev/null &
  # when the login ends before nohup has begun its work, the end of the login ends it too
  until [ -f $dir/began ]; do sleep 1; done
  ;;
progress)
  cat $dir/done
  ;;
messages)
  for p in $packages; do echo "== $p"; grep -v '^installer:%' $dir/$p.txt; done
  ;;
parts)
  mounted
  ext="$volume/System/Library/Extensions"
  # Leopard's kextd would make an mkext of its own for the volume and hold up the shutdown until it is done
  launchctl unload /System/Library/LaunchDaemons/com.apple.kextd.plist
  killall kextcache 2> /dev/null
  cd "$2/Extensions" || exit 1
  find . -name '*.kext' -prune | while read -r k; do
    for kext in $(find "$k" -name '*.kext'); do
      # a folder without an Info.plist is a kext of the build that only holds the plug-in
      [ -f "$kext/Contents/Info.plist" ] || continue
      [ ! -e "$ext/$kext" ] || { echo "there already: $kext"; continue; }
      [ -d "$ext/$(dirname "$kext")" ] || mkdir -p "$ext/$(dirname "$kext")"
      ditto "$kext" "$ext/$kext" && chown -R root:wheel "$ext/$kext" && chmod -R go-w,a+rX "$ext/$kext" && echo "put in: ${kext#./}"
    done
  done
  touch "$ext"
  rm -rf "$volume/System/Library/Extensions.mkext"* "$volume/System/Library/Caches/com.apple.kernelcaches" \
    "$volume/System/Library/Caches/com.apple.kext"* "$volume/System/Library/Caches/com.apple.bootstamps"
  own="$volume/usr/standalone/ppc/bootx.bootinfo"
  if [ -f "$2/bootx.bootinfo" ]; then
    if [ -e "$own" ]; then
      echo "there already: /usr/standalone/ppc/bootx.bootinfo"
    else
      mkdir -p "$volume/usr/standalone/ppc" && install -m 644 -o root -g wheel "$2/bootx.bootinfo" "$own" \
        && echo "put in: /usr/standalone/ppc/bootx.bootinfo"
    fi
  fi
  bless --folder "$volume/System/Library/CoreServices" --bootinfo "$own" \
    --label "Snow Leopard" 2> /dev/null || fail "the volume is not blessed"
  cmp "$own" "$volume/System/Library/CoreServices/BootX" || fail "BootX is not that of /usr/standalone/ppc"
  bless --info "$volume" 2> /dev/null
  ;;
account)
  mounted
  users=var/db/dslocal/nodes/Default
  id=$($buddy -c "Print :generateduid:0" /$users/users/user.plist) || exit 1
  install -m 600 -o root -g wheel /$users/users/user.plist "$volume/$users/users/user.plist"
  mkdir -p "$volume/var/db/shadow/hash"
  chmod 700 "$volume/var/db/shadow" "$volume/var/db/shadow/hash"
  install -m 600 -o root -g wheel "/var/db/shadow/hash/$id" "$volume/var/db/shadow/hash/$id"
  admin="$volume/$users/groups/admin.plist"
  grep -q '<string>user</string>' "$admin" || $buddy -c "Add :users: string user" "$admin"
  $buddy -c "Print :groupmembers" "$admin" > /dev/null 2>&1 || $buddy -c "Add :groupmembers array" "$admin"
  grep -q "$id" "$admin" || $buddy -c "Add :groupmembers: string $id" "$admin"
  home="$volume/Users/user"
  [ -d "$home" ] || ditto "$volume/System/Library/User Template/English.lproj" "$home"
  # loginwindow starts Setup Assistant at a user's first login unless the user's file already names this system: the build
  # 10A96 is 10 << 21 | (A = 0) << 16 | 96 << 5, a letter at the end counts from 1; the version 10.6 is 0x0a060000
  sys="$volume/System/Library/CoreServices/SystemVersion.plist"
  b=$($buddy -c "Print :ProductBuildVersion" "$sys") v=$($buddy -c "Print :ProductVersion" "$sys")
  bn=$(perl -e '$ARGV[0] =~ /^(\d+)([A-Z])(\d+)([a-z]?)$/ or exit 1;
    print $1 << 21 | (ord($2) - 65) << 16 | $3 << 5 | ($4 ? ord($4) - 96 : 0)' "$b") || fail "the build $b is not read"
  vn=$(perl -e '@v = split /\./, $ARGV[0]; print $v[0] << 24 | $v[1] << 16 | $v[2] << 8' "$v")
  stamps="$home/Library/Preferences/loginwindow.plist"
  rm -f "$stamps"
  $buddy -c "Add :BuildVersionStampAsNumber integer $bn" -c "Add :BuildVersionStampAsString string $b" \
    -c "Add :SystemVersionStampAsNumber integer $vn" -c "Add :SystemVersionStampAsString string $v" "$stamps" > /dev/null
  mkdir -p "$home/.ssh"
  cp "$2/authorized_keys" "$home/.ssh/authorized_keys"
  chown -R 501:20 "$home"
  chmod 700 "$home/.ssh"
  chmod 600 "$home/.ssh/authorized_keys"
  install -m 600 -o root -g wheel /etc/kcpassword "$volume/etc/kcpassword"
  defaults write "$volume/Library/Preferences/com.apple.loginwindow" autoLoginUser user 2> /dev/null
  chmod 644 "$volume/Library/Preferences/com.apple.loginwindow.plist"
  touch "$volume/var/db/.AppleSetupDone"
  # QEMU's USB keyboard (product 1, vendor 1575, country 0) is an ANSI one: without this Keyboard Setup Assistant asks
  kind="$volume/Library/Preferences/com.apple.keyboardtype.plist"
  rm -f "$kind"
  $buddy -c "Add :keyboardtype dict" -c "Add :keyboardtype:1-1575-0 integer 40" "$kind" > /dev/null
  chmod 644 "$kind"
  for t in rsa1:ssh_host_key rsa:ssh_host_rsa_key dsa:ssh_host_dsa_key; do
    [ -f "$volume/etc/${t#*:}" ] || ssh-keygen -q -t ${t%%:*} -f "$volume/etc/${t#*:}" -N "" -C "" < /dev/null > /dev/null
  done
  ssh="$volume/System/Library/LaunchDaemons/ssh.plist"
  $buddy -c "Print :Disabled" "$ssh" > /dev/null 2>&1 && $buddy -c "Delete :Disabled" "$ssh"
  echo "account user $id, Remote Login $($buddy -c 'Print :Disabled' "$ssh" > /dev/null 2>&1 && echo off || echo on)"
  ;;
compare)
  mounted
  cd "$volume" || exit 1
  mkdir -p $dir/bom
  for p in $packages; do
    rm -f $dir/bom/Bom
    (cd $dir/bom && xar -xf "$2/System/Installation/Packages/$p.pkg" Bom 2> /dev/null)
    [ -f $dir/bom/Bom ] || { echo "$p same 0 (no files)"; continue; }
    lsbom -f -p csf $dir/bom/Bom | sed 's/	/ /;s/	/ /' | grep -v '/\._[^/]*$' | sort > $dir/want
    sed 's/^[0-9]* [0-9]* //' $dir/want | tr '\n' '\0' | xargs -0 cksum 2> /dev/null | sort > $dir/have
    echo "$p same $(comm -12 $dir/want $dir/have | wc -l | tr -d ' ')"
    comm -23 $dir/want $dir/have | sed 's/^[0-9]* [0-9]* //' | while IFS= read -r f; do
      if [ -f "$f" ]; then echo "different $f"; else echo "missing $f"; fi
    done
  done
  ;;
settings)
  {
    pmset -a sleep 0 displaysleep 0 disksleep 0
    sudo -H -u user defaults -currentHost write com.apple.screensaver idleTime -int 0
    sudo -H -u user softwareupdate --schedule off
  } > /dev/null 2>&1
  bad=0
  is() { what=$1; shift; if "$@"; then echo "is: $what"; else echo "bad: $what"; bad=1; fi; }
  no_sleep() { [ "$(pmset -g | awk '$1 ~ /^(sleep|displaysleep|disksleep)$/ && $2 == 0' | wc -l)" -eq 3 ]; }
  no_saver() { [ "$(sudo -H -u user defaults -currentHost read com.apple.screensaver idleTime 2> /dev/null)" = 0 ]; }
  no_update() { sudo -H -u user softwareupdate --schedule 2> /dev/null | grep -qi "is off"; }
  is "no sleep" no_sleep
  is "no screen saver" no_saver
  is "no scheduled Software Update" no_update
  exit $bad
  ;;
*)
  sed -n '/^#   erase/,/^export/s/^#   //p' "$0" >&2
  exit 2
  ;;
esac
