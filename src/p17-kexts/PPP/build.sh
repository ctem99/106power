#!/bin/bash
# Builds PPP, the point-to-point protocol of modems, serial lines and tunnels, and the kexts of its connections over other networks,
# PPPoE (DSL), L2TP and PPTP (virtual private networks; with PPTP's encryption MPPE), as kexts for the 64-bit PowerPC kernel. Their
# source is Apple's ppp-412.5 (Mac OS X 10.6.8), folders Family and Drivers (https://github.com/apple-oss-distributions/ppp),
# with the patches in this folder; it is the version whose serial lines take the locks of that kernel's terminals.
# Leopard's own pppd (ppp-314.0.2) and its plug-ins use them: what they hand the kexts is the same in both versions.
#
# Usage: src/p17-kexts/PPP/build.sh -K <EXPORT_HDRS> -o <out folder>
#   -K   the headers of the kernel they are for, of a build of src/p20-xnu/build.sh
#   -o   gets PPP.kext and, where Mac OS X has them in /System/Library/Extensions, L2TP.ppp/Contents/PlugIns/L2TP.kext and the same of
#        PPPoE and PPTP; beside each its NAME.build
# Exits 0 with the paths of the kexts, 1 when a step fails, 2 on usage.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
source=/Volumes/osport/resources/os/src/macosx/apple.powerpc.darwin10/src/powerpc/ppp-412.5
xnu=/Volumes/osport/resources/os/src/macosx/xnu
usage() { sed -n 's/^# Usage: /usage: /p' "$here/build.sh" >&2; exit 2; }
headers='' out=''
while getopts K:o: o; do
  case $o in K) headers=$OPTARG ;; o) out=$OPTARG ;; *) usage ;; esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && [ -d "$headers" ] && [ -n "$out" ] || usage
tmp=$(mktemp -d "${TMPDIR:-/tmp}/ppp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -R "$source/Family" "$source/Drivers" "$tmp/"
for p in "$here"/*.patch; do
  patch -s -p1 -F0 -d "$tmp" < "$p"
done
# headers of the kernel's source that it does not export
git -C "$xnu" archive xnu-1504.15.3 bsd/netkey/keydb.h bsd/netkey/key_var.h bsd/crypto/sha1.h bsd/crypto/rc4/rc4.h | bsdtar -xf - -C "$tmp"
mkdir "$tmp/include"
mv "$tmp/bsd/netkey" "$tmp/bsd/crypto" "$tmp/include/"
mv "$tmp/include/crypto/rc4/rc4.h" "$tmp/include/crypto/"
cd "$tmp"

kext() { # name, folder, start and stop, files: with the names its Xcode project gives
  local name=$1 folder=$2 module=$3 to=$out; shift 3
  [ "$name" = PPP ] || to=$out/$name.ppp/Contents/PlugIns
  # -Wshorten-64-to-32 would name some forty places: lengths of packets, times and the counters of 32 bits that the ioctls give
  "$here/../../p2-kextbuild/kext.sh" -a ppc64 -K "$headers" -s . -p "$folder/$name-kext-Info.plist" -M "$module" \
    -I Family -I include -I Drivers/L2TP/L2TP-plugin -D PRIVATE -C -Wall -C -Werror -C -Wno-format -C -Wno-pointer-sign \
    -C -Wno-parentheses -o "$to" "${@/#/$folder/}"
}
kext PPP Family ppp_module_start:ppp_module_stop {ppp,ppp_domain,ppp_if,ppp_ip,ppp_ipv6,ppp_link,ppp_serial,ppp_comp,slcompress}.c
kext L2TP Drivers/L2TP/L2TP-extension l2tp_domain_module_start:l2tp_domain_module_stop l2tp_{domain,proto,rfc,udp,wan}.c
kext PPPoE Drivers/PPPoE/PPPoE-extension pppoe_domain_module_start:pppoe_domain_module_stop pppoe_{dlil,domain,proto,rfc,wan}.c
kext PPTP Drivers/PPTP/PPTP-extension pptp_domain_module_start:pptp_domain_module_stop {pptp_{domain,ip,proto,rfc,wan},ppp_mppe}.c
