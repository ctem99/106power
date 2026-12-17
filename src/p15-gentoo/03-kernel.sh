#!/bin/bash
# P15 step 3: the host kernel of the new install in /mnt/gentoo (02-base.sh done), carried from the earlier tries'
# sources/s822-2026-12-16/gentoo/02-kernel.sh: its Portage settings (package.accept_keywords, package.use, the
# linux-firmware savedconfig of the radeon files) and its packages; gentoo-sources configured from the install ISO's ppc64
# kernel configuration (kernel/ppc64-config here, the ISO's boot/ppc64-config) with 02-kernel.sh's scripts/config options,
# KVM-PR as a module and VFIO for PCI with the sPAPR TCE IOMMU; the book3s.c fix (patches/, sources/s822-2026-12-16/the project's records
# line 26) applied in the source with patch -p1, unless the source already carries it or Linux's own fix of the same
# fault (commit 3aa91029deda, find_first_bit in place of __ffs), which then stays as it is. Built twice out of the source tree, 64 KB pages (LOCALVERSION -s822-64k)
# and 4 KB pages (-s822-4k), each installed with make modules_install and make install. Then /etc/default/grub with no "#"
# line and grub.cfg by grub-mkconfig: console=hvc0 video=offb:off rootwait, root=PARTUUID=
# (line 20), the 64 KB kernel the first entry and the default (lines 22, 26), checked in the grub.cfg written. At the end
# the logs of runs/P15/ are copied to /home/user/106power/runs/P15/ of the new system, as 02-base.sh does.
# Usage: 03-kernel.sh (no arguments), as root on the install ISO's live system. Modes for the tests and for itself:
#   --print-config 64k|4k                       the scripts/config arguments, one per line
#   --print-want 64k|4k                         the .config lines the build needs, SYMBOL=value (n: not set)
#   --check-config <.config> 64k|4k             checks a .config against --print-want
#   --check-grub-cfg <grub.cfg> <PARTUUID> <release 64k> <release 4k>   checks a grub.cfg as the run does
#   --fix-book3s <source tree> <patch>          the book3s.c step alone (tests)
#   --chroot-build <staging folder>             run by 03-kernel.sh inside /mnt/gentoo, not by hand
# Exit: 0 done, 1 failed, 2 usage, 3 refused.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

T=/mnt/gentoo
work=/home/user/106power
patch_name=0001-kvm-ppc-book3s-no-phantom-reset-on-empty-pending.patch
base_config=kernel/ppc64-config
base_config_sha256=fe921cc002e2a6a9b05e5b84863027bfdc6d4aeb0ec29144f21c9d62f76d08e1
fixed_line='priority = *pending ? __ffs(*pending) : BOOK3S_IRQPRIO_MAX;'
upstream_line='priority = find_first_bit(pending, BITS_PER_BYTE * sizeof(*pending));'
cmdline='console=hvc0 video=offb:off rootwait'
sizes='64k 4k'

usage() {
  echo "usage: $0 | --print-config 64k|4k | --print-want 64k|4k | --check-config <.config> 64k|4k |" \
    "--check-grub-cfg <grub.cfg> <PARTUUID> <release 64k> <release 4k>" >&2
  exit 2
}

size_ok() { case ${1:-} in 64k|4k) return 0 ;; *) return 1 ;; esac; }

kconfig_args() {
  printf '%s\n' \
    --enable SCSI_IPR --enable BLK_DEV_SD --enable EXT4_FS \
    --module DRM_RADEON --disable DRM_AMDGPU_SI \
    --enable HVC_OPAL --enable PPC_POWERNV \
    --enable IKCONFIG --enable IKCONFIG_PROC \
    --enable VIRTUALIZATION --module KVM_BOOK3S_64 --module KVM_BOOK3S_64_PR \
    --enable IOMMU_SUPPORT --enable SPAPR_TCE_IOMMU --module VFIO --module VFIO_PCI
  case $1 in
    64k) printf '%s\n' --disable PPC_4K_PAGES --enable PPC_64K_PAGES ;;
    4k) printf '%s\n' --disable PPC_64K_PAGES --enable PPC_4K_PAGES ;;
  esac
  printf '%s\n' --set-str LOCALVERSION "-s822-$1"
}

