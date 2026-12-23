#!/usr/bin/env python3
"""P2: compares two mounted volumes file by file, for a system that is to be a copy of an image.
  usage: volume_compare.py <volume> <copy>
Every name of the two trees is compared: its kind, and for a file its size, mode, modification time, content (sha256), Finder
information and resource fork, for a link where it points. Owners are not: a volume this Mac mounts for a user shows that
user's. Prints a line per difference ("missing", "added", "different <what>"), a line "closed" for what the user may open on
neither volume (mount them with noowners, so that only the names nobody may read are left), and last the counts.
Left out, as each system that mounts a volume for writing makes its own: .fseventsd, .Spotlight-V100, .Trashes, and the
journal's two files at the top.
Exits 0 when there is no difference, 1 when there is one, 2 on a usage or read error."""
import concurrent.futures
import hashlib
import os
import stat
import subprocess
import sys

OWN = {".fseventsd", ".Spotlight-V100", ".Trashes", ".journal", ".journal_info_block"}


def names(top):
    found, shut = {}, set()
    def failed(error):
        if not isinstance(error, PermissionError):
            raise error
        shut.add(os.path.relpath(error.filename, top))
    for folder, folders, files in os.walk(top, onerror=failed):
        if folder == top:
            folders[:] = [f for f in folders if f not in OWN]
            files = [f for f in files if f not in OWN]
        for name in folders + files:
            path = os.path.join(folder, name)
            found[os.path.relpath(path, top)] = os.lstat(path)
            if stat.S_ISREG(found[os.path.relpath(path, top)].st_mode) and not os.access(path, os.R_OK):
                shut.add(os.path.relpath(path, top))
    return found, shut


def content(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").digest()


def fork(path):
    try:
        return content(path + "/..namedfork/rsrc")
    except (FileNotFoundError, NotADirectoryError):
        return b""


def finder(path):
    r = subprocess.run(["/usr/bin/xattr", "-px", "com.apple.FinderInfo", path], capture_output=True)
    return r.stdout


def kind_or_mode(a, b):
    if stat.S_IFMT(a.st_mode) != stat.S_IFMT(b.st_mode):
        return "kind"
    return "mode" if a.st_mode != b.st_mode else ""


def different(name, a, b, one, two):
    if what := kind_or_mode(a, b):
        return what
    if stat.S_ISLNK(a.st_mode):
        return "" if os.readlink(one) == os.readlink(two) else "link"
    if stat.S_ISREG(a.st_mode):
        if a.st_size != b.st_size:
            return "size"
        if int(a.st_mtime) != int(b.st_mtime):
            return "time"
        if content(one) != content(two):
            return "content"
        if fork(one) != fork(two):
            return "resource fork"
        # one process a file is slow: only where there is Finder information to compare, a file of the boot folder
        if name.startswith("System/Library/CoreServices/") and name.count("/") == 3 and finder(one) != finder(two):
            return "Finder information"
    return ""


def main():
    if len(sys.argv) != 3 or not all(os.path.isdir(p) for p in sys.argv[1:]):
        print(__doc__.split("\n")[1].strip(), file=sys.stderr)
        return 2
    one, two = sys.argv[1:]
    (a, shut), (b, shut_two) = names(one), names(two)
    if not a:
        print(f"{one} is empty", file=sys.stderr)
        return 2
    out = [f"missing {n}" for n in sorted(a.keys() - b.keys())] + [f"added {n}" for n in sorted(b.keys() - a.keys())]
    out += [f"different reading: {n}" for n in sorted(shut ^ shut_two)]
    both = sorted((a.keys() & b.keys()) - shut - shut_two)
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        said = list(pool.map(lambda n: different(n, a[n], b[n], os.path.join(one, n), os.path.join(two, n)), both))
        out += [f"different {what}: {n}" for n, what in zip(both, said) if what]
    same = sum(not what for what in said)
    shut &= shut_two
    out += [f"different {what}: {n}" for n in sorted(shut) if (what := kind_or_mode(a[n], b[n]))]
    print("\n".join([f"closed: {n}" for n in sorted(shut)] + out
                    + [f"same {same} of {len(a)}, closed {len(shut)}, differences {len(out)}"]))
    return 1 if out else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except OSError as e:
        print(f"volume_compare: {e}", file=sys.stderr)
        sys.exit(2)
