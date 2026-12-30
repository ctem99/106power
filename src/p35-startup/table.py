#!/usr/bin/env python3
"""The partition tables of the startup disk, read and written in image files.

  table.py volume <first sectors> <sectors>    where the Mac OS X volume lies on a disk of <sectors> sectors, whose first ones (34 or
                                               more) are in the file <first sectors>: an Apple partition map or a GUID table with one
                                               partition for HFS+. Prints its first sector and its length
  table.py write <image> <startup> <volume>    writes a GUID partition table into the raw image <image>, made as long as it needs:
                                               the startup partition of <startup> sectors and one for HFS+ of <volume> sectors.
                                               Prints the first sector of each
  table.py read <image>                        reads the GUID table of a raw image and its copy at the end, compares their sums, and
                                               prints the first sector and the length of the startup partition and of the HFS+ one,
                                               and the UUID of the HFS+ one
  table.py grow <image> <sectors>              makes a raw image with a whole table that long: the copy of the table goes to the new end.
                                               The partitions stay as they are. Prints nothing

Sectors have 512 bytes. The startup partition has the type Apple's own GUID disks have at their start, EFI System: Mac OS X does not show
such a one on the desktop, and petitboot's Linux looks at what is in a partition, not at its type.
Exits 0, 1 when the table is missing, damaged or not of this kind, 2 on a usage error.
"""
import os
import struct
import sys
import uuid
import zlib

SECTOR = 512
ENTRIES, ENTRY = 128, 128
FIRST = 34                      # the first sector behind the protective MBR, the header and the entries
ALIGN = 2048                    # partitions start on whole MiB
STARTUP = uuid.UUID('C12A7328-F81F-11D2-BA4B-00A0C93EC93B')
HFS = uuid.UUID('48465300-0000-11AA-AA11-00306543ECAC')
HEADER = '<8sIIIIQQQQ16sQIII'   # 92 bytes: signature, revision, length, sum, 0, here, the other, first, last, disk, entries, number, size, sum


def fail(why):
    sys.exit(f'table: {why}')


def header(sector, where):
    """The fields of a GUID table's header, its own sum checked."""
    if len(sector) < SECTOR or sector[:8] != b'EFI PART':
        fail(f'no GUID partition table at sector {where}')
    f = struct.unpack_from(HEADER, sector)
    if f[2] != 92 or zlib.crc32(sector[:16] + bytes(4) + sector[20:92]) != f[3] or f[5] != where:
        fail(f'the GUID partition table at sector {where} is damaged')
    if (f[11], f[12]) != (ENTRIES, ENTRY):
        fail(f'the GUID partition table has {f[11]} entries of {f[12]} bytes, not {ENTRIES} of {ENTRY}')
    return f


def partitions(entries, f):
    if len(entries) != ENTRIES * ENTRY or zlib.crc32(entries) != f[13]:
        fail('the entries of the GUID partition table are damaged')
    found = []
    for i in range(0, len(entries), ENTRY):
        kind, own, first, last = struct.unpack_from('<16s16sQQ', entries, i)
        if any(kind):
            found.append((uuid.UUID(bytes_le=kind), first, last - first + 1, uuid.UUID(bytes_le=own)))
    return found


def only(found, kind, what):
    those = [p[1:] for p in found if p[0] == kind]
    if len(those) != 1:
        fail(f'{len(those)} partitions for {what}, not one')
    return those[0]


def volume(name, sectors):
    head = open(name, 'rb').read()
    if head[:2] == b'ER' and head[SECTOR:SECTOR + 2] == b'PM':
        if struct.unpack_from('>H', head, 2)[0] != SECTOR:
            fail('an Apple partition map with sectors of another size than 512')
        found = []
        for i in range(1, struct.unpack_from('>I', head, SECTOR + 4)[0] + 1):
            entry = head[i * SECTOR:(i + 1) * SECTOR]
            if entry[:2] != b'PM':
                fail(f'entry {i} of the Apple partition map cannot be read')
            first, count = struct.unpack_from('>II', entry, 8)
            found.append((entry[48:80].split(b'\0')[0], first, count))
        first, count = only(found, b'Apple_HFS', 'HFS+')
    else:
        f = header(head[SECTOR:2 * SECTOR], 1)
        first, count, _ = only(partitions(head[2 * SECTOR:FIRST * SECTOR], f), HFS, 'HFS+')
    if first + count > sectors:
        fail(f'the volume ends at sector {first + count}, the disk at {sectors}: it is cut short')
    print(first, count)


