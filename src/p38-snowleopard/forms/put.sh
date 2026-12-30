#!/bin/sh
# Run as root in 10A190: gives its libraries the names of build.sh and puts programs of 10.4 or 10.5 in the place of its own.
#
# Usage: put.sh <folder> [<program> ...]
#        put.sh back [<program> ...]
#   <folder> has made/, build.sh's libraries, and files/, files of the older release under their paths. Without programs only the libraries are put.
#   <program>: a path in files/, such as System/Library/CoreServices/Dock.app; what 10A190 has there is kept beside it as <path>.10.6
#   back: 10A190's own programs return; the libraries stay
# The shared cache of libraries is made again at the end, since dyld would not find the changed ones in it. Exits 0 when all is in place.
set -e
[ $# -ge 1 ] && [ "$(id -u)" = 0 ] || { sed -n 's/^# Usage: /usage: /p' "$0" >&2; exit 2; }
if [ "$1" = back ]; then
  shift
  for p; do
    [ -e "/$p.10.6" ] || { echo "put: /$p.10.6 is not there" >&2; exit 1; }
    rm -rf "/$p"; mv "/$p.10.6" "/$p"
  done
  exit
fi
from=$1; shift
put() { # put <file or folder> <path>
  mkdir -p "$(dirname "/$2")"
  if [ -e "/$2" ] && [ ! -e "/$2.10.6" ]; then mv "/$2" "/$2.10.6"; fi
  rm -rf "/$2"; cp -Rp "$1" "/$2"; chown -R root:wheel "/$2"; chmod -R u=rwX,go=rX "/$2"
}
for p; do put "$from/files/$p" "$p"; done
(cd "$from/made" && find System -type f) | while read -r l; do
  o=$(echo "$l" | sed 's,/Versions/A/,/Versions/6/,')
  mkdir -p "$(dirname "/$l")"
  if [ -e "/$l" ] && [ ! -e "/$o" ]; then
    # the original with its new name in it, which is as long as the old one: update_dyld_shared_cache tells libraries apart by it
    mkdir -p "$(dirname "/$o")"
    OLD=/$l NEW=/$o perl -0777 -pe 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/g' "/$l" > "/$o.new"
    chown root:wheel "/$o.new"; chmod 755 "/$o.new"; mv "/$o.new" "/$o"
  fi
  # a program that runs keeps the file it has open; every other finds a whole one under the old name
  cp "$from/made/$l" "/$l.new"; chown root:wheel "/$l.new"; chmod 755 "/$l.new"; mv -f "/$l.new" "/$l"
done
update_dyld_shared_cache -force -arch ppc
