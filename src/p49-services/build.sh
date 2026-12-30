#!/bin/sh
# The trial of 27's look-up messages on this Mac: build.sh <folder for the results>
# Then, in that folder, with a program that is not one of Apple's own:
#   mkdir -p home/Library/Preferences
#   env -i HOME="$PWD/home" CFFIXED_USER_HOME="$PWD/home" __CFPreferencesTestDaemon=1 \
#     ./manager -v -i "$PWD/trial.dylib" names.tsv <program> [<argument>...]
# __CFPreferencesTestDaemon keeps the second cfprefsd off the names and the shared memory of this Mac's own.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
to=$1
flags="-std=c11 -O2 -Wall -Wextra -I$here"
mkdir -p "$to"
clang $flags -o "$to/manager" "$here/manager.c" "$here/wire.c" -lbsm
clang $flags -o "$to/settings" "$here/settings.c" -framework CoreFoundation
clang $flags -dynamiclib -o "$to/trial.dylib" "$here/trial.c"
cp "$here/names.tsv" "$to/"
