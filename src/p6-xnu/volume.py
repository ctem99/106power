#!/usr/bin/env python3
"""P6: has the volume of a folder been there all the time? For src/p6-xnu/build.sh and tests/p6/xnu_build.sh.

  volume.py id PATH      one line for the mount PATH lies on: its device, when that device's node was made (another disk image
                         attached), and the inode of the folder it is mounted over, which macOS makes anew under /Volumes at each
                         mount. The line is another one after the volume went away and came back, also when all else is the same.
  volume.py flush FILE   what was written so far is on the disk when it returns: sync, then F_FULLFSYNC on FILE (man 2 fcntl)

Exits 0, or 1 when PATH is not there.
"""
import fcntl
import os
import subprocess
import sys


def identity(path):
    path = os.path.realpath(path, strict=True)
    while not os.path.ismount(path):
        path = os.path.dirname(path)
    device = subprocess.run(['/bin/df', '-P', path], capture_output=True, text=True, check=True).stdout.splitlines()[1].split()[0]
    made = os.stat(device).st_ctime_ns if device.startswith('/dev/') else 0
    parent, name = os.path.split(path)
    # the folder's own entry in its parent: a stat of the path would answer for the volume's root
    covered = next((e.inode() for e in os.scandir(parent) if e.name == name), 0) if name else 0
    return f'{path} {device} {made} {covered}'


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ('id', 'flush'):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        if sys.argv[1] == 'id':
            print(identity(sys.argv[2]))
        else:
            os.sync()
            with open(sys.argv[2], 'rb') as f:
                fcntl.fcntl(f, fcntl.F_FULLFSYNC)
    except (OSError, IndexError, subprocess.CalledProcessError) as e:
        print(f'volume: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
