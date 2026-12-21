#!/bin/bash
# P2: makes work/p2-guests/powerdarwin-9L30-1.qcow2, the Darwin 9.8 guest of the project: PowerDarwin's published image
# (R/os/src/macosx/PowerDarwin-releases/9L30-1), whose kernel is xnu-1228.15.4, after its first boot on mac99, with root's
# password and an ssh key put in.
#   usage: powerdarwin.sh
#   image     PowerDarwin-9L30-1.img.gz, compared with its SHA256SUMS, is unpacked under a temporary name and renamed to
#             work/p2-powerdarwin/PowerDarwin-9L30-1.img, read-only; one that is there already is taken as it is (its sha256
#             is compared with IMAGE_SHA256 below either way)
#   boot      src/p2-guests/run.sh --machine mac99, an overlay on it, boot-args -v. PowerDarwin's scripts/boot-qemu gives
#             the same machine, screen, network card and disk; beyond run.sh it only sets boot-args. -icount shift=auto takes
#             the guest's timebase from its instruction count: QEMU's clock on macOS can step back, which xnu takes for a
#             lock held too long ("Lock timeout" panic)
#   first     the console asks for root's password twice (PowerDarwin README.md line 79; only its first 8 characters
#             count, it says), makes the ssh host keys and turns ssh on; the public key is then put into /var/root/.ssh over
#             ssh with the password, the login with the key tried, and the guest shut down from inside
#   file      the overlay and the image become one qcow2 file, read-only, when the guest ended by its own power-off and its
#             volume's header says it was unmounted; its sha256 is printed
# The key and the password are made when missing, beside each other in work/p2-guests/ssh/: powerdarwin_rsa(.pub),
# powerdarwin.password. powerdarwin.config, written there by each run, has the options this Mac's ssh needs for the guest:
#   ssh -F work/p2-guests/ssh/powerdarwin.config -p <port> powerdarwin [command]      (the port: the record's machine.txt)
# The record is runs/P2/powerdarwin-setup/<UTC time>/. An image that is there already is not made again: move it away first.
# Needs: what run.sh and src/p2-guests/screentext.py need. About 5 minutes.
# Exits 0 when the image is made; 1 when a step fails, whose record tells where; 2 on a usage error.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
release=/Volumes/osport/resources/os/src/macosx/PowerDarwin-releases/9L30-1
raw=$main/work/p2-powerdarwin/PowerDarwin-9L30-1.img
IMAGE_SHA256=678c5409d7bdf892696d52849fcc33fdace9a76cad53de9774c680cda3a53a5c
images=$main/work/p2-guests
ssh=$images/ssh
out=$images/powerdarwin-9L30-1.qcow2
qemu_img=$main/work/p16-qemu/$(uname -m)/install/bin/qemu-img

