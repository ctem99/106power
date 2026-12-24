#!/bin/bash
# Prints the path of Apple's MacOSX10.5.sdk, work/p36/MacOSX10.5.sdk of the main checkout. When it is not there it is unpacked
# from Xcode 3.1.4 (Packages/MacOSX10.5.pkg of its disk image, which is only read).
# Usage: src/p2-kextbuild/sdk.sh        exits 0 when the SDK is there, 1 when a step fails
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
main=$(dirname "$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)")
sdk=$main/work/p36/MacOSX10.5.sdk
xcode=/Volumes/osport/resources/sdk/macosx/Xcode-3.1.4/xcode314_2809_developerdvd.dmg
if [ ! -d "$sdk" ]; then
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/sdk.XXXXXX")
  cleanup() {
    ! grep -q "$tmp/mnt " <<< "$(mount)" || hdiutil detach -quiet "$tmp/mnt" || true
    rm -rf "$tmp"
  }
  trap cleanup EXIT
  trap 'exit 1' INT TERM
  echo "sdk: unpacking the 10.5 SDK" >&2
  mkdir -p "$tmp/mnt" "$tmp/pkg" "$tmp/files" "$(dirname "$sdk")"
  hdiutil attach -quiet -readonly -nobrowse -noverify -mountpoint "$tmp/mnt" "$xcode"
  (cd "$tmp/pkg" && xar -xf "$tmp/mnt/Packages/MacOSX10.5.pkg" Payload)
  bsdtar -xf "$tmp/pkg/Payload" -C "$tmp/files"
  hdiutil detach -quiet "$tmp/mnt"
  mv "$tmp/files/SDKs/MacOSX10.5.sdk" "$sdk" 2> /dev/null || [ -d "$sdk" ] || { echo "sdk: cannot keep $sdk" >&2; exit 1; }
fi
echo "$sdk"
