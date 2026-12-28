#!/bin/bash
# Makes a disk of 60 MB from which Open Firmware starts BootX with the 64-bit kernel and its driver package. The root is another volume,
# named by its UUID ("Root UUID" in com.apple.Boot.plist).
#
# Usage: src/p40-g5/bootdisk.sh -k KERNEL -m PACKAGE -b BOOTX -u UUID -o OUT
#   -k KERNEL    mach_kernel of src/p20-xnu/build.sh
#   -m PACKAGE   Extensions.mkext of src/p40-g5/drivers.sh
#   -b BOOTX     bootx.bootinfo of src/p2-snowleopard/bootx.sh
#   -u UUID      the UUID of the root volume, printed by src/p40-g5/hfs.py uuid
#   -o OUT       the image: raw, Apple partition map, one HFS+ volume in partition 2
# BootX loads files only whose owner is root; hfs.py sets the owner in the image, and no privilege is needed. BootX takes the package
# when its date is one second after that of the folder Extensions.
# Exits 0 when the image is made, 1 when a step fails, 2 on usage.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
usage() { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
kernel='' package='' bootx='' uuid='' out=''
while getopts k:m:b:u:o: o; do
  case $o in k) kernel=$OPTARG ;; m) package=$OPTARG ;; b) bootx=$OPTARG ;; u) uuid=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -n "$out" ] && [[ $uuid =~ ^[0-9A-F]{8}(-[0-9A-F]{4}){3}-[0-9A-F]{12}$ ]] || usage
for f in "$kernel" "$package" "$bootx"; do [ -s "$f" ] || { echo "bootdisk: cannot read $f" >&2; exit 2; }; done

tmp=$(mktemp -d "${TMPDIR:-/tmp}/p40-boot.XXXXXX")
mounted=''
trap '[ -z "$mounted" ] || hdiutil detach -quiet "$tmp/v" || true; rm -rf "${tmp:?}"' EXIT
hdiutil create -quiet -size 60m -fs HFS+ -volname "G5 boot" -type UDIF -layout SPUD "$tmp/disk.dmg"
mv "$tmp/disk.dmg" "$tmp/disk.img"
mkdir "$tmp/v"
hdiutil attach -quiet -nobrowse -imagekey diskimage-class=CRawDiskImage -mountpoint "$tmp/v" "$tmp/disk.img"
mounted=yes
library=$tmp/v/System/Library settings=$tmp/v/Library/Preferences/SystemConfiguration
mkdir -p "$library/CoreServices" "$library/Extensions" "$settings"
cp "$bootx" "$library/CoreServices/BootX"
cp "$kernel" "$tmp/v/mach_kernel"
cp "$package" "$library/Extensions.mkext"
cat > "$settings/com.apple.Boot.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Kernel</key>
	<string>mach_kernel</string>
	<key>Kernel Flags</key>
	<string></string>
	<key>Root UUID</key>
	<string>$uuid</string>
</dict>
</plist>
P
chmod 644 "$tmp/v/mach_kernel" "$library/Extensions.mkext" "$settings/com.apple.Boot.plist"
chmod 755 "$tmp/v" "$tmp/v/System" "$library" "$library/Extensions" "$tmp/v/Library" "$tmp/v/Library/Preferences" "$settings"
python3 -I -c 'import os, sys; t = int(os.stat(sys.argv[1]).st_mtime); os.utime(sys.argv[1], (t, t)); os.utime(sys.argv[1] + ".mkext", (t + 1, t + 1))' "$library/Extensions"
hdiutil detach -quiet "$tmp/v"
mounted=''
python3 -I "$here/hfs.py" root "$tmp/disk.img"
mkdir -p "$(dirname "$out")"
mv -f "$tmp/disk.img" "$out"
