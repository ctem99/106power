#!/bin/bash
# P15 step 4: the desktop of the new install in /mnt/gentoo (03-kernel.sh done), carried from the earlier tries'
# sources/s822-2026-12-16/gentoo/03-desktop.sh: X on the R7 430 by the radeon driver (BusID PCI:1@4:0:0), xdm, IceWM and
# their packages, and the OpenRC services; its grub lines are left out (03-kernel.sh writes /etc/default/grub). The Gentoo
# profile becomes default/linux/ppc64/23.0/desktop, the profile of the earlier install (sources/s822-2026-12-16/the project's records
# line 6), and @world is updated for it. Mesa 26.1.8 with radeonsi and the seven big-endian patches of patches/mesa/
# (sources/s822-2026-12-16/mesa-be-patches) is installed as the earlier install did (that the project's records, line 20):
# /etc/portage/profile/use.mask with -video_cards_radeonsi and -video_cards_amdgpu, VIDEO_CARDS="radeon radeonsi" in
# make.conf, /etc/portage/package.use/mesa-radeonsi, the patches in /etc/portage/patches/media-libs/mesa-26.1.8/, Mesa held
# at 26.1.8 by /etc/portage/package.mask/mesa; the build log is checked for each patch applied. Then QEMU
# (app-emulation/qemu, keyworded ~ppc64 only) with the ppc and ppc64 system emulators. No file written carries a "#" line
#. At the end the logs of runs/P15/ are copied to /home/user/106power/runs/P15/ of the new system.
# Usage: 04-desktop.sh (no arguments), as root on the install ISO's live system. Modes for the tests and for itself:
#   --write-portage <root>        writes the Portage files of the step under <root> (the run uses /mnt/gentoo)
#   --check-mesa-log <log>        checks an emerge log of Mesa for each patch applied
#   --print-patches               the Mesa patch names, in the order Portage applies them
#   --chroot-build <staging folder>, --services   run by 04-desktop.sh inside /mnt/gentoo, not by hand
# Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

T=/mnt/gentoo
work=/home/user/106power
profile=default/linux/ppc64/23.0/desktop
mesa_atom='=media-libs/mesa-26.1.8*'
mesa_mask='>=media-libs/mesa-26.1.9'
mesa_lib=/usr/lib64/libgallium-26.1.8.so
mesa_patch_dir=etc/portage/patches/media-libs/mesa-26.1.8
mesa_patches=(
  0001-radeonsi-upload-aco-shaders-little-endian.patch
  0002-radeonsi-upload-vertex-descriptors-little-endian.patch
  0003-radeonsi-be-colour-and-vertex-fetch.patch
  0004-radeonsi-be-index-swap-and-uniforms.patch
  0005-radeonsi-be-16bit-vertex-shader-fetch.patch
  0006-dri-be-byte-ordered-window-formats.patch
  0007-radeonsi-be-disable-vertex-state.patch
)
packages=(
  x11-base/xorg-server x11-drivers/xf86-video-ati x11-apps/xdm
  x11-wm/icewm x11-misc/xfe x11-terms/xterm x11-apps/mesa-progs
  x11-apps/xrandr sys-apps/dbus sys-auth/elogind app-emulation/qemu
)
services='dbus:default elogind:boot sshd:default dhcpcd:default display-manager:default'

usage() {
  echo "usage: $0 | --write-portage <root> | --check-mesa-log <log> | --print-patches" >&2
  exit 2
}

nocomment() { grep -v -E '^[[:space:]]*(#|$)' "$@" || true; }

refuse_inner() {
  echo "REFUSED: $*"
  exit 3
}

sha256_of() {
  if command -v sha256sum >/dev/null; then
    sha256sum < "$1" | cut -d' ' -f1
  else
    shasum -a 256 < "$1" | cut -d' ' -f1
  fi
}