die() { echo "powerdarwin: $*" >&2; exit 1; }
sha256() { openssl dgst -sha256 -r "$1" | cut -d' ' -f1; }
[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
[ ! -e "$out" ] || die "$out is there already"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p2-powerdarwin.XXXXXX")
runner= part= new= disk=
# run.sh ends its guest and finishes its record on SIGTERM
cleanup() { [ -z "$runner" ] || { kill "$runner" 2>/dev/null; wait "$runner"; } || true; rm -rf "$tmp"; rm -f $part $new $disk; }
trap cleanup EXIT
trap 'exit 1' INT TERM

if [ ! -e "$raw" ]; then
  (cd "$release" && grep ' PowerDarwin-9L30-1\.img\.gz$' SHA256SUMS | shasum -a 256 -c -) || die "$release does not match its SHA256SUMS"
  mkdir -p "$(dirname "$raw")"
  part=$(dirname "$raw")/.PowerDarwin-9L30-1.img.unpacking-$$
  gunzip -c "$release/PowerDarwin-9L30-1.img.gz" > "$part"
  chmod 444 "$part"
  mv -n "$part" "$raw"
  rm -f "$part"
fi
[ "$(sha256 "$raw")" = "$IMAGE_SHA256" ] || die "$raw is not the release's image, whose sha256 is $IMAGE_SHA256"

mkdir -p "$ssh"
chmod 700 "$ssh"
[ -f "$ssh/powerdarwin_rsa" ] || ssh-keygen -q -t rsa -b 2048 -N '' -C powerdarwin-guest -f "$ssh/powerdarwin_rsa"
[ -f "$ssh/powerdarwin.password" ] || (umask 077; python3 -I -c 'import secrets, string
print("".join(secrets.choice(string.ascii_lowercase + string.digits) for _ in range(8)))' > "$ssh/powerdarwin.password")
cat > "$ssh/powerdarwin.config" <<END
Host powerdarwin
  HostName 127.0.0.1
  User root
  IdentityFile $ssh/powerdarwin_rsa
  IdentitiesOnly yes
  BatchMode yes
  ConnectTimeout 60
  HostKeyAlgorithms +ssh-rsa
  PubkeyAcceptedAlgorithms +ssh-rsa
  KexAlgorithms diffie-hellman-group14-sha1
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
END

"$here/run.sh" --machine mac99 --secs 86400 --keep --disk "$raw" powerdarwin-setup -- \
  -icount shift=auto -prom-env boot-args=-v > "$tmp/out" &
runner=$!
until rec=$(sed -n 's/^record: //p' "$tmp/out") && [ -n "$rec" ] && grep -qs 'steps finished' "$rec/logs/run.trace.txt"; do
  kill -0 $runner 2>/dev/null || die "the guest did not start"
  sleep 1
done
echo "record: $rec"
disk=$(sed -n 's/.* overlay //p' "$rec/disks.txt")
port=$(sed -n 's/^ssh 127\.0\.0\.1://p' "$rec/machine.txt")
con() { python3 -I "$here/console.py" "$rec" "$@"; }

con wait '^New password for root:' > /dev/null
con type < "$ssh/powerdarwin.password"
con wait '^The same again:' > /dev/null
con type < "$ssh/powerdarwin.password"
con wait "^Root's password is set\.$|^The two differ" > "$tmp/screen"
! grep -q '^The two differ' "$tmp/screen" || die "the password did not reach the guest whole: run this again"
con wait '^login:' > "$rec/screen.txt"
grep -q '^SSH is on' "$rec/screen.txt" || die "the first boot did not turn ssh on: $rec/screen.txt"
con shot "$rec/screens/run_login.png"

cat > "$tmp/askpass" <<END
#!/bin/sh
cat '$ssh/powerdarwin.password'
END
chmod 700 "$tmp/askpass"
SSH_ASKPASS=$tmp/askpass SSH_ASKPASS_REQUIRE=force ssh -F "$ssh/powerdarwin.config" -p "$port" \
  -o BatchMode=no -o PubkeyAuthentication=no -o NumberOfPasswordPrompts=1 powerdarwin \
  'umask 077; mkdir -p .ssh && cat > .ssh/authorized_keys && sync' < "$ssh/powerdarwin_rsa.pub" \
  || die "no login with root's password"
key() { ssh -F "$ssh/powerdarwin.config" -p "$port" powerdarwin "$@"; }
key 'uname -v' < /dev/null > "$rec/uname.txt" || die "no login with the key"
cat "$rec/uname.txt"
key 'shutdown -h now' < /dev/null > /dev/null || true  # ssh may be cut off by it

rc=0
wait $runner || rc=$?
runner=
[ $rc -eq 0 ] && grep -q '\] qemu exited by itself, rc=0$' "$rec/trace.txt" || die "the guest did not end by itself: $rec"

new=$images/.powerdarwin-9L30-1.qcow2.making-$$
"$qemu_img" convert -O qcow2 "$disk" "$new"
"$qemu_img" check -q "$new" || die "qemu-img check of $new fails"
# The HFS+ volume of the Apple partition map (blocks of 512 bytes: "PM", first block at 8, type at 48) and, 1024 bytes into
# it, its header: "H+", the attributes at 4, of which kHFSVolumeUnmountedBit (8) is to be set, kHFSBootVolumeInconsistentBit (11)
# and kHFSVolumeInconsistentBit (14) not (xnu-1228.15.4 bsd/hfs/hfs_format.h lines 560, 563, 566)
# qemu-img 11.1.4's dd counts the skipped blocks in count
block() { "$qemu_img" dd -f qcow2 -O raw bs=512 skip="$1" count=$(($1 + $2)) if="$new" of="$tmp/block" && cat "$tmp/block"; }
block 1 63 > "$tmp/map"
first=$(python3 -I - "$tmp/map" <<'END'
import struct, sys
m = open(sys.argv[1], "rb").read()
for i in range(0, len(m), 512):
    if m[i:i + 2] == b"PM" and m[i + 48:i + 80].rstrip(b"\0") == b"Apple_HFS":
        print(struct.unpack(">I", m[i + 8:i + 12])[0])
END
)
[[ $first =~ ^[0-9]+$ ]] || die "no single HFS+ partition in $new"
block $((first + 2)) 1 > "$tmp/header"
python3 -I - "$tmp/header" <<'END' || die "the guest's volume was not unmounted cleanly"
import struct, sys
sig, _, attributes = struct.unpack(">2sHI", open(sys.argv[1], "rb").read(8))
sys.exit(not (sig == b"H+" and attributes & 1 << 8 and not attributes & (1 << 11 | 1 << 14)))
END
chmod 444 "$new"
mv -n "$new" "$out"
[ ! -e "$new" ] || die "$out has appeared meanwhile"
echo "$out sha256 $(sha256 "$out")"