kconfig_want() {
  printf '%s\n' \
    SCSI_IPR=y BLK_DEV_SD=y EXT4_FS=y \
    DRM_RADEON=m DRM_AMDGPU_SI=n \
    HVC_OPAL=y PPC_POWERNV=y CPU_BIG_ENDIAN=y \
    IKCONFIG=y IKCONFIG_PROC=y \
    VIRTUALIZATION=y KVM_BOOK3S_64=m KVM_BOOK3S_64_PR=m \
    IOMMU_SUPPORT=y SPAPR_TCE_IOMMU=y VFIO=m VFIO_GROUP=y VFIO_CONTAINER=y VFIO_IOMMU_SPAPR_TCE=m VFIO_PCI=m
  case $1 in
    64k) printf '%s\n' PPC_64K_PAGES=y PPC_4K_PAGES=n ;;
    4k) printf '%s\n' PPC_4K_PAGES=y PPC_64K_PAGES=n ;;
  esac
  printf '%s\n' "LOCALVERSION=\"-s822-$1\""
}

kconfig_check() {
  local file=$1 size=$2 w sym val bad=0
  [ -r "$file" ] || { echo "cannot read $file"; return 1; }
  while IFS= read -r w; do
    sym=${w%%=*}
    val=${w#*=}
    if [ "$val" = n ]; then
      if grep -q "^CONFIG_$sym=" "$file"; then
        echo "MISSING $w: $(grep "^CONFIG_$sym=" "$file")"
        bad=1
      else
        echo "ok $w"
      fi
    elif grep -qxF "CONFIG_$sym=$val" "$file"; then
      echo "ok $w"
    else
      echo "MISSING $w: $(grep -E "^(# )?CONFIG_${sym}[= ]" "$file" || echo 'no line')"
      bad=1
    fi
  done < <(kconfig_want "$size")
  return "$bad"
}

lower_partuuid() {
  local w out=
  for w in $1; do
    case $w in
      root=PARTUUID=*) w=root=PARTUUID=$(printf '%s' "${w#root=PARTUUID=}" | tr 'A-F' 'a-f') ;;
    esac
    out="$out $w"
  done
  printf '%s\n' "${out# }"
}

grub_cfg_check() {
  local cfg=$1 partuuid=$2 r64=$3 r4=$4 lines first rel line found word bad=0
  [ -r "$cfg" ] || { echo "cannot read $cfg"; return 1; }
  partuuid=$(printf '%s' "$partuuid" | tr 'A-F' 'a-f')
  lines=$(grep -E '^[[:space:]]*linux[[:space:]]' "$cfg" || true)
  echo "-- linux lines of $cfg:"
  printf '%s\n' "$lines"
  if grep -qE '^[[:space:]]*set default="0"$' "$cfg"; then
    echo "ok default entry 0"
  else
    echo "FAIL no set default=\"0\" in $cfg"
    bad=1
  fi
  first=$(printf '%s\n' "$lines" | head -n 1 | awk '{print $2}')
  if [ -n "$first" ] && [[ $first == *-"$r64" ]]; then
    echo "ok first entry $first (64 KB pages)"
  else
    echo "FAIL first entry is ${first:-none}, not the kernel $r64"
    bad=1
  fi
  for rel in "$r64" "$r4"; do
    found=
    while IFS= read -r line; do
      [ -n "$line" ] || continue
      # shellcheck disable=SC2086
      set -- $line
      [[ ${2:-} == *-"$rel" ]] || continue
      found=1
      for word in "root=PARTUUID=$partuuid" $cmdline; do
        case " $(lower_partuuid "$line") " in
          *" $word "*) ;;
          *) echo "FAIL the entry of $rel lacks $word"; bad=1 ;;
        esac
      done
    done <<< "$lines"
    if [ -n "$found" ]; then echo "ok entry for $rel"; else echo "FAIL no entry for $rel"; bad=1; fi
  done
  return "$bad"
}

book3s_fix() {
  local tree=$1 patchfile=$2 f
  f=$tree/arch/powerpc/kvm/book3s.c
  [ -r "$f" ] || { echo "cannot read $f"; return 1; }
  [ -r "$patchfile" ] || { echo "cannot read $patchfile"; return 1; }
  if grep -qF "$fixed_line" "$f"; then
    echo "book3s.c fix already applied in $tree"
  elif grep -qF "$upstream_line" "$f"; then
    echo "book3s.c in $tree carries Linux's own fix (commit 3aa91029deda), the patch is not applied"
  elif (cd "$tree" && patch -p1 -f --dry-run < "$patchfile"); then
    (cd "$tree" && patch -p1 -f < "$patchfile")
    echo "book3s.c fix applied in $tree"
  else
    echo "the book3s.c fix does not apply to $tree"
    return 1
  fi
  grep -nF -e "$fixed_line" -e "$upstream_line" "$f" || { echo "$f lacks the fix"; return 1; }
}

refuse_inner() {
  echo "REFUSED: $*"
  exit 3
}

