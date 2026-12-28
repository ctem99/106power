#!/usr/bin/env python3
"""Finds Objective-C classes of 32-bit PowerPC programs that no longer fit their parent class.

Usage: layouts.py ROOT                 every Mach-O file with PowerPC code below ROOT, a mounted system
       layouts.py --list FILE          the files named in FILE: a line has the path in the system, a tab, the folder it is read from
                                       (so that one system can be put together from several)
Prints a line per class: file, class, parent class, file of the parent, first variable, size, size of the parent, number of
variables; the count goes to stderr. Exits 0 when no class was found, 1 when some were, 2 on a usage or read error.

In the 32-bit runtime the place of an instance variable is a number in the program's code. When the parent, in another library, has
grown since the program was built, the program's own variables lie on top of the parent's; a class without variables of its own is given too little
memory, and a program with garbage collection is stopped by the runtime ("layout bitmap too short"). A class is reported
when its first variable, or its size when it has none, lies more than 3 bytes below the parent's size: up to 3 bytes are the parent's padding, which a child may use.
The parent is taken from the same file, else from a framework or library, else from any file.
"""
import collections
import os
import struct
import sys

POWERPC, FAT, THIN = 18, b"\xca\xfe\xba\xbe", b"\xfe\xed\xfa\xce"


def powerpc(path):
    """the 32-bit PowerPC part of a Mach-O file, or None"""
    with open(path, "rb") as f:
        head = f.read(4)
        if head == THIN:
            f.seek(0)
            data = f.read()
            return data if struct.unpack(">I", data[4:8])[0] == POWERPC else None
        if head != FAT:
            return None
        count = struct.unpack(">I", f.read(4))[0]
        if count > 16:                                     # a Java class file has the same first word
            return None
        for i in range(count):
            f.seek(8 + 20 * i)
            cpu, _, offset, size, _ = struct.unpack(">5I", f.read(20))
            if cpu == POWERPC:
                f.seek(offset)
                data = f.read(size)
                return data if data[:4] == THIN else None
    return None


class Image:
    def __init__(self, data):
        self.data, self.sections = data, []
        at = 28
        for _ in range(struct.unpack(">I", data[16:20])[0]):
            command, size = struct.unpack(">II", data[at:at + 8])
            if command == 1:                               # LC_SEGMENT
                for i in range(struct.unpack(">I", data[at + 48:at + 52])[0]):
                    s = data[at + 56 + 68 * i:at + 124 + 68 * i]
                    names = [s[k:k + 16].rstrip(b"\0").decode("latin1") for k in (16, 0)]
                    self.sections.append((",".join(names),) + struct.unpack(">3I", s[32:44]))
            at += size

    def offset(self, address):
        for _, start, size, offset in self.sections:
            if offset and start <= address < start + size:
                return offset + address - start
        return None

    def words(self, address, count):
        at = self.offset(address)
        return struct.unpack(">%dI" % count, self.data[at:at + 4 * count]) if at is not None else None

    def string(self, address):
        at = self.offset(address)
        return self.data[at:self.data.index(b"\0", at)].decode("latin1") if at is not None else None

    def classes(self):
        """name, parent's name, size, places of the variables"""
        for name, start, size, _ in self.sections:
            if name != "__OBJC,__class":
                continue
            for at in range(start, start + size - 47, 48):  # struct old_class
                _, parent, own, _, _, instance, variables = self.words(at, 7)
                places = []
                if variables and self.words(variables, 1):
                    for i in range(self.words(variables, 1)[0]):
                        entry = self.words(variables + 4 + 12 * i, 3)
                        if entry:
                            places.append(entry[2])
                yield self.string(own), self.string(parent) if parent else None, instance, places


def files(arguments):
    if len(arguments) == 2 and arguments[0] == "--list":
        with open(arguments[1]) as f:
            for line in f:
                if line.strip():
                    yield tuple(line.rstrip("\n").split("\t")[:2])
    elif len(arguments) == 1 and os.path.isdir(arguments[0]):
        for folder, _, names in os.walk(arguments[0]):
            for name in names:
                path = os.path.join(folder, name)
                if os.path.isfile(path) and not os.path.islink(path):
                    yield "/" + os.path.relpath(path, arguments[0]), arguments[0]
    else:
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        sys.exit(2)


def main(arguments):
    known = collections.defaultdict(list)                  # name of a class: file, parent, size, places
    for path, root in files(arguments):
        try:
            data = powerpc(root.rstrip("/") + path)
            if data and b"__OBJC" in data[:8192]:
                for name, parent, size, places in Image(data).classes():
                    if name:
                        known[name].append((path, parent, size, places))
        except (OSError, struct.error, ValueError, TypeError) as e:
            print("not read: %s: %s" % (path, e), file=sys.stderr)
    found = []
    for name, entries in known.items():
        for path, parent, size, places in entries:
            parents = known.get(parent, []) if parent else []
            if not parents or any(p[0] == path for p in parents):
                continue
            library = next((p for p in parents if ".framework/" in p[0] or p[0].startswith("/usr/lib/")), parents[0])
            first = min(places) if places else size
            if first + 3 < library[2]:
                found.append((path, name, parent, library[0], first, size, library[2], len(places)))
    for line in sorted(found):
        print(*line, sep="\t")
    print("%d classes, %d do not fit, in %d files" % (len(known), len(found), len({f[0] for f in found})), file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
