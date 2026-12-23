#!/usr/bin/env python3
"""Writes a linked ELF file of 64-bit little-endian PowerPC as a Mach-O executable, the form xnu expects of its own file.

Usage: machofile.py <elf> <mach-o>

Each allocated ELF section must be named "__SEG,__sect", as layout.py's script does (the linker leaves the mark
"allocated" off one that is only named and holds nothing), and becomes that section at the same
address; a segment runs from its first section to the next segment's page, __TEXT from the header on. The bytes are
copied as they are: the ELF is linked at a fixed address and holds no relocation left to do. Symbols get the underscore
that C names have in Mach-O, but for the section$start$ kind, whose names the source gives whole.
The records and their numbers are those of xnu's EXTERNAL_HEADERS/mach-o/loader.h and nlist.h and osfmk/mach/machine.h
and osfmk/mach/vm_prot.h.
What is lost: an ELF symbol's st_other, which tells a function's second entry behind the two instructions that make r2.
"""
import collections
import hashlib
import re
import struct
import sys

SEGMENT_ALIGN = 0x10000
R, W, X = 1, 2, 4                               # VM_PROT_READ, _WRITE, _EXECUTE
# segprot in LDFLAGS_KERNEL_GENARM64 and LDFLAGS_KERNEL_SEGARM64; the others are data
PROTECTIONS = {'__TEXT': R, '__DATA_CONST': R, '__TEXT_EXEC': R | X, '__KLD': R | X, '__LINKEDIT': R}
MH_MAGIC_64, MH_EXECUTE, MH_NOUNDEFS = 0xfeedfacf, 2, 1
CPU_TYPE_POWERPC64, CPU_SUBTYPE_POWERPC_ALL = 18 | 0x01000000, 0
LC_SYMTAB, LC_SEGMENT_64, LC_UUID, LC_MAIN = 0x2, 0x19, 0x1b, 0x28 | 0x80000000
S_ZEROFILL, S_CSTRING_LITERALS, S_MOD_INIT_FUNC_POINTERS = 0x1, 0x2, 0x9
S_ATTR_PURE_INSTRUCTIONS, S_ATTR_SOME_INSTRUCTIONS = 0x80000000, 0x400
N_EXT, N_ABS, N_SECT = 0x1, 0x2, 0xe
SHF_ALLOC, SHF_EXECINSTR, SHT_SYMTAB, SHT_NOBITS, SHN_ABS = 2, 4, 2, 8, 0xfff1

Section = collections.namedtuple('Section', 'name type flags addr offset size link info align entsize')


def up(value, align):
    return (value + align - 1) & -align


def text(table, at):
    return table[at:table.index(b'\0', at)].decode()


def read_elf(data):
    if data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<HH', data, 16) != (2, 21):
        raise SystemExit('machofile.py: not a linked little-endian ELF file of 64-bit PowerPC')
    entry, _, shoff = struct.unpack_from('<QQQ', data, 24)
    _, count, names = struct.unpack_from('<HHH', data, 58)
    raw = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + 64 * i) for i in range(count)]
    table = data[raw[names][4]:raw[names][4] + raw[names][5]]
    return entry, [Section(text(table, r[0]), *r[1:]) for r in raw]


