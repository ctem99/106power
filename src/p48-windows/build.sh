#!/bin/sh
# The window server for this Mac: build.sh <folder for the results>
# makes server and lookup.dylib there; the receive side comes from window27.defs by mig, one table after the other.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
to=$1
mkdir -p "$to/mig"
for table in RENDEZVOUS SERVICES SERVER DISPLAYS; do
	name=$(echo $table | tr A-Z a-z)27
	mig -DTABLE_$table -I"$here" -user /dev/null -header /dev/null -server "$to/mig/$name.c" -sheader "$to/mig/$name.h" \
		"$here/window27.defs"
done
flags="-std=c11 -O2 -Wall -Wextra -I$here -I$to/mig"
clang $flags -Wno-unused-parameter -Wno-deprecated-declarations -o "$to/server" "$here"/server.c "$here"/core.c \
	"$here"/region.c "$here"/front27.c "$here"/display27.c "$here"/layers27.c "$to"/mig/*.c \
	-framework QuartzCore -framework CoreGraphics -framework CoreFoundation
clang $flags -dynamiclib -o "$to/lookup.dylib" "$here/lookup.c"
