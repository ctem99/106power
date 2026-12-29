#!/usr/bin/env python3
"""The HFS+ volume of a disk with an Apple partition map.
usage: hfs.py uuid <image>    prints the UUID of the volume, as BootX and AppleFileSystemDriver make it: version 3 (MD5) of the last
                              8 bytes of finderInfo in the volume header, in the name space kFSUUIDNamespaceSHA1
       hfs.py root <image>    sets owner root and group wheel for every file and folder in the catalog
<image>: a raw image. The volume is that of the first Apple_HFS partition and is not mounted. Structures: hfs/hfs_format.h.
Exits 0 when it is done, 1 when the image has no such volume, 2 on a usage error.
"""
import hashlib, struct, sys, uuid

NAME_SPACE = bytes.fromhex("B3E20F39F29211D697A400306543ECAC")      # BootX-81, bootx.tproj/fs.subproj/fs.c
LEAF, FOLDER, FILE = -1, 1, 2


def volume(f):
    """the byte at which the volume begins, and its header"""
    n, count = 1, 1
    while n <= count:
        f.seek(512 * n)
        entry = f.read(512)
        if entry[:2] != b"PM":
            break
        count, start = struct.unpack_from(">II", entry, 4)
        if entry[48:80].rstrip(b"\0") == b"Apple_HFS":
            f.seek(512 * start + 1024)
            header = f.read(512)
            if header[:2] in (b"H+", b"HX"):
                return 512 * start, header
        n += 1
    sys.exit("hfs: no HFS+ volume in an Apple_HFS partition")


def print_uuid(f):
    _, header = volume(f)
    print(str(uuid.UUID(bytes=hashlib.md5(NAME_SPACE + header[104:112]).digest(), version=3)).upper())


def set_root(f):
    start, header = volume(f)
    block = struct.unpack_from(">I", header, 40)[0]
    fork = 272                                      # HFSPlusVolumeHeader.catalogFile
    size = struct.unpack_from(">Q", header, fork)[0]
    extents = [struct.unpack_from(">II", header, fork + 16 + 8 * n) for n in range(8)]

    def place(offset):
        n = offset // block
        for first, count in extents:
            if n < count:
                return start + (first + n) * block + offset % block
            n -= count
        sys.exit("hfs: the catalog has more than 8 extents")

    f.seek(place(0))
    node = struct.unpack_from(">H", f.read(512), 14 + 18)[0]
    for offset in range(0, size, node):
        f.seek(place(offset))
        data = bytearray(f.read(node))
        if struct.unpack_from(">b", data, 8)[0] != LEAF:
            continue
        for n in range(struct.unpack_from(">H", data, 10)[0]):
            at = struct.unpack_from(">H", data, node - 2 * (n + 1))[0]
            at += 2 + struct.unpack_from(">H", data, at)[0]
            if struct.unpack_from(">H", data, at)[0] in (FOLDER, FILE):
                struct.pack_into(">II", data, at + 32, 0, 0)        # bsdInfo: ownerID, groupID
        f.seek(place(offset))
        f.write(data)


if len(sys.argv) != 3 or sys.argv[1] not in ("uuid", "root"):
    print(__doc__, file=sys.stderr)
    sys.exit(2)
with open(sys.argv[2], "rb" if sys.argv[1] == "uuid" else "r+b") as image:
    (print_uuid if sys.argv[1] == "uuid" else set_root)(image)
