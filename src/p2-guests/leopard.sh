#!/bin/bash
# P2: makes the Leopard guest images of work/p2-guests/ with src/p2-guests/run.sh, on mac99 and, the last, on its G5 machine.
#   usage: leopard.sh install
#          leopard.sh setup <disk>
#          leopard.sh update
#          leopard.sh g5
#     install   work/p2-guests/leopard-10.5.4.qcow2, from the Leopard 10.5.4 install DVD on a blank 40 GB disk, in two runs
#               whose steps are the lists of src/p2-guests/leopard-install.json, run by src/p2-guests/steps.py, which waits
#               for the pictures of src/p2-guests/leopard-screens/ to show, not for a time:
#                 "install"  the DVD (-boot d, -no-reboot): Disk Utility erases the disk as Mac OS Extended (Journaled),
#                            volume Leopard; Customize without Printer Drivers, Additional Fonts and Language Translations,
#                            with X11; the installer's check of the DVD is skipped, as run.sh has compared its sha256.
#                            The installer ends with "Install Failed ... could not make the computer start up from the
#                            volume": mac99's NVRAM has no variables for Mac OS X, so `bless --setBoot` crashes; the
#                            system is complete and the volume blessed. Its button Restart ends the run. Record runs/P2/leopard-install/
#                 "setup"    the first boot: Setup Assistant without registration, account `user`; the network unplugged, as
#                            Software Update would download 1 GB of updates at the first login; then, in Terminal,
#                            src/p2-guests/leopard-setup.sh from a disk image (Remote Login, the ssh key, no sleep, no
#                            screen saver, no scheduled Software Update), and the shutdown. Record runs/P2/leopard-setup/
#               A run in which a picture does not show in time is ended and tried again, up to three times in all.
#               The disk of the two is made one read-only qcow2 file, whose sha256 is printed; it belongs in
#               src/p2-guests/images.sha256, which tests/p2/leopard.sh reads.
#     setup     the second run alone, on <disk>, what an "install" run left in work/p2-guests/overlays/
#     update    work/p2-guests/leopard-10.5.8.qcow2, from leopard-10.5.4.qcow2 and Apple's combo update: the update's disk
#               image, made raw, is the guest's CD, and src/p2-guests/leopard-update.sh, sent over ssh, installs its package
#               with /usr/sbin/installer and restarts the guest; what the running system could not take is moved into place
#               during that start, and it restarts by itself once more. When nothing is pending, no cache is being built and
#               the desktop is there, each file of the package's bill of materials is compared with the disk, the guest is
#               restarted once more, looked at again and, when Spotlight's index is done, shut down. It reaches no other
#               machine all the while (run.sh --isolated), so Software Update finds nothing to download at a login. Its disk
#               is made one read-only file, whose sha256 is printed. Record runs/P2/leopard-update/: update.txt (what the
#               guest said, with the time), installer.txt, install.log (the guest's own), verify.txt
#     g5        work/p2-guests/leopard-g5-10.5.8.qcow2, from leopard-10.5.8.qcow2: the system installed on mac99 starts on the
#               G5 machine (970FX, two CPUs) as it is, no new installation needed. This run is its first start there, in which
#               kextcache makes the caches for that machine; when that and Spotlight's index are done the guest is shut down,
#               and its disk made one read-only file, whose sha256 is printed. The run's NVRAM goes beside it as
#               leopard-g5-10.5.8.nvram.img, for run.sh's --nvram. Isolated as the update. Record runs/P2/leopard-g5-first/
# An image that is there already is not made again: move it away first.
# work/p2-guests/ssh/ holds the guest's ssh key (id_rsa, id_rsa.pub) and the password of `user` (password; six
# characters, as the picture setup-account-filled shows), made here when missing; the steps name the password @PASSWORD@, as
# do the records once a run has ended. Its file config, written here, holds the options this Mac's ssh needs:
# ssh -F work/p2-guests/ssh/config -p <port> leopard [command].
# The guests run with -icount shift=auto, without which their kernel can panic ("Lock timeout"): the clock QEMU
# reads on macOS can step back, and the guest's timebase with it. Needs: what run.sh needs, ImageMagick (magick). About two hours when
# the Mac does little else; the update several hours, as the package's last script calls pkgutil for each of up to 4282 files;
# g5 about ten minutes.
# Exits 0 when the image is made; 1 when a run or a check fails, whose record tells where; 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
images=$main/work/p2-guests
qemu_img=$main/work/p16-qemu/$(uname -m)/install/bin/qemu-img
dvd="/Volumes/osport/resources/os/install/macosx/MacOSX-10.5.4/691-6232-A,2Z,Mac OS X Leopard v10.5.4. Install DVD (DVD DL).toast"
combo=/Volumes/osport/resources/os/install/macosx/MacOSX-10.5.8-Combo/MacOSXUpdCombo10.5.8.dmg
out=$images/leopard-10.5.4.qcow2
updated=$images/leopard-10.5.8.qcow2
g5=$images/leopard-g5-10.5.8.qcow2
g5_nvram=$images/leopard-g5-10.5.8.nvram.img