def symbols(data, sections):
    table = next(s for s in sections if s.type == SHT_SYMTAB)
    names = data[sections[table.link].offset:][:sections[table.link].size]
    for i in range(1, table.size // 24):
        name, info, _, shndx, value, _ = struct.unpack_from('<IBBHQQ', data, table.offset + 24 * i)
        name = text(names, name)
        if name and info & 15 not in (3, 4):    # STT_SECTION, STT_FILE
            if shndx == 0:
                raise SystemExit(f'machofile.py: {name} is undefined')
            yield name, info >> 4 != 0, shndx, value


def main():
    data = open(sys.argv[1], 'rb').read()
    entry, elf = read_elf(data)
    segments, number = collections.OrderedDict(), {}
    for i, s in sorted(((i, s) for i, s in enumerate(elf)
                        if s.flags & SHF_ALLOC or s.name.startswith('__')), key=lambda p: (p[1].addr, p[0])):
        m = re.fullmatch(r'(__\w{1,14}),(__\w{1,14})', s.name)
        if not m:
            raise SystemExit(f'machofile.py: section {s.name!r} has no Mach-O name')
        segments.setdefault(m.group(1), []).append((i, m.group(2), s))
        number[i] = len(number) + 1
    if list(segments)[0] != '__TEXT':
        raise SystemExit('machofile.py: __TEXT is not the first segment')
    if len({i for g in segments.values() for i, _, _ in g}) != len(number) or len(number) > 255:
        raise SystemExit('machofile.py: more sections than a symbol can name')
    syms = list(symbols(data, elf))
    base = next(v for n, _, _, v in syms if n == '_mh_execute_header')

    commands = 72 * (len(segments) + 1) + 80 * len(number) + 24 + 24 + 24
    if 32 + commands > segments['__TEXT'][0][2].addr - base:
        raise SystemExit('machofile.py: no room for the load commands before the first section')
    out, load, entry_offset, end = bytearray(32 + commands), b'', None, base
    for seg, members in segments.items():
        start = base if seg == '__TEXT' else members[0][2].addr & -SEGMENT_ALIGN
        if start < end:
            raise SystemExit(f'machofile.py: {seg} begins inside the segment before it')
        stop = max(s.addr + s.size for _, _, s in members)
        fileoff = 0 if seg == '__TEXT' else up(len(out), SEGMENT_ALIGN)
        filled = [s for _, _, s in members if s.type != SHT_NOBITS]
        filesize = max((s.addr + s.size - start for s in filled), default=0)
        out.extend(bytes(max(0, fileoff + filesize - len(out))))
        records = b''
        for _, sect, s in members:
            kind, offset = 0, fileoff + s.addr - start
            if s.type == SHT_NOBITS:
                kind, offset = S_ZEROFILL, 0
                if s.size and s.addr - start < filesize:
                    raise SystemExit(f'machofile.py: {s.name} holds no bytes but stands before sections that do')
            else:
                out[offset:offset + s.size] = data[s.offset:s.offset + s.size]
                kind = {'__cstring': S_CSTRING_LITERALS, '__mod_init_func': S_MOD_INIT_FUNC_POINTERS}.get(sect, 0)
            if s.flags & SHF_EXECINSTR:
                kind |= S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS
            if s.addr <= entry < s.addr + s.size:
                entry_offset = offset + entry - s.addr
            records += struct.pack('<16s16sQQIIIIIIII', sect.encode(), seg.encode(), s.addr, s.size, offset,
                                   max(s.align, 1).bit_length() - 1, 0, 0, kind, 0, 0, 0)
        end = up(stop, SEGMENT_ALIGN)
        prot = PROTECTIONS.get(seg, R | W)
        load += struct.pack('<II16sQQQQIIII', LC_SEGMENT_64, 72 + len(records), seg.encode(), start, end - start, fileoff,
                            filesize, prot, prot, len(members), 0) + records

    strings, table = bytearray(b' \0'), b''
    syms.sort(key=lambda s: (s[1], s[3], s[0]))
    for name, external, shndx, value in syms:
        name = name if re.match(r'(section|segment)\$(start|end)\$', name) else '_' + name
        sect = number.get(shndx, 0)
        if name == '__mh_execute_header':
            sect = 1
        if not sect and shndx != SHN_ABS:
            raise SystemExit(f'machofile.py: {name} is in a section that is not laid out')
        kind = (N_SECT if sect else N_ABS) | (N_EXT if external else 0)
        table += struct.pack('<IBBHQ', len(strings), kind, sect, 0, value)
        strings += name.encode() + b'\0'
    strings += bytes(-len(strings) % 8)
    linkedit = up(len(out), SEGMENT_ALIGN)
    out.extend(bytes(linkedit - len(out)))
    out += table + strings
    size = len(table) + len(strings)
    load += struct.pack('<II16sQQQQIIII', LC_SEGMENT_64, 72, b'__LINKEDIT', end, up(size, SEGMENT_ALIGN), linkedit, size,
                        PROTECTIONS['__LINKEDIT'], PROTECTIONS['__LINKEDIT'], 0, 0)
    load += struct.pack('<IIIIII', LC_SYMTAB, 24, linkedit, len(syms), linkedit + len(table), len(strings))
    load += struct.pack('<II16s', LC_UUID, 24, hashlib.sha256(data).digest()[:16])
    load += struct.pack('<IIQQ', LC_MAIN, 24, entry_offset, 0)
    assert len(load) == commands
    out[:32 + commands] = struct.pack('<IIIIIIII', MH_MAGIC_64, CPU_TYPE_POWERPC64, CPU_SUBTYPE_POWERPC_ALL, MH_EXECUTE,
                                      len(segments) + 4, commands, MH_NOUNDEFS, 0) + load
    with open(sys.argv[2], 'wb') as f:
        f.write(out)


main()