def write(name, startup, size):
    first = [ALIGN, -(-(ALIGN + startup) // ALIGN) * ALIGN]
    last = -(-(first[1] + size + FIRST - 1) // ALIGN) * ALIGN - 1      # the disk's last sector, in which the copy of the header is
    entries = b''
    for kind, label, at, count in ((STARTUP, 'startup', first[0], startup), (HFS, 'Mac OS X', first[1], size)):
        entries += struct.pack('<16s16sQQQ72s', kind.bytes_le, uuid.uuid4().bytes_le, at, at + count - 1, 0, label.encode('utf-16-le'))
    entries = entries.ljust(ENTRIES * ENTRY, b'\0')
    disk = uuid.uuid4().bytes_le

    def head(here, other, at):
        fields = [b'EFI PART', 0x10000, 92, 0, 0, here, other, FIRST, last - 33, disk, at, ENTRIES, ENTRY, zlib.crc32(entries)]
        fields[3] = zlib.crc32(struct.pack(HEADER, *fields))
        return struct.pack(HEADER, *fields).ljust(SECTOR, b'\0')

    mbr = bytes(446) + struct.pack('<B3sB3sII', 0, b'\0\2\0', 0xee, b'\xff\xff\xff', 1, min(last, 0xffffffff)) + bytes(48) + b'\x55\xaa'
    fd = os.open(name, os.O_RDWR)
    os.ftruncate(fd, (last + 1) * SECTOR)
    os.pwrite(fd, entries + head(last, 1, last - 32), (last - 32) * SECTOR)
    os.pwrite(fd, mbr + head(1, last, 2) + entries, 0)
    os.close(fd)
    print(*first)


def read(name, told=True):
    with open(name, 'rb') as disk:
        end = disk.seek(0, 2) // SECTOR
        disk.seek(0)
        head = disk.read(FIRST * SECTOR)
        f = header(head[SECTOR:2 * SECTOR], 1)
        found = partitions(head[2 * SECTOR:], f)
        if f[6] != end - 1:
            fail(f'the disk has {end} sectors, its table is for {f[6] + 1}' + (': it is cut short' if end <= f[6] else ''))
        disk.seek((end - 33) * SECTOR)
        tail = disk.read(33 * SECTOR)
    if partitions(tail[:-SECTOR], header(tail[-SECTOR:], end - 1)) != found:
        fail('the GUID partition table and its copy at the end of the disk differ')
    first, count, own = only(found, HFS, 'HFS+')
    startup = only(found, STARTUP, 'the startup sets')[:2]
    if told:
        print(*startup, first, count, str(own).upper())


def grow(name, sectors):
    read(name, False)
    with open(name, 'r+b') as disk:
        disk.seek(0, 2)
        old, last = disk.tell() // SECTOR - 1, sectors - 1
        if last < old:
            fail(f'the disk has {old + 1} sectors and is not made shorter')
        disk.seek(0)
        mbr = bytearray(disk.read(SECTOR))
        fields = list(header(disk.read(SECTOR), 1))
        entries = disk.read(ENTRIES * ENTRY)

        def head(here, other, at):
            fields[3], fields[5], fields[6], fields[8], fields[10] = 0, here, other, last - 33, at
            fields[3] = zlib.crc32(struct.pack(HEADER, *fields))
            return struct.pack(HEADER, *fields).ljust(SECTOR, b'\0')

        disk.truncate(sectors * SECTOR)
        disk.seek((last - 32) * SECTOR)
        disk.write(entries + head(last, 1, last - 32))
        disk.flush()
        os.fsync(disk.fileno())
        if last - 32 > old:                                 # the copy at the old end, once the new one is there
            disk.seek((old - 32) * SECTOR)
            disk.write(bytes(33 * SECTOR))
        struct.pack_into('<I', mbr, 446 + 12, min(last, 0xffffffff))
        disk.seek(0)
        disk.write(bytes(mbr) + head(1, last, 2))
    read(name, False)


def main():
    a = sys.argv[1:]
    try:
        if len(a) == 3 and a[0] == 'volume':
            volume(a[1], int(a[2]))
        elif len(a) == 4 and a[0] == 'write':
            write(a[1], int(a[2]), int(a[3]))
        elif len(a) == 3 and a[0] == 'grow':
            grow(a[1], int(a[2]))
        elif len(a) == 2 and a[0] == 'read':
            read(a[1])
        else:
            sys.stderr.write(__doc__)
            sys.exit(2)
    except OSError as e:
        fail(e)


main()