usage() { sed -n '/^#   usage:/,/^#          leopard/s/^# \{0,3\}//p' "$0" >&2; exit 2; }
die() { echo "leopard: $*" >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-leopard.XXXXXX")
runner= stepper= cd_image=
trap 'kill $stepper $runner 2>/dev/null || true; rm -rf "$tmp"; [ -z "$cd_image" ] || rm -f "$cd_image"' EXIT
trap 'exit 1' INT TERM

credentials() {
  mkdir -p "$images/ssh"
  chmod 700 "$images/ssh"
  [ -f "$images/ssh/id_rsa" ] || ssh-keygen -q -t rsa -b 2048 -N '' -C leopard-guest -f "$images/ssh/id_rsa"
  [ -f "$images/ssh/password" ] || (umask 077; python3 -I -c 'import secrets, string
print("".join(secrets.choice(string.ascii_lowercase + string.digits) for _ in range(6)), end="")' > "$images/ssh/password")
  cat > "$images/ssh/config" <<END
Host leopard
  HostName 127.0.0.1
  User user
  IdentityFile $images/ssh/id_rsa
  IdentitiesOnly yes
  BatchMode yes
  ConnectTimeout 120
  HostKeyAlgorithms +ssh-rsa
  PubkeyAcceptedAlgorithms +ssh-rsa
  KexAlgorithms diffie-hellman-group14-sha1
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
END
}

# guest <list of leopard-install.json> <secs> <run.sh options ...>: runs the guest as leopard-<list>, its overlay kept, with
# the list's steps, and sets $rec, the record, and $disk, the overlay; again when a step did not succeed. The run must end by
# the guest's own restart or shutdown.
guest() {
  local list=$1 secs=$2 try rc did
  shift 2
  python3 -I - "$here/leopard-install.json" "$images/ssh/password" > "$tmp/steps.json" <<'END'
import json, sys
print(json.dumps(json.load(open(sys.argv[1])), indent=1).replace("@PASSWORD@", open(sys.argv[2]).read()))
END
  for try in 1 2 3; do
    rc=0 did=0
    "$here/run.sh" --secs "$secs" --keep "leopard-$list" "$@" -- -no-reboot -icount shift=auto > "$tmp/out" &
    runner=$!
    until rec=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$rec" ] && grep -qs 'steps finished' "$rec/logs/run.trace.txt"; do
      kill -0 $runner 2>/dev/null || die "the $list run did not start"
      sleep 1
    done
    echo "record: $rec"
    disk=$(sed -n 's/.* overlay //p' "$rec/disks.txt")
    python3 -I "$here/steps.py" "$rec" "$tmp/steps.json" "$list" "$here/leopard-screens" &
    stepper=$!  # in the background, so that a signal reaches this script at once
    wait $stepper || did=$?
    stepper=
    [ $did -eq 0 ] || kill $runner 2>/dev/null || true
    wait $runner || rc=$?
    runner=
    cp "$here/leopard-install.json" "$rec/steps.json"
    # steps.txt has the text typed, monitor.txt each key
    python3 -I - "$images/ssh/password" "$rec/steps.txt" <<'END'
import sys
text = open(sys.argv[2]).read()
open(sys.argv[2], "w").write(text.replace(open(sys.argv[1]).read(), "@PASSWORD@"))
END
    if [ $did -eq 0 ]; then
      [ $rc -eq 0 ] && grep -q '\] qemu exited by itself, rc=0$' "$rec/trace.txt" \
        || die "the $list run failed or did not end by itself: $rec; its disk is $disk"
      return
    fi
    echo "leopard: the $list run did not go as its steps say" >&2
    rm -f "$disk"
  done
  die "the $list run failed three times"
}

prepare() {
  [ ! -e "$out" ] || die "$out is there already"
  command -v magick > /dev/null || die "no magick"
  mkdir -p "$images/overlays"
  credentials
}

install() {
  local blank=$images/overlays/leopard-blank-$$.qcow2
  prepare
  "$qemu_img" create -q -f qcow2 "$blank" 40G
  guest install 36000 --boot d --disk "$blank" --cd "$dvd"
  installed=$disk
  setup "$installed"
  rm -f "$installed" "$blank"
}

# one_file <overlay> <image>: makes the overlay and what it lies on one read-only file and prints its sha256
one_file() {
  local new=$images/overlays/$(basename "$2" .qcow2)-$$.qcow2
  "$qemu_img" convert -O qcow2 "$1" "$new"
  "$qemu_img" check -q "$new" || die "qemu-img check of $new fails"
  chmod 444 "$new"
  mv -n "$new" "$2"
  echo "$2 sha256 $(openssl dgst -sha256 -r "$2" | cut -d' ' -f1)"
}

setup() {
  local cd=$images/leopard-setup-$$.dmg
  prepare
  [ -f "$1" ] || die "no disk $1"
  mkdir "$tmp/setup"
  cp "$here/leopard-setup.sh" "$tmp/setup/setup.sh"
  cp "$images/ssh/id_rsa.pub" "$tmp/setup/authorized_keys"
  chmod 644 "$tmp/setup"/*
  hdiutil makehybrid -quiet -hfs -hfs-volume-name SETUP -o "$cd" "$tmp/setup"
  guest setup 14400 --boot c --disk "$1" --cd "$cd"
  one_file "$disk" "$out"
  rm -f "$disk" "$cd"
}

side=$here/leopard-update.sh  # what in_guest runs

# in_guest <arguments of leopard-update.sh>: runs it as root in the guest of the update run; no output when ssh fails
in_guest() {
  local ssh=(ssh -F "$images/ssh/config" -o ServerAliveInterval=60 -o ServerAliveCountMax=5 -p "$port" leopard) args
  args=$(printf " '%s'" "$@")
  "${ssh[@]}" 'cat > /private/tmp/p2-update.sh' < "$side" 2>> "$tmp/ssh.err" \
    && "${ssh[@]}" "sudo -H -S -p '' sh /private/tmp/p2-update.sh$args" < "$images/ssh/password" 2>> "$tmp/ssh.err"
}

note() { echo "$(date -u +%H:%M:%SZ) $*" | tee -a "$rec/update.txt"; }

# settled <version> <secs>: waits until the guest, started since $boot, gives <version>, has nothing pending, builds no
# cache and shows its desktop; sets $boot to the time of that start
settled() {
  local end=$((SECONDS + $2)) state= last= now
  while [ $SECONDS -lt $end ]; do
    kill -0 $runner 2>/dev/null || die "the guest has ended: $rec; its disk is $disk"
    if state=$(in_guest state) && [ "$state" != "$last" ]; then note "state:"$'\n'"$state"; last=$state; fi
    now=$(sed -n 's/^boot //p' <<< "$state")
    if [ -n "$now" ] && [ "$now" != "$boot" ] \
      && [ "$(sed 1d <<< "$state")" = "$(printf 'version %s\npending nothing\ndesktop yes\nbusy nothing' "$1")" ]; then
      boot=$now
      return
    fi
    sleep 15
  done
  die "the guest did not come to rest with version $1 in $2 s: $rec; its disk is $disk"
}

# indexed <secs>: waits until Spotlight's index is done, which while it is made takes the processor from everything else
# at each start of the image. An index that is not done in that time is noted and is no failure: the image is as good
indexed() {
  local end=$((SECONDS + $1)) quiet=0 said=
  while [ $SECONDS -lt $end ]; do
    kill -0 $runner 2>/dev/null || die "the guest has ended: $rec; its disk is $disk"
    if said=$(in_guest indexing); then
      case $said in "indexing no"*) quiet=$((quiet + 1)) ;; *) quiet=0 ;; esac
      [ $quiet -lt 3 ] || { note "Spotlight's index is done"; return; }
    fi
    sleep 15
  done
  note "Spotlight's index was not done in $1 s ($said)"
}

# start <run.sh options> <guest>: starts it isolated, its overlay kept, and sets $rec, the record, $disk, the overlay, and $port
start() {
  "$here/run.sh" --keep --isolated "$@" -- -icount shift=auto > "$tmp/out" &
  runner=$!
  until rec=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$rec" ] && [ -s "$rec/logs/run.trace.txt" ]; do
    kill -0 $runner 2>/dev/null || die "the guest did not start"
    sleep 1
  done
  disk=$(sed -n 's/.* overlay //p' "$rec/disks.txt")
  port=$(sed -n 's/^ssh 127.0.0.1://p' "$rec/machine.txt")
  note "record: $rec"
}

# shut_down: shuts the guest down and waits until it has ended by itself
shut_down() {
  local rc=0
  in_guest shutdown -h
  wait $runner || rc=$?
  runner=
  [ $rc -eq 0 ] && grep -q '\] qemu exited by itself, rc=0$' "$rec/trace.txt" \
    || die "the guest did not end by itself: $rec; its disk is $disk"
}

# raw_cd <disk image>: checks its sha256 and makes it a raw image for the guest's CD, $cd_image, removed at the end
raw_cd() {
  grep -F "\`$(basename "$1")\`" "$(dirname "$1")/_SOURCE.md" \
    | grep -qF "$(openssl dgst -sha256 -r "$1" | cut -d' ' -f1)" || die "$1 has not the sha256 of its _SOURCE.md"
  cd_image=$images/$(basename "$1" .dmg)-$$.cdr
  hdiutil convert -quiet "$1" -format UDTO -o "$cd_image" 2> /dev/null || die "hdiutil cannot convert $1"
}

# installed <package> <secs>: installs it in the guest and waits for the installer's end, after which leopard-update.sh
# restarts the guest
installed() {
  local end=$((SECONDS + $2)) progress= last=
  in_guest install "$1" || die "the installer did not start: $rec"
  until grep -q '^exit ' <<< "$progress"; do
    kill -0 $runner 2>/dev/null && [ $SECONDS -lt $end ] || die "the installer did not end: $rec; its disk is $disk"
    sleep 30
    if progress=$(in_guest progress) && [ "$progress" != "$last" ]; then note "$progress"; last=$progress; fi
  done
  in_guest messages > "$rec/installer.txt" || true
  grep -q '^exit 0$' <<< "$progress" || die "the installer failed: $rec; its disk is $disk"
}

update() {
  local port boot=
  [ ! -e "$updated" ] || die "$updated is there already"
  [ -r "$out" ] || die "no $out"
  mkdir -p "$images/overlays"
  credentials
  raw_cd "$combo"
  start --secs 172800 --disk "$out" --cd "$cd_image" leopard-update
  settled 10.5.4 14400
  installed "/Volumes/Mac OS X Update Combined/$(basename "$combo" .dmg).pkg" 57600
  settled 10.5.8 43200
  in_guest verify com.apple.pkg.update.os.10.5.8.combo > "$rec/verify.txt" || die "the files are not compared: $rec"
  note "files: $(cut -d' ' -f1 "$rec/verify.txt" | sort | uniq -c | tr '\n' ' ')($(head -1 "$rec/verify.txt"))"
  in_guest shutdown -r
  settled 10.5.8 14400
  indexed 14400
  in_guest log > "$rec/install.log"
  in_guest clean
  shut_down
  one_file "$disk" "$updated"
  rm -f "$disk"
}

g5() {
  local port boot=
  [ ! -e "$g5" ] && [ ! -e "$g5_nvram" ] || die "$g5 or $g5_nvram is there already"
  [ -r "$updated" ] || die "no $updated"
  mkdir -p "$images/overlays"
  [ -r "$images/ssh/config" ] && [ -r "$images/ssh/password" ] || die "no login settings in $images/ssh"
  start --secs 21600 --machine g5 --disk "$updated" leopard-g5-first
  settled 10.5.8 3600
  indexed 7200
  boot=                           # kextcache starts only a while after the desktop shows: looked at again
  settled 10.5.8 3600
  in_guest clean
  shut_down
  one_file "$disk" "$g5"
  cp "$rec/nvram.img" "$g5_nvram"
  chmod 444 "$g5_nvram"
  echo "$g5_nvram sha256 $(openssl dgst -sha256 -r "$g5_nvram" | cut -d' ' -f1)"
  rm -f "$disk"
}

[ "${BASH_SOURCE[0]}" = "$0" ] || return 0  # xcode.sh and snowleopard.sh take the functions above

case ${1:-}:$# in
  install:1) install ;;
  setup:2) setup "$2" ;;
  update:1) update ;;
  g5:1) g5 ;;
  *) usage ;;
esac
