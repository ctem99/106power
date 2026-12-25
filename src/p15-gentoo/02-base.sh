#!/bin/bash
# P15 step 2: the base settings of the new install in /mnt/gentoo (unpacked by 01-stage3.sh), carried from the machine's
# earlier Gentoo install: make.conf, the Gentoo repository configuration, DNS, timezone, locales, hostname, fstab by
# LABEL, a login on the hvc0 console whose prompt names the machine's address, root's SSH keys and the chroot mounts.
# Adds the user `user` in group kvm and clones the work directory /home/user/106power from a git bundle of this
# repository brought with the scripts (made on this Mac with `git bundle create 106power.bundle --all`), installing git in
# the new system first (the stage3 has none). Every configuration file written carries no "#" line: where the stage3's
# file is kept in part, its comment lines are left out. At the end the logs of runs/P15/ are copied to
# /home/user/106power/runs/P15/ of the new system.
# Usage: 02-base.sh (no arguments). P15_BUNDLE=<file> names the bundle (default: 106power.bundle in the folder above
# src/); P15_AUTHORIZED_KEYS=<file> the SSH keys for root (default: the live system's /root/.ssh/authorized_keys).
# Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

T=/mnt/gentoo
bundle=${P15_BUNDLE:-$p15_root/106power.bundle}
keys=${P15_AUTHORIZED_KEYS:-/root/.ssh/authorized_keys}
work=/home/user/106power

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
p15_start 02-base
[ "$(id -u)" -eq 0 ] || p15_refuse "run as root"
mountpoint -q "$T" || p15_refuse "$T is not mounted (00-disk.sh mounts it)"
[ -x "$T/usr/bin/emerge" ] || p15_refuse "no stage3 in $T (01-stage3.sh unpacks it)"
[ -s "$keys" ] || p15_refuse "no SSH keys for root in $keys"
[ -s "$bundle" ] || p15_refuse "no git bundle at $bundle"
nocomment() { grep -v -E '^[[:space:]]*(#|$)' "$@" || true; }

p15_write "$T/etc/portage/make.conf" <<'EOF'
COMMON_FLAGS="-O2 -pipe -mcpu=power8 -mtune=power8"
CFLAGS="${COMMON_FLAGS}"
CXXFLAGS="${COMMON_FLAGS}"
FCFLAGS="${COMMON_FLAGS}"
FFLAGS="${COMMON_FLAGS}"

MAKEOPTS="-j160 -l160"
EMERGE_DEFAULT_OPTS="--jobs=6 --load-average=150 --with-bdeps=y"
FEATURES="parallel-fetch"

USE="X -wayland -systemd -gnome -kde -qt5 -qt6"
VIDEO_CARDS="radeon"
INPUT_DEVICES="libinput"
GRUB_PLATFORMS="ieee1275"
ACCEPT_LICENSE="-* @FREE @BINARY-REDISTRIBUTABLE"

LC_MESSAGES=C.utf8
EOF

nocomment "$T/usr/share/portage/config/repos.conf" | p15_write "$T/etc/portage/repos.conf/gentoo.conf"
nocomment "$(readlink -f /etc/resolv.conf)" | p15_write "$T/etc/resolv.conf"

p15_write "$T/etc/timezone" <<'EOF'
Europe/Istanbul
EOF
[ -e "$T/usr/share/zoneinfo/Europe/Istanbul" ] || { echo "no zoneinfo for Europe/Istanbul"; exit 1; }
echo "-- former $T/etc/localtime: $(readlink "$T/etc/localtime" || echo 'not a link')"
ln -sfn ../usr/share/zoneinfo/Europe/Istanbul "$T/etc/localtime"
echo "-- $T/etc/localtime -> $(readlink "$T/etc/localtime")"

p15_write "$T/etc/locale.gen" <<'EOF'
en_US.UTF-8 UTF-8
tr_TR.UTF-8 UTF-8
EOF

p15_write "$T/etc/conf.d/hostname" <<'EOF'
hostname="s822"
EOF

p15_write "$T/etc/fstab" <<'EOF'
LABEL=boot    /boot  ext4  noatime  0 2
LABEL=swap    none   swap  sw       0 0
LABEL=gentoo  /      ext4  noatime  0 1
EOF

{ nocomment "$T/etc/inittab" | grep -v '^hvc0:' || true; echo 'hvc0:12345:respawn:/sbin/agetty -L 115200 hvc0 vt100'; } \
  | p15_write "$T/etc/inittab"
if [ -e "$T/etc/securetty" ]; then
  { nocomment "$T/etc/securetty" | grep -vx hvc0 || true; echo hvc0; } | p15_write "$T/etc/securetty"
else
  echo hvc0 | p15_write "$T/etc/securetty"
fi

# the login prompt names the address on the network the machine was installed over, which drive.sh reads there
net=$(ip -4 route show default | awk '{for (i = 1; i < NF; i++) if ($i == "dev") {print $(i + 1); exit}}')
p15_write "$T/etc/issue" <<EOF

This is \\n (\\s \\m \\r) \\t${net:+, address \\4{$net\}}

EOF

install -d -m 700 "$T/root/.ssh"
if [ -e "$T/root/.ssh/authorized_keys" ]; then
  { nocomment "$T/root/.ssh/authorized_keys"; nocomment "$keys"; } | awk '!seen[$0]++' | p15_write "$T/root/.ssh/authorized_keys"
else
  nocomment "$keys" | awk '!seen[$0]++' | p15_write "$T/root/.ssh/authorized_keys"
fi
chmod 600 "$T/root/.ssh/authorized_keys"

mountpoint -q "$T/proc" || mount --types proc /proc "$T/proc"
mountpoint -q "$T/sys" || { mount --rbind /sys "$T/sys" && mount --make-rslave "$T/sys"; }
mountpoint -q "$T/dev" || { mount --rbind /dev "$T/dev" && mount --make-rslave "$T/dev"; }
mountpoint -q "$T/run" || { mount --bind /run "$T/run" && mount --make-slave "$T/run"; }
findmnt -R "$T"

chroot "$T" /bin/bash -c '
set -e
. /etc/profile
locale-gen
getent group kvm
id user >/dev/null 2>&1 || useradd -m -s /bin/bash user
usermod -aG kvm user
id user
emerge-webrsync
emerge --noreplace --quiet-build=y dev-vcs/git
git --version
'

if [ -e "$T/home/user/106power.bundle" ]; then
  echo "-- former bundle: $(sha256sum "$T/home/user/106power.bundle")"
fi
cp -- "$bundle" "$T/home/user/106power.bundle"
echo "-- bundle: $(sha256sum "$T/home/user/106power.bundle")"
chroot "$T" /bin/bash -c '
set -e
. /etc/profile
as_user() { runuser -u user -- env HOME=/home/user "$@"; }
cd /home/user
chown user:user 106power.bundle
[ ! -e '"$work"' ] || chown -R user:user '"$work"'
as_user git bundle list-heads 106power.bundle
if [ -d '"$work"'/.git ]; then
  as_user git -C '"$work"' pull --ff-only
else
  as_user git clone 106power.bundle '"$work"'
fi
as_user git -C '"$work"' log -1 --format="%H %s"
'
mkdir -p "$T$work/runs/P15"
cp -p -- "$p15_runs"/*.log "$T$work/runs/P15/"
chroot "$T" chown -R user:user "$work/runs"
echo "logs copied to $T$work/runs/P15/"
p15_done
cp -p -- "$p15_log" "$T$work/runs/P15/"
