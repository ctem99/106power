#!/bin/bash
# P2: makes work/p2-guests/leopard-10.5.8-xcode.qcow2, the Leopard 10.5.8 guest with Apple's own compilers of its time, from
# leopard-10.5.8.qcow2 and the Xcode 3.1.4 disc (9M2809): the reference build host for kexts, xnu and programs.
#   usage: xcode.sh
# The disc's image, made raw, is the CD of a guest on mac99 that reaches no other machine (run.sh --isolated). There
# src/p2-guests/leopard-update.sh, sent over ssh, makes of the disc's XcodeTools.mpkg one with the packages below only, as the
# choices of the original bring 1 GB of documentation and examples along, and installs it with /usr/sbin/installer. Each file
# of the packages' bills of materials is then compared with the disk; when Spotlight's index is done the guest is shut down and
# its disk made one read-only file, whose sha256 is printed; it belongs in src/p2-guests/images.sha256, which
# tests/p2/xcode.sh reads.
#   in /Developer   Xcode and its tools, gcc 4.0.1 and 4.2.1, the 10.5 SDK, the command line tools
#   in /            the same compilers and command line tools (/usr/bin), the headers and link files of the system
#                   (/usr/include, Kernel.framework's Headers), of X11 and of OpenGL, xcodebuild and xcode-select
# Left out: the 10.3.9 and 10.4 SDKs, gcc 3.3, llvm-gcc, Java, WebObjects, CHUD (Shark), distributed builds, documentation,
# examples, and the headers outside the SDK of QuickTime, WebKit, FireWire, Bluetooth and CoreAudio.
# When a step fails the guest's overlay stays, and the message names it.
# Record runs/P2/leopard-xcode/<UTC time>/: update.txt (what the guest said, with the time), installer.txt, install.log (the
# guest's own), verify.txt.
# An image that is there already is not made again: move it away first. Needs what leopard.sh update needs. About an hour.
# Exits 0 when the image is made; 1 when a run or a check fails, whose record tells where; 2 on a usage error.
source "$(dirname "$0")/leopard.sh"

xcode=/Volumes/osport/resources/sdk/macosx/Xcode-3.1.4/xcode314_2809_developerdvd.dmg
with_xcode=$images/leopard-10.5.8-xcode.qcow2
disc="/Volumes/Xcode Tools"
developer=(DeveloperTools gcc4.0 gcc4.2 MacOSX10.5 DeveloperToolsCLI)
system=(gcc4.0 gcc4.2 DevSDK X11SDK OpenGLSDK DeveloperToolsCLI DeveloperToolsSystemSupport)
# the ids of these in the mpkg, and those of its two packages of scripts
ids=("${developer[@]}" RelocatableScript
  gcc4.0ROOT gcc4.2ROOT DevSDK X11SDKForMacOSX OpenGLSDK DeveloperToolsCLIROOT DeveloperToolsSystemSupport SystemScript)

[ $# -eq 0 ] || { echo "usage: $0" >&2; exit 2; }
[ ! -e "$with_xcode" ] || die "$with_xcode is there already"
[ -r "$updated" ] || die "no $updated"
[ -r "$images/ssh/config" ] && [ -r "$images/ssh/password" ] || die "no login settings in $images/ssh"
mkdir -p "$images/overlays"

boot=
raw_cd "$xcode"
start --secs 86400 --disk "$updated" --cd "$cd_image" leopard-xcode
settled 10.5.8 7200
in_guest choose "$disc/XcodeTools.mpkg" "${ids[@]}" || die "the packages are not chosen: $rec"
installed /private/var/root/p2-chosen/XcodeTools.mpkg 43200
settled 10.5.8 7200
for p in "${developer[@]/#//Developer }" "${system[@]/#// }"; do
  echo "$p"
  in_guest verify "$disc/Packages/${p#* }.pkg" "${p%% *}" || die "the files are not compared: $rec"
done > "$rec/verify.txt"
note "files: $(sed -n '/^[/]/d;p' "$rec/verify.txt" | awk '$1 == "same" { n += $2; next } { o[$1]++ } END { printf "same %d", n; for (k in o) printf ", %s %d", k, o[k] }')"
indexed 14400
in_guest log > "$rec/install.log"
in_guest clean
shut_down
one_file "$disk" "$with_xcode"
rm -f "$disk"
