#!/bin/bash
# record.sh <work folder> <record folder>: the lists and results of sweep.sh written into a record.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
py="$1/venv/bin/python"
F=/System/Library/Frameworks V=/System/Library/PrivateFrameworks
of() { echo "$1/$2.framework/Versions/A/Resources/${3:-default}.metallib"; }
"$py" "$here/metallib.py" list "$(of $V SkyLight SkyLightShaders.air64)" "$(of $F QuartzCore)" "$(of $V RenderBox)" "$(of $V CoreUI)" \
  "$(of $V DesignLibrary)" "$(of $V IconRendering)" "$(of $F CoreDisplay)" "$(of $F Metal)" > "$2/libraries.txt"
for i in SkyLight QuartzCore RenderBox; do "$py" "$here/metallib.py" table "$1/lib/$i.metallib" > "$2/$i.functions.tsv"; done
"$py" -I "$here/sweep.py" report "$1/corpus/all" "$1/lib" lavapipe "$1/out/all.pipe.txt" > "$2/sweep.txt"
cp "$1/out/all.pipe.txt" "$2/pipelines.txt"
grep -o '^lp-compiled .s' "$1/out/all.jit.txt" | sort | uniq -c > "$2/machine_code.txt"
