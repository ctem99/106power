#!/usr/bin/env python3
"""Counts the 32-byte dcbz in the ppc and ppc64 programs and libraries of folders and Apple installer packages.

usage: dcbz_scan.py [--places] <folder, package or Mach-O file>...

A folder is walked, and every flat package (.pkg, a xar with a gzipped cpio Payload) in it is read in place, without unpacking it.
Taken are the Mach-O slices that are programs, libraries, bundles or the dynamic linker; the kernel and its extensions are not,
and of two equal slices one is counted.

One line for each slice that has any, tab-separated: slice, the counts, its file. The counts:
  dcbz   words of the 32-byte form (0x7c0007ec with any ra and rb) in sections that hold instructions
  pages  4 KB pages those words are in: each is a page that patches/0402 gives a twin
  like   the same words elsewhere in a segment that is mapped executable: data, or code in a section not marked so; in a page
         of which something is executed the kernel changes them too, for who executes the page
  long   dcbzl, the 128-byte form (bit 10 set), in sections that hold instructions
  taken  words anywhere in an executable segment that already look like the replacement (0x140007ec with any ra and rb)
Then the sums and the number of slices read. --places adds the address and the word of every dcbz, like and taken.

Exit status 0 when every file was read, whatever was found; 2 for a usage or read error, which is named.
"""
import gzip
import hashlib
import os
import re
import struct
import sys
import zlib
import xml.etree.ElementTree as xml

THIRD = b''.join(b'\\x%02x' % n for n in range(7, 256, 8))      # rb's low five bits and the 7 of 0x7ec
SHORT = re.compile(rb'(?=\x7c[\x00-\x1f][' + THIRD + rb']\xec)', re.S)
LONG = re.compile(rb'(?=\x7c[\x20-\x3f][' + THIRD + rb']\xec)', re.S)
TAKEN = re.compile(rb'(?=\x14[\x00-\x1f][' + THIRD + rb']\xec)', re.S)
CPU = {18: 'ppc', 0x1000012: 'ppc64'}
TYPES = (2, 6, 7, 8)            # MH_EXECUTE, MH_DYLIB, MH_DYLINKER, MH_BUNDLE (mach-o/loader.h)
CODE = 0x80000400               # S_ATTR_PURE_INSTRUCTIONS, S_ATTR_SOME_INSTRUCTIONS
MAGIC = (b'\xca\xfe\xba\xbe', b'\xfe\xed\xfa\xce', b'\xfe\xed\xfa\xcf')
NAMES = ('dcbz', 'pages', 'like', 'long', 'taken')


def slices(data):
    if data[:4] == MAGIC[0]:
        count = struct.unpack_from('>I', data, 4)[0]
        if count > 20:          # a Java class has the same magic and its version here
            return
        for i in range(count):
            cpu, _, offset, size, _ = struct.unpack_from('>5I', data, 8 + 20 * i)
            if cpu in CPU:
                yield data[offset:offset + size]
    elif data[:4] in MAGIC:
        yield data


def words(pattern, data, start, end, address):
    for m in pattern.finditer(data, start, end):
        if (address + m.start() - start) % 4 == 0 and m.start() + 4 <= end:
            yield address + m.start() - start, struct.unpack_from('>I', data, m.start())[0]


def scan(data):
    """A slice's name and the places of its dcbz, like, long and taken; None when it is not one of the kinds asked for."""
    wide = data[:4] == MAGIC[2]
    if len(data) < 32:
        return None
    cpu, _, kind, count = struct.unpack_from('>4I', data, 4)
    if cpu not in CPU or kind not in TYPES:
        return None
    at, found = 32 if wide else 28, {'dcbz': [], 'like': [], 'long': [], 'taken': []}
    for _ in range(count):
        command, size = struct.unpack_from('>2I', data, at)
        if command == (0x19 if wide else 1):
            if wide:
                address, _, offset, length, _, protection, sections = struct.unpack_from('>4Q2iI', data, at + 24)
            else:
                address, _, offset, length, _, protection, sections = struct.unpack_from('>4I2iI', data, at + 24)
            if protection & 4:
                spans, where = [], at + (72 if wide else 56)
                for _ in range(sections):
                    start, long, place = struct.unpack_from('>2QI' if wide else '>3I', data, where + 32)
                    flags = struct.unpack_from('>I', data, where + (64 if wide else 56))[0]
                    if flags & CODE and place:
                        spans.append((start, start + long))
                    where += 80 if wide else 68
                end = min(offset + length, len(data))
                for name, pattern in (('dcbz', SHORT), ('long', LONG), ('taken', TAKEN)):
                    for place in words(pattern, data, offset, end, address):
                        inside = any(a <= place[0] < b for a, b in spans)
                        if name == 'taken' or inside:
                            found[name].append(place)
                        elif name == 'dcbz':
                            found['like'].append(place)
        at += size
    return CPU[cpu], found


