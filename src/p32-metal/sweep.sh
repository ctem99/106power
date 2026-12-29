#!/bin/bash
# sweep.sh <work folder> <corpus> <output>: every pipeline of the harvested libraries made on lavapipe by metal2vulkan's
# corpus-pipeline, one run for the k-th value set of each function. LP_COMPILE_ONLY=1 in the environment also has llvmpipe make
# its machine code for each (patches/mesa-compile-only.diff, patches/metal2vulkan-draw.diff). <work folder>/log/env.sh sets the paths.
set -u
. "$1/log/env.sh"
rm -f "$3".sets.*
"$1/venv/bin/python" -I "$(dirname "$0")/sweep.py" sets "$2" "$3.sets"
cd "$1/src/m2v" || exit 1
: > "$3"
for f in "$3".sets.*; do
  "$B/corpus-pipeline" --corpus "$2" --profile lavapipe --device-type cpu --specializations "$f" >> "$3" 2>&1 || echo "$f: exit $?" >&2
done