write_portage() {
  local root=$1 src=$here/patches/mesa conf old n p f d dir
  conf=$root/etc/portage/make.conf
  [ -r "$conf" ] || p15_refuse "cannot read $conf (02-base.sh writes it)"
  for d in package.use package.mask package.accept_keywords profile; do
    if [ -e "$root/etc/portage/$d" ] && [ ! -d "$root/etc/portage/$d" ]; then
      p15_refuse "$root/etc/portage/$d is a file, not a directory: the step adds files of its own to it"
    fi
  done
  for p in "${mesa_patches[@]}"; do
    [ -s "$src/$p" ] || p15_refuse "no $src/$p"
  done

  if ! old=$(cat -- "$conf"); then
    echo "cannot read $conf"
    return 1
  fi
  n=$(printf '%s\n' "$old" | grep -c '^VIDEO_CARDS=' || true)
  [ "$n" -eq 1 ] || p15_refuse "$conf has $n VIDEO_CARDS lines, not 1"
  printf '%s\n' "$old" | sed 's/^VIDEO_CARDS=.*$/VIDEO_CARDS="radeon radeonsi"/' | p15_write "$conf"

  f=$root/etc/portage/profile/use.mask
  if [ -e "$f" ]; then
    { nocomment "$f" | grep -vx -e '-video_cards_radeonsi' -e '-video_cards_amdgpu' || true
      printf '%s\n' -video_cards_radeonsi -video_cards_amdgpu; } | p15_write "$f"
  else
    printf '%s\n' -video_cards_radeonsi -video_cards_amdgpu | p15_write "$f"
  fi

  p15_write "$root/etc/portage/package.use/mesa-radeonsi" <<'EOF'
media-libs/mesa video_cards_radeonsi
x11-libs/libdrm video_cards_amdgpu
EOF
  printf '%s\n' "$mesa_mask" | p15_write "$root/etc/portage/package.mask/mesa"
  p15_write "$root/etc/portage/package.accept_keywords/qemu" <<'EOF'
app-emulation/qemu ~ppc64
EOF
  p15_write "$root/etc/portage/package.use/qemu" <<'EOF'
app-emulation/qemu QEMU_SOFTMMU_TARGETS: -* ppc ppc64
EOF

  dir=$root/$mesa_patch_dir
  if [ -d "$dir" ]; then
    for f in "$dir"/*; do
      [ -e "$f" ] || continue
      case " ${mesa_patches[*]} " in
        *" ${f##*/} "*) ;;
        *) p15_refuse "$dir holds ${f##*/}, not one of the seven Mesa patches; Portage would apply it too" ;;
      esac
    done
  fi
  mkdir -p "$dir"
  for p in "${mesa_patches[@]}"; do
    if [ -e "$dir/$p" ]; then echo "-- former $dir/$p: sha256 $(sha256_of "$dir/$p")"; fi
    cp -- "$src/$p" "$dir/$p"
    chmod 644 "$dir/$p"
    cmp -s "$src/$p" "$dir/$p" || { echo "the copy of $p differs"; return 1; }
    echo "-- written $dir/$p: sha256 $(sha256_of "$dir/$p")"
  done
}

mesa_log_check() {
  local log=$1 p bad=0
  [ -r "$log" ] || { echo "cannot read $log"; return 1; }
  if grep -qF 'Applying user patches from' "$log"; then
    echo "ok user patches applied by Portage"
  else
    echo "MISSING the line \"Applying user patches from\" in $log"
    bad=1
  fi
  for p in "${mesa_patches[@]}"; do
    if grep -qF "Applying $p" "$log"; then
      echo "ok applied $p"
    else
      echo "MISSING applied $p"
      bad=1
    fi
  done
  return "$bad"
}

in_chroot() {
  [ "${P15_IN_CHROOT:-}" = 1 ] || refuse_inner "$1 is run by 04-desktop.sh inside $T"
  set +u
  # shellcheck disable=SC1091
  . /etc/profile
  set -u
}

chroot_build() {
  local stage=$1 best b
  in_chroot --chroot-build
  echo "profile before: $(readlink /etc/portage/make.profile)"
  eselect profile set "$profile"
  case $(readlink /etc/portage/make.profile) in
    */"$profile") echo "profile now: $profile" ;;
    *) echo "eselect did not set $profile"; exit 1 ;;
  esac

  echo "== Mesa"
  NOCOLOR=true emerge --oneshot --quiet-build=n "$mesa_atom" 2>&1 | tee "$stage/mesa-emerge.log"
  mesa_log_check "$stage/mesa-emerge.log" || { echo "the Mesa build did not apply every patch"; exit 1; }
  best=$(portageq best_version / media-libs/mesa)
  [[ $best == media-libs/mesa-26.1.8* ]] || { echo "installed Mesa is ${best:-none}, not 26.1.8"; exit 1; }
  grep -qw video_cards_radeonsi "/var/db/pkg/$best/USE" || { echo "$best was built without video_cards_radeonsi"; exit 1; }
  grep -qa radeonsi "$mesa_lib" || { echo "$mesa_lib holds no radeonsi driver"; exit 1; }
  echo "Mesa: $best, USE $(cat "/var/db/pkg/$best/USE")"

  echo "== @world for the profile $profile"
  emerge --quiet-build=y --update --deep --newuse @world
  echo "== desktop and QEMU"
  emerge --quiet-build=y --noreplace "${packages[@]}"
  best=$(portageq best_version / media-libs/mesa)
  [[ $best == media-libs/mesa-26.1.8* ]] || { echo "Mesa is now ${best:-none}, not 26.1.8"; exit 1; }
  for b in qemu-system-ppc qemu-system-ppc64; do
    command -v "$b" >/dev/null || { echo "no $b"; exit 1; }
    "$b" --version | head -n 1
  done
  echo "QEMU: $(portageq best_version / app-emulation/qemu)"
}