class Part:
    """A piece of an open file, read from its start on."""
    def __init__(self, file, start, size):
        self.file, self.left = file, size
        file.seek(start)

    def read(self, size=-1):
        size = self.left if size < 0 else min(size, self.left)
        self.left -= size
        return self.file.read(size)


def package(path):
    """The files of a flat package's Payload: name, content (of one that begins as a Mach-O, else empty)."""
    with open(path, 'rb') as f:
        head = f.read(28)
        if head[:4] != b'xar!':
            return
        size, _, packed = struct.unpack_from('>HHQ', head, 4)
        f.seek(size)
        table = xml.fromstring(zlib.decompress(f.read(packed)))
        for item in table.iter('file'):
            if item.findtext('name') != 'Payload' or item.find('data') is None:
                continue
            part = Part(f, size + packed + int(item.findtext('data/offset')), int(item.findtext('data/length')))
            stream = gzip.GzipFile(fileobj=part)
            while True:
                head = stream.read(76)
                if head[:6] != b'070707':
                    raise ValueError('%s: the Payload is no cpio of the old character form' % path)
                name = stream.read(int(head[59:65], 8))[:-1].decode('utf-8', 'replace')
                length = int(head[65:76], 8)
                if name == 'TRAILER!!!':
                    break
                begin = stream.read(min(4, length))
                rest = length - len(begin)
                if begin in MAGIC:
                    yield name, begin + stream.read(rest)
                else:
                    while rest:
                        rest -= len(stream.read(min(rest, 1 << 20))) or rest


def files(path):
    if os.path.isdir(path):
        for folder, below, names in os.walk(path, onerror=lambda e: sys.stderr.write('dcbz_scan: passed over: %s\n' % e)):
            below.sort()
            for name in sorted(names):
                yield from files(os.path.join(folder, name))
    elif os.path.isfile(path) and not os.path.islink(path):
        with open(path, 'rb') as f:
            begin = f.read(4)
            data = begin + f.read() if begin in MAGIC else b''
        if begin == b'xar!':
            for name, data in package(path):
                yield '%s: %s' % (os.path.basename(path), name), data
        elif data:
            yield path, data


def main():
    arguments = sys.argv[1:]
    places = '--places' in arguments
    arguments = [a for a in arguments if a != '--places']
    if not arguments or arguments[0].startswith('-'):
        sys.stderr.write(__doc__)
        return 2
    seen, total, having = {}, {c: dict.fromkeys(NAMES, 0) for c in CPU.values()}, {c: 0 for c in CPU.values()}
    read = {c: 0 for c in CPU.values()}
    print('slice\t%s\tfile' % '\t'.join(NAMES))
    for argument in arguments:
        if not os.path.exists(argument):
            raise OSError('%s: not there' % argument)
        for name, data in files(argument):
            if os.path.basename(name).startswith('mach_kernel'):
                continue
            for one in slices(data):
                mark = hashlib.sha256(one).digest()
                if mark in seen:
                    continue
                seen[mark] = True
                got = scan(one)
                if not got:
                    continue
                cpu, found = got
                read[cpu] += 1
                counts = {n: len(found[n]) for n in found}
                counts['pages'] = len({a >> 12 for a, _ in found['dcbz']})
                for n in NAMES:
                    total[cpu][n] += counts[n]
                having[cpu] += counts['dcbz'] > 0
                if any(counts.values()):
                    print('%s\t%s\t%s' % (cpu, '\t'.join(str(counts[n]) for n in NAMES), name))
                    if places:
                        for n in ('dcbz', 'like', 'taken'):
                            for address, word in found[n]:
                                print('\t%s\t0x%x\t0x%08x' % (n, address, word))
    for cpu in read:
        print('%s\t%s\tsum of %d slices, %d with a dcbz' % (cpu, '\t'.join(str(total[cpu][n]) for n in NAMES), read[cpu], having[cpu]))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, struct.error, zlib.error, xml.ParseError) as e:
        sys.stderr.write('dcbz_scan: %s\n' % e)
        sys.exit(2)