chroot_build() {
  local stage=$1 n src size O rel args
  [ "${P15_IN_CHROOT:-}" = 1 ] || refuse_inner "--chroot-build is run by 03-kernel.sh inside $T"
  set +u
  # shellcheck disable=SC1091
  . /etc/profile
  set -u
  USE="-truetype" emerge --quiet-build=y --oneshot dev-python/pillow
  emerge --quiet-build=y --noreplace sys-kernel/gentoo-sources sys-kernel/linux-firmware sys-kernel/installkernel \
    sys-boot/grub sys-apps/pciutils net-misc/dhcpcd
  eselect kernel list
  if [ ! -e /usr/src/linux ]; then
    n=$(eselect kernel list | grep -cE '^[[:space:]]*\[[0-9]+\]' || true)
    [ "$n" -eq 1 ] || refuse_inner "$n kernel sources in /usr/src: choose one with eselect kernel set, then run 03-kernel.sh again"
    eselect kernel set 1
  fi
  src=$(readlink -f /usr/src/linux)
  echo "kernel source: $src"
  book3s_fix "$src" "$stage/patches/$patch_name" || exit 1
  cd "$src"

  for size in $sizes; do
    O=/usr/src/s822-$size
    echo "== kernel with $size pages in $O"
    mkdir -p "$O"
    if [ -e "$O/.config" ]; then
      echo "-- former $O/.config: sha256 $(sha256sum < "$O/.config" | cut -d' ' -f1)"
    fi
    cp -- "$stage/$base_config" "$O/.config"
    mapfile -t args < <(kconfig_args "$size")
    echo "scripts/config ${args[*]}"
    ./scripts/config --file "$O/.config" "${args[@]}"
    make O="$O" olddefconfig
    kconfig_check "$O/.config" "$size" || { echo "the $size configuration lacks options it needs"; exit 1; }
    rel=$(make -s O="$O" kernelrelease | tail -n 1)
    [[ $rel == *-s822-"$size" ]] || { echo "kernel release $rel does not end in -s822-$size"; exit 1; }
    printf '%s\n' "$rel" > "$stage/release-$size"
    make O="$O" -j160 -l160
    make O="$O" modules_install
    make O="$O" install
    echo "built and installed $rel"
  done
  ls -l /boot
}

image_of() {
  local rel=$1 f found=
  for f in "$T/boot/vmlinuz-$rel" "$T/boot/vmlinux-$rel" "$T/boot/kernel-$rel"; do
    if [ -f "$f" ]; then
      [ -z "$found" ] || { echo "two kernel images for $rel: $found and $f" >&2; return 1; }
      found=$f
    fi
  done
  [ -n "$found" ] || { echo "no kernel image for $rel in $T/boot" >&2; return 1; }
  printf '/boot/%s\n' "$(basename "$found")"
}