services_on() {
  local s name level
  in_chroot --services
  env-update
  for s in $services; do
    name=${s%%:*}
    level=${s#*:}
    [ -x "/etc/init.d/$name" ] || { echo "no /etc/init.d/$name"; exit 1; }
    if [ -e "/etc/runlevels/$level/$name" ]; then
      echo "$name already in runlevel $level"
    else
      rc-update add "$name" "$level"
    fi
    [ -e "/etc/runlevels/$level/$name" ] || { echo "$name is not in runlevel $level"; exit 1; }
  done
  rc-update show boot default
}

main() {
  local stage dm
  [ $# -eq 0 ] || usage
  p15_start 04-desktop
  [ "$(id -u)" -eq 0 ] || p15_refuse "run as root"
  mountpoint -q "$T" || p15_refuse "$T is not mounted (00-disk.sh mounts it)"
  [ -x "$T/usr/bin/emerge" ] || p15_refuse "no stage3 in $T (01-stage3.sh unpacks it)"
  [ -x "$T/usr/bin/git" ] || p15_refuse "no git in $T: 02-base.sh has not finished"
  compgen -G "$T/boot/*-s822-64k" >/dev/null || p15_refuse "no 64 KB kernel in $T/boot: 03-kernel.sh has not finished"
  [ -e "$T/usr/src/linux" ] || p15_refuse "no $T/usr/src/linux: 03-kernel.sh has not finished"

  write_portage "$T"

  mountpoint -q "$T/proc" || mount --types proc /proc "$T/proc"
  mountpoint -q "$T/sys" || { mount --rbind /sys "$T/sys" && mount --make-rslave "$T/sys"; }
  mountpoint -q "$T/dev" || { mount --rbind /dev "$T/dev" && mount --make-rslave "$T/dev"; }
  mountpoint -q "$T/run" || { mount --bind /run "$T/run" && mount --make-slave "$T/run"; }

  stage=/var/tmp/p15-desktop.$(date -u +%Y%m%dT%H%M%SZ)
  mkdir -p "$T$stage"
  cp -- "$here/04-desktop.sh" "$here/lib.sh" "$T$stage/"
  echo "staged in $T$stage"
  P15_IN_CHROOT=1 chroot "$T" /bin/bash "$stage/04-desktop.sh" --chroot-build "$stage"

  p15_write "$T/etc/X11/xorg.conf.d/20-r7-430.conf" <<'EOF'
Section "Device"
    Identifier "R7-430"
    Driver     "radeon"
    BusID      "PCI:1@4:0:0"
EndSection

Section "ServerFlags"
    Option "AutoAddGPU" "false"
EndSection
EOF
  p15_write "$T/etc/env.d/90xsession" <<'EOF'
XSESSION="icewm-session"
EOF
  dm=$T/etc/conf.d/display-manager
  [ -r "$dm" ] || p15_refuse "no $dm (gui-libs/display-manager-init installs it)"
  { nocomment "$dm" | grep -v '^DISPLAYMANAGER=' || true; echo 'DISPLAYMANAGER="xdm"'; } | p15_write "$dm"
  P15_IN_CHROOT=1 chroot "$T" /bin/bash "$stage/04-desktop.sh" --services

  if [ -d "$T$work" ]; then
    mkdir -p "$T$work/runs/P15"
    cp -p -- "$p15_runs"/*.log "$T$work/runs/P15/"
    cp -p -- "$T$stage/mesa-emerge.log" "$T$work/runs/P15/04-desktop-mesa-emerge.$(date -u +%Y%m%dT%H%M%SZ).log"
    chroot "$T" chown -R user:user "$work/runs"
    echo "logs copied to $T$work/runs/P15/"
  else
    echo "no $T$work (02-base.sh makes it): logs stay in $p15_runs"
  fi
  p15_done
  if [ -d "$T$work/runs/P15" ]; then cp -p -- "$p15_log" "$T$work/runs/P15/"; fi
}

case ${1:-} in
  --write-portage)
    [ $# -eq 2 ] || usage
    p15_start 04-desktop-portage
    write_portage "$2"
    p15_done
    ;;
  --check-mesa-log) [ $# -eq 2 ] || usage; mesa_log_check "$2" ;;
  --print-patches) [ $# -eq 1 ] || usage; printf '%s\n' "${mesa_patches[@]}" ;;
  --chroot-build) [ $# -eq 2 ] || usage; chroot_build "$2" ;;
  --services) [ $# -eq 1 ] || usage; services_on ;;
  *) main "$@" ;;
esac
