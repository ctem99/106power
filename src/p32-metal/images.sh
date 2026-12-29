#!/bin/bash
# images.sh <work folder> <record folder>: the scenes of scenes.py drawn by this Mac's Metal and by lavapipe, and compared.
set -eu
. "$1/log/env.sh"
here=$(cd "$(dirname "$0")" && pwd)
py="$1/venv/bin/python"
"$py" "$here/scenes.py" write "$1/scenes" "$1/lib" > /dev/null
clang -fobjc-arc -O2 -framework Foundation -framework Metal "$here/metal_draw.m" -o "$1/build/metal_draw"
"$1/build/metal_draw" "$1"/scenes/*.json
"$B/p32-draw" scenes "$1"/scenes/*.json > "$2/vulkan.txt" 2>&1
"$py" -I "$here/scenes.py" compare "$1/scenes" | tee "$2/images.txt"