main() {
  local sha stage r64 r4 img64 img4 rootdev partuuid
  [ $# -eq 0 ] || usage
  p15_start 03-kernel
  [ "$(id -u)" -eq 0 ] || p15_refuse "run as root"
  mountpoint -q "$T" || p15_refuse "$T is not mounted (00-disk.sh mounts it)"
  mountpoint -q "$T/boot" || p15_refuse "$T/boot is not mounted (00-disk.sh mounts it)"
  [ -x "$T/usr/bin/emerge" ] || p15_refuse "no stage3 in $T (01-stage3.sh unpacks it)"
  [ -x "$T/usr/bin/git" ] || p15_refuse "no git in $T: 02-base.sh has not finished"
  [ -s "$here/patches/$patch_name" ] || p15_refuse "no $here/patches/$patch_name"
  [ -s "$here/$base_config" ] || p15_refuse "no $here/$base_config"
  sha=$(sha256sum < "$here/$base_config" | cut -d' ' -f1)
  [ "$sha" = "$base_config_sha256" ] || p15_refuse "$base_config has sha256 $sha, not the install ISO's $base_config_sha256"
  if [ -r /proc/config.gz ]; then
    if zcat /proc/config.gz | cmp -s - "$here/$base_config"; then
      echo "running kernel $(uname -r): /proc/config.gz equals $base_config"
    else
      echo "running kernel $(uname -r): /proc/config.gz differs from $base_config, which is used (the ISO's ppc64 kernel)"
    fi
  else
    echo "running kernel $(uname -r): no /proc/config.gz"
  fi

  p15_write "$T/etc/portage/package.accept_keywords/desktop" <<'EOF'
x11-wm/icewm ~ppc64
x11-misc/xfe ~ppc64
EOF
  p15_write "$T/etc/portage/package.use/kernel" <<'EOF'
sys-kernel/installkernel grub
sys-kernel/linux-firmware savedconfig
EOF
  p15_write "$T/etc/portage/savedconfig/sys-kernel/linux-firmware" <<'EOF'
radeon/oland_ce.bin
radeon/oland_mc.bin
radeon/oland_me.bin
radeon/oland_pfp.bin
radeon/oland_rlc.bin
radeon/oland_smc.bin
radeon/oland_k_smc.bin
radeon/OLAND_ce.bin
radeon/OLAND_mc.bin
radeon/OLAND_mc2.bin
radeon/OLAND_me.bin
radeon/OLAND_pfp.bin
radeon/OLAND_rlc.bin
radeon/OLAND_smc.bin
radeon/TAHITI_uvd.bin
radeon/tahiti_uvd.bin
radeon/TAHITI_vce.bin
radeon/tahiti_vce.bin
EOF

  mountpoint -q "$T/proc" || mount --types proc /proc "$T/proc"
  mountpoint -q "$T/sys" || { mount --rbind /sys "$T/sys" && mount --make-rslave "$T/sys"; }
  mountpoint -q "$T/dev" || { mount --rbind /dev "$T/dev" && mount --make-rslave "$T/dev"; }
  mountpoint -q "$T/run" || { mount --bind /run "$T/run" && mount --make-slave "$T/run"; }

  stage=/var/tmp/p15-kernel.$(date -u +%Y%m%dT%H%M%SZ)
  mkdir -p "$T$stage/patches" "$T$stage/kernel"
  cp -- "$here/03-kernel.sh" "$here/lib.sh" "$T$stage/"
  cp -- "$here/patches/$patch_name" "$T$stage/patches/"
  cp -- "$here/$base_config" "$T$stage/kernel/"
  echo "staged in $T$stage"
  mkdir -p "$T/boot/grub"
  P15_IN_CHROOT=1 chroot "$T" /bin/bash "$stage/03-kernel.sh" --chroot-build "$stage"

  r64=$(cat "$T$stage/release-64k")
  r4=$(cat "$T$stage/release-4k")
  img64=$(image_of "$r64")
  img4=$(image_of "$r4")
  echo "kernels: $img64 (64 KB pages), $img4 (4 KB pages)"

  p15_write "$T/etc/default/grub" <<EOF
GRUB_DISTRIBUTOR="Gentoo"
GRUB_DEFAULT=0
GRUB_TIMEOUT=5
GRUB_CMDLINE_LINUX="$cmdline"
GRUB_DISABLE_LINUX_UUID=true
GRUB_DISABLE_LINUX_PARTUUID=false
GRUB_DISABLE_SUBMENU=y
GRUB_DISABLE_RECOVERY=true
GRUB_TOP_LEVEL="$img64"
EOF
  if [ -e "$T/boot/grub/grub.cfg" ]; then
    echo "-- former $T/boot/grub/grub.cfg:"
    cat -- "$T/boot/grub/grub.cfg"
  fi
  chroot "$T" /bin/bash -c '. /etc/profile; grub-mkconfig -o /boot/grub/grub.cfg'
  echo "-- written $T/boot/grub/grub.cfg:"
  cat -- "$T/boot/grub/grub.cfg"
  rootdev=$(findmnt -no SOURCE "$T")
  partuuid=$(blkid -s PARTUUID -o value "$rootdev")
  [ -n "$partuuid" ] || { echo "no PARTUUID for $rootdev"; exit 1; }
  echo "root $rootdev, PARTUUID $partuuid"
  grub_cfg_check "$T/boot/grub/grub.cfg" "$partuuid" "$r64" "$r4" || { echo "grub.cfg check failed"; exit 1; }

  if [ -d "$T$work" ]; then
    mkdir -p "$T$work/runs/P15"
    cp -p -- "$p15_runs"/*.log "$T$work/runs/P15/"
    chroot "$T" chown -R user:user "$work/runs"
    echo "logs copied to $T$work/runs/P15/"
  else
    echo "no $T$work (02-base.sh makes it): logs stay in $p15_runs"
  fi
  p15_done
  if [ -d "$T$work/runs/P15" ]; then cp -p -- "$p15_log" "$T$work/runs/P15/"; fi
}

case ${1:-} in
  --print-config) { [ $# -eq 2 ] && size_ok "$2"; } || usage; kconfig_args "$2" ;;
  --print-want) { [ $# -eq 2 ] && size_ok "$2"; } || usage; kconfig_want "$2" ;;
  --check-config) { [ $# -eq 3 ] && size_ok "$3"; } || usage; kconfig_check "$2" "$3" ;;
  --check-grub-cfg) [ $# -eq 5 ] || usage; grub_cfg_check "$2" "$3" "$4" "$5" ;;
  --fix-book3s) [ $# -eq 3 ] || usage; book3s_fix "$2" "$3" ;;
  --chroot-build) [ $# -eq 2 ] || usage; chroot_build "$2" ;;
  *) main "$@" ;;
esac
