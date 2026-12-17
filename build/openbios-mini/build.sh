#!/bin/sh
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
FORK="/Volumes/osport/resources/os/src/macosx/osx360/osx360-openbios"
FORK_COMMIT=d6f664856e184e4f939606cc364d69ada678c71e
UPSTREAM="/Volumes/osport/resources/tools/openbios/openbios"
UPSTREAM_COMMIT=e5ac46dd24e6216c36aa80462af25457e7029440
IMAGE=aos41femac/openbios-builder:bookworm

# The mini series minus the AmigaOS-only patches 0006, 0008, 0009 (README.md), then patches/powernv/
POWERNV_SERIES="0001 0002 0003 0004 0005 0007"

MODE=${1:-mini}
TARGET=qemu-ppc; ELF=openbios-qemu.elf
case "$MODE" in
  mini)     NAME=mini;     PATCH=yes; CORPUS="$FORK";     BASE_COMMIT=$FORK_COMMIT;     OUT="$HERE/out/openbios-ppc" ;;
  upstream) NAME=upstream; PATCH=yes; CORPUS="$UPSTREAM"; BASE_COMMIT=$UPSTREAM_COMMIT; OUT="$HERE/out/openbios-ppc-upstream" ;;
  baseline) NAME=baseline; PATCH=no;  CORPUS="$FORK";     BASE_COMMIT=$FORK_COMMIT;     OUT="$HERE/out/openbios-ppc-baseline" ;;
  powernv)  NAME=powernv;  PATCH=powernv; CORPUS="$FORK"; BASE_COMMIT=$FORK_COMMIT;     OUT="$HERE/out/openbios-powernv.elf"
            TARGET=powernv-ppc; ELF=openbios-powernv.elf ;;
  *) echo "usage: $0 [mini|upstream|baseline|powernv]" >&2; exit 2 ;;
esac

# Docker runs in OrbStack here; its daemon is started when it is down
if ! docker info >/dev/null 2>&1; then
  orb start
  docker info >/dev/null
fi

WORK="$HERE/work/$NAME"
# git apply run inside a repository (this project's) skips the paths it holds as outside the work
# tree ("Skipped patch"); GIT_CEILING_DIRECTORIES keeps git from finding it, so every path applies
LOG="$HERE/logs/build_$NAME.log"
mkdir -p "$HERE/work" "$HERE/out" "$HERE/logs"
exec > "$LOG" 2>&1

echo "build $NAME $(date '+%Y-%m-%d %H:%M:%S %z')"
echo "corpus $CORPUS"
echo "corpus HEAD $(git -C "$CORPUS" rev-parse HEAD)"
echo "base commit $BASE_COMMIT"
echo "image $IMAGE $(docker image inspect "$IMAGE" --format '{{.Id}}')"

if [ -d "$WORK" ]; then
  mv "$WORK" "$WORK.prev.$$"
  echo "previous work dir moved to $WORK.prev.$$"
fi
mkdir -p "$WORK/src"
git -C "$CORPUS" archive --format=tar "$BASE_COMMIT" | tar -x -C "$WORK/src"
echo "source copied: $(find "$WORK/src" -type f | wc -l | tr -d ' ') files"

if [ "$PATCH" = yes ]; then
  for p in "$HERE"/patches/*.patch; do
    echo "apply $(basename "$p")"
    (cd "$WORK/src" && GIT_CEILING_DIRECTORIES="$HERE/work" git apply --verbose "$p")
  done
elif [ "$PATCH" = powernv ]; then
  for n in $POWERNV_SERIES; do
    for p in "$HERE"/patches/$n-*.patch; do
      echo "apply $(basename "$p")"
      (cd "$WORK/src" && GIT_CEILING_DIRECTORIES="$HERE/work" git apply --verbose "$p")
    done
  done
  for p in "$HERE"/patches/powernv/*.patch; do
    echo "apply powernv/$(basename "$p")"
    (cd "$WORK/src" && GIT_CEILING_DIRECTORIES="$HERE/work" git apply --verbose "$p")
  done
fi

docker run --rm --platform linux/amd64 -v "$WORK/src:/src" -w /src "$IMAGE" \
  sh -c "config/scripts/switch-arch $TARGET && make build-verbose"

cp "$WORK/src/obj-ppc/$ELF" "$OUT"
echo "output $OUT"
echo "size $(wc -c < "$OUT" | tr -d ' ')"
echo "end $(date '+%Y-%m-%d %H:%M:%S %z')"
