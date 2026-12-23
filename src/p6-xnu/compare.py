#!/usr/bin/env python3
"""P6: sets two kernels of the same source side by side: this Mac's (src/p6-xnu/build.sh) and the one that Xcode 3.1.4 makes
in the Leopard guest (build.sh --host guest). What is compared is what the rest of the system and the kernel's own assembler
code rest on, not the code of the functions, which two compilers write differently:
  symbol   every name of mach_kernel.sys, with its section and whether it is external, private external or static
  export   the external names of mach_kernel, those of each symbol set a kernel extension links to, and the allsymbols list
  offset   every constant that genassym gives the assembler code (assym.s)
  struct   every structure, union and class in the debugging entries: its size, and each member's place and size
  size     every data object: the size of the type the compiler gave it; for one without a type "~" and the way to the next
           symbol; for a vtable that of its entries
  vtable   every entry of every vtable, by the name of the function it points to; it ends where a word points to no code
The numbers compilers append to static names and the L that gcc 4.2 marks C++'s with are taken off, objects of one name are
compared as a list; a structure without a name in the source is left out.

Usage: compare.py [--table FILE] [--all] OURS THEIRS
  OURS, THEIRS   folders with mach_kernel, mach_kernel.sys and xnu-1228.15.4.obj/ as build.sh and guest.sh leave them
  --table FILE   the reasons, in place of compare.tsv beside this file; --all: every difference is printed, not the first 20
Each line of the table is: aspect, a pattern (Python's, for the whole name), a check, the reason. A difference has a reason only
when a line's aspect and pattern fit it and the check, a function of CHECKS below, holds for that very name in these two kernels.
Prints per aspect how many there are, how many differ, how many each line explains, and those without a reason.
Exits 0 when every difference has a reason and every aspect was there to compare; 1 when not; 2 on a usage or read error.
"""
import argparse
import bisect
import collections
import glob
import multiprocessing
import os
import re
import struct
import sys

TAG = 'xnu-1228.15.4'
ASPECTS = 'symbol', 'export', 'offset', 'struct', 'size', 'vtable'
N_EXT, N_PEXT, N_TYPE, N_ABS, N_SECT = 1, 0x10, 0x0E, 2, 0x0E
NUMBER = re.compile(r'(\.\d+)+$')
STATIC = re.compile(r'^__ZZ?L(\d+)')


def plain(name):
    """without the number a compiler appends to a static name, and as gcc 4.0 spells what is static in C++: 4.2 marks it with an L"""
    name = NUMBER.sub('', name)
    m = STATIC.match(name)
    if m:
        rest = name[m.end():]
        name = '_' + rest if len(rest) == int(m[1]) else name.replace('L', '', 1)
    return name


class MachO:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = d = f.read()
        if struct.unpack_from('>II', d, 0) != (0xFEEDFACE, 18):
            raise ValueError(f'{path}: no 32-bit PowerPC Mach-O')
        self.sections, self.symbols = [], []
        at = 28
        for _ in range(struct.unpack_from('>I', d, 16)[0]):
            command, size = struct.unpack_from('>II', d, at)
            if command == 1:
                for i in range(struct.unpack_from('>I', d, at + 48)[0]):
                    s = struct.unpack_from('>16s16s7I', d, at + 56 + 68 * i)
                    self.sections.append((s[1].rstrip(b'\0').decode(), s[0].rstrip(b'\0').decode()) + s[2:])
            elif command == 2:
                table, count, strings, _ = struct.unpack_from('>4I', d, at + 8)
                for name, kind, sect, desc, value in struct.iter_unpack('>IBBHI', d[table:table + 12 * count]):
                    if not kind & 0xE0:
                        self.symbols.append((d[strings + name:d.index(b'\0', strings + name)].decode('latin-1'), kind, sect, desc, value))
            at += size

    def bytes(self, address, count):
        for _, _, start, size, offset, _, _, _, flags in self.sections:
            if start <= address < start + size and flags & 0xFF != 1:              # 1: zero fill
                return self.data[offset + address - start:offset + address - start + count]
            if start <= address < start + size:
                return bytes(count)
        raise ValueError(f'no contents at {address:#x}')

    def is_code(self, address):
        return any(start <= address < start + size and flags & 0x80000400 for _, _, start, size, _, _, _, _, flags in self.sections)

    def uses(self):
        """of an object file: (name, l s a or d) of the static data its relocations point to"""
        here = sorted((sect, value, not kind & N_EXT, n) for n, kind, sect, _, value in self.symbols if kind & N_TYPE == N_SECT)

        def name(at):
            sect = next((i + 1 for i, s in enumerate(self.sections) if s[2] <= at < s[2] + s[3]), 0)
            i = bisect.bisect_right(here, (sect, at, True, '\x7f'))
            return here[i - 1][3] if i and here[i - 1][0] == sect and here[i - 1][2] else None
        for segment, _, start, _, offset, _, table, count, flags in self.sections:
            if segment == '__DWARF':
                continue
            for i in range(count):
                a, b = struct.unpack_from('>II', self.data, table + 8 * i)
                scattered = a >> 31
                kind, at = ((a >> 24) & 15, a & 0xFFFFFF) if scattered else (b & 15, a)
                if kind not in (0, 5, 7) or not scattered and b >> 4 & 1:      # VANILLA, LO16, LO14; no external one
                    continue
                word = struct.unpack_from('>I', self.data, offset + at)[0]
                if kind == 0:
                    to, how = b if scattered else word, 'd'
                else:
                    pair = struct.unpack_from('>II', self.data, table + 8 * i + 8)
                    low = word & (0xFFFC if kind == 7 else 0xFFFF)
                    to = b if scattered else ((pair[0] & 0xFFFF) << 16) + (low - 0x10000 if low & 0x8000 else low) & 0xFFFFFFFF
                    how = 'l' if word >> 26 in (32, 34, 40, 42, 48, 50) else 's' if word >> 26 in (36, 38, 44, 52, 54) else 'a'
                n = name(to)
                if n:
                    yield n, how

    def section(self, name):
        for s in self.sections:
            if s[1] == name:
                return self.data[s[4]:s[4] + s[3]]
        return b''


def leb(d, p):
    r = s = 0
    while True:
        b = d[p]
        p += 1
        r |= (b & 127) << s
        if b < 128:
            return r, p
        s += 7

TAGS = {0x13: 'struct', 0x17: 'union', 0x02: 'class'}
ARRAY, ENUM, MEMBER, POINTER, TYPEDEF, SUBRANGE, BASE, CONST, VOLATILE, VARIABLE, INHERIT, REF, SUBPROGRAM, INLINED = \
    0x01, 0x04, 0x0D, 0x0F, 0x16, 0x21, 0x24, 0x26, 0x35, 0x34, 0x1C, 0x10, 0x2E, 0x1D
NAME, SIZE, LOW, UPPER, LOCATION, TYPE, MEMBER_AT, BITSIZE, BITOFF, SPEC, ORIGIN, DECL, INLINE, LINKAGE = \
    0x03, 0x0B, 0x11, 0x2F, 0x02, 0x49, 0x38, 0x0D, 0x0C, 0x47, 0x31, 0x3C, 0x20, 0x2007
KEEP = {NAME, SIZE, UPPER, LOCATION, TYPE, MEMBER_AT, BITSIZE, BITOFF, SPEC, ORIGIN, DECL, INLINE, LINKAGE, LOW}


def dies(dwarf):
    """offset -> (tag, parent, attributes) of all debugging entries"""
    info, abbrev, strings = (dwarf.section('__debug_' + n) for n in ('info', 'abbrev', 'str'))
    tables, found = {}, {}
    u16, u32, u64 = struct.Struct('>H').unpack_from, struct.Struct('>I').unpack_from, struct.Struct('>Q').unpack_from

    def table(at):
        t, p = {}, at
        while True:
            code, p = leb(abbrev, p)
            if not code:
                return t
            tag, p = leb(abbrev, p)
            children, p, pairs = abbrev[p], p + 1, []
            while True:
                a, p = leb(abbrev, p)
                f, p = leb(abbrev, p)
                if not a and not f:
                    break
                pairs.append((a, f))
            t[code] = tag, children, pairs
    unit = 0
    while unit < len(info):
        end = unit + 4 + u32(info, unit)[0]
        at = u32(info, unit + 6)[0]
        t = tables.get(at) or tables.setdefault(at, table(at))
        p, parents = unit + 11, [None]
        while p < end:
            here = p
            code = info[p]
            if code < 128:
                p += 1
            else:
                code, p = leb(info, p)
            if not code:
                parents.pop()
                if not parents:
                    break
                continue
            tag, children, pairs = t[code]
            got = {}
            for a, f in pairs:
                if f == 0x0E:
                    v = u32(info, p)[0]
                    p += 4
                    if a in KEEP:
                        v = strings[v:strings.index(b'\0', v)].decode('latin-1')
                elif f in (0x13, 0x01, 0x06):
                    v = u32(info, p)[0] + (unit if f == 0x13 else 0)
                    p += 4
                elif f in (0x0B, 0x0C):
                    v = info[p]
                    p += 1
                elif f == 0x05:
                    v = u16(info, p)[0]
                    p += 2
                elif f == 0x07:
                    v = u64(info, p)[0]
                    p += 8
                elif f == 0x08:
                    e = info.index(b'\0', p)
                    v = info[p:e].decode('latin-1')
                    p = e + 1
                elif f == 0x0A:
                    v = info[p + 1:p + 1 + info[p]]
                    p += 1 + info[p]
                elif f in (0x0F, 0x0D):
                    q = p
                    v, p = leb(info, p)
                    if f == 0x0D and v >> (7 * (p - q) - 1):
                        v -= 1 << (7 * (p - q))
                else:
                    raise ValueError(f'DWARF form {f:#x}')
                if a in KEEP:
                    got[a] = v
            found[here] = tag, parents[-1], got
            if children:
                parents.append(here)
        unit = end
    return found

class Kernel:
    """what is compared of one build's folder"""

    def __init__(self, folder):
        self.folder = os.path.abspath(folder)
        self.obj = f'{folder}/{TAG}.obj/RELEASE_PPC'
        self.full, self.stripped = MachO(f'{folder}/mach_kernel.sys'), MachO(f'{folder}/mach_kernel')
        self.dwarf = dies(MachO(f'{self.obj}/mach_kernel.sys.dSYM/Contents/Resources/DWARF/mach_kernel.sys'))
        self.names()
        self.entries_of_types()
        self.found = {a: getattr(self, a)() for a in ASPECTS}

    def names(self):
        self.named = collections.defaultdict(list)       # address -> names there
        self.symbols = collections.defaultdict(list)     # name -> (section, kind, address)
        for name, kind, sect, _, value in self.full.symbols:
            place = 'absolute' if kind & N_TYPE == N_ABS else ','.join(self.full.sections[sect - 1][:2]) \
                if kind & N_TYPE == N_SECT else 'undefined'
            scope = 'private' if kind & N_PEXT else 'external' if kind & N_EXT else 'static'
            self.symbols[plain(name)].append((place, scope, value))
            if place not in ('absolute', 'undefined'):
                self.named[value].append(name)
        self.order = sorted(self.named)

    def entries_of_types(self):
        self.children = collections.defaultdict(list)
        self.sizes = {a[NAME]: a[SIZE] for tag, _, a in self.dwarf.values() if tag in TAGS and NAME in a and SIZE in a}
        self.functions = {}                              # name -> 1 it has code, 2 it was put into its callers, 4 neither
        for tag, parent, a in self.dwarf.values():
            if tag in (SUBRANGE, MEMBER, INHERIT):
                self.children[parent].append((tag, parent, a))
            elif tag == SUBPROGRAM:
                origin = a
                while NAME not in origin and (SPEC in origin or ORIGIN in origin):
                    origin = self.dwarf[origin.get(SPEC, origin.get(ORIGIN))][2]
                n = origin.get(LINKAGE) or origin.get(NAME)
                if n and not a.get(DECL):
                    n = plain('_' + n)
                    self.functions[n] = self.functions.get(n, 0) | (1 if LOW in a else 2 if a.get(INLINE) in (1, 3) else 4)

    def symbol(self):
        return {n: ' '.join(sorted(f'{p}:{s}' for p, s, _ in v)) for n, v in self.symbols.items()}

    def export(self):
        """the names a kernel extension can link to: the external ones of mach_kernel, and those of each symbol set"""
        found = {f'mach_kernel:{n}': 'yes' for n, kind, *_ in self.stripped.symbols if kind & N_EXT}
        for path in glob.glob(f'{self.obj}/*.symbolset'):
            if os.path.basename(path)[0] != '.':
                for n, kind, _, _, value in MachO(path).symbols:
                    found[f'{os.path.basename(path)[:-10]}:{n}'] = f'{kind:#x}:{value:#x}'
        with open(f'{self.obj}/allsymbols') as f:
            found.update((f'allsymbols:{n}', 'yes') for n in f.read().split())
        return found

    def offset(self):
        with open(f'{self.obj}/osfmk/RELEASE/assym.s') as f:
            return dict(line.split()[1:3] for line in f if line.startswith('#define'))

    # sizes and layouts of types, from the debugging entries
    def size_of(self, at, deep=0):
        if at is None or deep > 40:
            return None
        tag, _, a = self.dwarf[at]
        if tag == ARRAY:
            size = self.size_of(a.get(TYPE), deep + 1)
            for t, _, b in self.children.get(at, ()):
                if t == SUBRANGE:
                    size = None if size is None else size * (b[UPPER] + 1) if UPPER in b else 0
            return size
        if SIZE in a:
            return a[SIZE]
        if tag in TAGS and a.get(DECL):                   # the definition stands elsewhere, under the same name
            return self.sizes.get(a.get(NAME))
        if tag in (POINTER, REF):
            return 4
        return self.size_of(a.get(TYPE), deep + 1)

    def struct(self):
        found = collections.defaultdict(set)
        for at, (tag, _, a) in self.dwarf.items():
            if tag in TAGS and a.get(NAME, '$')[0] != '$' and not a.get(DECL) and SIZE in a:
                members = []
                for t, _, b in self.children.get(at, ()):
                    if MEMBER_AT not in b and tag != 0x17:
                        continue                          # a static member
                    byte = leb(b[MEMBER_AT], 1)[0] if MEMBER_AT in b else 0
                    size = self.size_of(b.get(TYPE))
                    if BITSIZE in b:                      # its first bit, whatever unit the compiler counts it in
                        members.append((byte * 8 + b.get(BITOFF, 0), f'{b.get(NAME)}:{b[BITSIZE]}'))
                    else:
                        members.append((byte * 8, f'{"base" if t == INHERIT else b.get(NAME)}[{size}]'))
                found[f'{TAGS[tag]} {a[NAME]}'].add((a[SIZE], tuple(members)))
        return {n: ' | '.join(f'{size}: ' + ' '.join(f'{m}@{b // 8}' + (f'.{b % 8}' if b % 8 else '') for b, m in members)
                              for size, members in sorted(v)) for n, v in found.items()}

    def size(self):
        """data objects: the size of the type the compiler gave them; without a type "~" and the way to the next symbol; of a
        vtable that of its entries"""
        self.typed = typed = {}
        for tag, _, a in self.dwarf.values():
            where = a.get(LOCATION)
            if tag == VARIABLE and isinstance(where, bytes) and len(where) == 5 and where[0] == 3:
                origin = a
                while TYPE not in origin and (SPEC in origin or ORIGIN in origin):
                    origin = self.dwarf[origin.get(SPEC, origin.get(ORIGIN))][2]
                size, at = self.size_of(origin.get(TYPE)), struct.unpack('>I', where[1:])[0]
                if size is not None:
                    typed[at] = max(size, typed.get(at, 0))
        ends = sorted(set(self.named) | {s[2] + s[3] for s in self.full.sections})
        self.objects = collections.defaultdict(list)     # name -> (size, whether it is the type's, address, section)
        for n, places in self.symbols.items():
            for place, _, value in places:
                if place not in ('absolute', 'undefined') and not place.endswith(('text', 'initcode', 'interrupts')):
                    gap = ends[bisect.bisect_right(ends, value)] - value if value < ends[-1] else 0
                    if n.startswith('__ZTV'):
                        size = 4 * len(self.entries(value, gap))
                        typed[value] = size
                    self.objects[n].append((typed.get(value, gap), value in typed, value, place))
        return {n: ' '.join(sorted(('' if exact else '~') + str(size) for size, exact, *_ in v)) for n, v in self.objects.items()}

    def entries(self, at, room):
        """the words of a vtable; it ends at the first, after two of its own, that points to no code"""
        raw = self.full.bytes(at, room)
        words = struct.unpack(f'>{len(raw) // 4}I', raw[:len(raw) // 4 * 4])
        return words[:next((i for i, w in enumerate(words) if i > 1 and not self.full.is_code(w)), len(words))]

    def vtable(self):
        """the functions of each vtable, by name; a function with several names by all of them"""
        return {f'{n}[{i}]': '/'.join(sorted(plain(x) for x in self.named.get(w, [hex(w)]))) if w else '0'
                for n, objects in self.objects.items() if n.startswith('__ZTV')
                for i, w in enumerate(self.entries(objects[0][2], objects[0][0]))}

    # for the checks
    def units(self, name):
        """the source files whose debugging entries define a structure"""
        found = set()
        for tag, parent, a in self.dwarf.values():
            if tag in TAGS and SIZE in a and f'{TAGS[tag]} {a.get(NAME)}' == name:
                while parent is not None:
                    _, parent, a = self.dwarf[parent]
                found.add(a.get(NAME))
        return found

    def meaning(self, word, at=None):
        """what a word of data, which stands at `at`, is: the names or the string at the address, or a number"""
        if word in self.named and word > 0x1000:
            return '/'.join(sorted(plain(x) for x in self.named[word]))
        place = next((s for s in self.full.sections if s[2] <= word < s[2] + s[3] and word > 0x1000), None)
        if place and place[1] == '__cstring':
            return self.full.data[word - place[2] + place[4]:].split(b'\0', 1)[0]
        if place and self.full.is_code(word):             # inside a function
            before = self.order[bisect.bisect_right(self.order, word) - 1]
            return 'in ' + self.meaning(before)
        return word

    def objs(self):
        for path in glob.glob(f'{self.obj}/*/RELEASE/*.o') + glob.glob(f'{self.obj}/*/RELEASE/*.cpo'):
            with open(path, 'rb') as f:
                if f.read(4) != b'\xfe\xed\xfa\xce':
                    continue
            yield MachO(path)

    def absolutes(self):
        """the absolute external names of the components' objects"""
        if not hasattr(self, 'found_absolutes'):
            self.found_absolutes = {n for o in self.objs() for n, kind, *_ in o.symbols if kind & N_EXT and kind & N_TYPE == N_ABS}
        return self.found_absolutes

    def uses(self):
        """how the code of the components' objects uses what is static in each: name -> letters: l a load, s a store, a its
        address, d its address in data"""
        if not hasattr(self, 'used'):
            self.used = collections.defaultdict(set)
            for o in self.objs():
                for name, kind in o.uses():
                    self.used[plain(name)].add(kind)
        return self.used


# The checks: f(name, ours, theirs, a, b) with the two kernels and what each has for the name, None when it has none.
CHECKS = {}


def check(f):
    CHECKS[f.__name__] = f
    return f


@check
def hidden(name, ours, theirs, a, b):
    """a private external common that ld64 keeps private and ld_classic, which ld -static -r is there, makes external"""
    name = plain(name.split(':')[-1])
    return [s[:2] for s in ours.symbols[name]] == [('__DATA,__common', 'private')] \
        and [s[:2] for s in theirs.symbols[name]] == [('__DATA,__common', 'external')]


@check
def label(name, ours, theirs, a, b):
    """an absolute external name with an L in front: it is in the objects of both, and ld64 takes it for a local label"""
    name = name.split(':')[-1]
    return a is None and name[0] == 'L' and name in ours.absolutes() and name in theirs.absolutes()


@check
def inlined(name, ours, theirs, a, b):
    """a static function that one compiler put into its callers: its debugging entries say so"""
    lacks, has = (ours, theirs) if a is None else (theirs, ours)
    return (a is None) != (b is None) and all(s == 'static' for _, s, _ in has.symbols[name]) \
        and has.functions.get(name, 0) & 1 != 0 and lacks.functions.get(name, 0) & 2 != 0


def more(name, ours, theirs):
    """static data of which this Mac's kernel has fewer"""
    return len(ours.objects.get(name, ())) < len(theirs.objects.get(name, ())) \
        and all(s == 'static' for _, s, _ in theirs.symbols[name])


@check
def folded(name, ours, theirs, a, b):
    """static data that gcc 4.2 put into the code as a number: the reference's code at most loads it, and no data points to it"""
    return more(name, ours, theirs) and theirs.uses().get(name, set()) <= {'l'}


@check
def unwritten(name, ours, theirs, a, b):
    """the same where the reference's code also takes the address; that nothing is written through it was read in the source"""
    return more(name, ours, theirs) and theirs.uses().get(name, set()) <= {'l', 'a'}


@check
def temporary(name, ours, theirs, a, b):
    """a constant without a name in the source, from which the code fills a local structure or array"""
    return bool(re.fullmatch(r'_C|__ZZ.*E\d*C', name)) \
        and all(p.endswith(('__const', '__literal4', '__literal8')) and s == 'static' for k in (ours, theirs) for p, s, _ in k.symbols[name])


def near(one, other):
    """two sizes; the way to the next symbol is the size and up to 15 bytes to a multiple of 16"""
    (size, exact), (theirs, theirs_exact) = one, other
    return size == theirs if exact and theirs_exact else 0 <= size - theirs < 16 if theirs_exact else 0 <= theirs - size < 16 if exact \
        else abs(size - theirs) < 16


def reaches(one, other):
    """the same with any way at least as long as the size: data without a symbol can follow"""
    (size, exact), (theirs, theirs_exact) = one, other
    return exact != theirs_exact and (size <= theirs if exact else size >= theirs)


def paired(name, ours, theirs, fit):
    """as many objects in both, and one to one their sizes fit and they hold the same"""
    left = list(theirs.objects.get(name, ()))
    mine = ours.objects.get(name, ())
    for size, exact, at, _ in mine:
        for other in left:
            length = min(size, other[0])
            if fit((size, exact), other[:2]) and same(ours, at, theirs, other[2], length):
                left.remove(other)
                break
        else:
            return False
    return bool(mine) and not left


def same(ours, at, theirs, other, size):
    """the same bytes, but that a word may be the address of the same name or string"""
    a, b = ours.full.bytes(at, size), theirs.full.bytes(other, size)
    if at % 4 or other % 4:
        return a == b
    words = zip(struct.iter_unpack('>I', a[:size // 4 * 4]), struct.iter_unpack('>I', b[:size // 4 * 4]))
    return a[size // 4 * 4:] == b[size // 4 * 4:] and all(
        x == y or ours.meaning(x, at + 4 * i) == theirs.meaning(y, other + 4 * i) for i, ((x,), (y,)) in enumerate(words))


@check
def moved(name, ours, theirs, a, b):
    """the same static or external data in another section"""
    return sorted(s for _, s, _ in ours.symbols[name]) == sorted(s for _, s, _ in theirs.symbols[name]) \
        and paired(name, ours, theirs, lambda x, y: near(x, y) or reaches(x, y))


@check
def gap(name, ours, theirs, a, b):
    """the same data, of which one kernel gives no type: its way to the next symbol is that size and what alignment adds"""
    return paired(name, ours, theirs, near)


@check
def room(name, ours, theirs, a, b):
    """the same, but data without a symbol of its own follows it"""
    return paired(name, ours, theirs, lambda x, y: near(x, y) or reaches(x, y))


@check
def stamp(name, ours, theirs, a, b):
    """a string with the date, the builder's name or the folder of the build: without these it is the same"""
    texts = []
    for k in ours, theirs:
        (size, _, at, _), = k.objects[name]
        (length, _, builder, _), = k.objects['_osbuilder']
        text, builder = k.full.bytes(at, size), k.full.bytes(builder, length).rstrip(b'\0')
        text = re.sub(rb'(?<![0-9A-Za-z])' + re.escape(builder) + rb'(?![0-9A-Za-z])', b'BUILDER', text)
        text = re.sub(rb'/\S*/work/p6-xnu/[^/]+/', b'FOLDER/', text)
        texts.append(re.sub(rb'\w{3} \w{3} [ \d]\d \d\d:\d\d:\d\d \w+ \d{4}', b'DATE', text))
    return texts[0] == texts[1]


@check
def kld(name, ours, theirs, a, b):
    """a structure of libkld alone, whose debugging entries only the reference's kernel has"""
    units = theirs.units(name)
    return a is None and bool(units) and all(u and '/tools/kld/' in u for u in units)


@check
def unemitted(name, ours, theirs, a, b):
    """a structure whose definition gcc 4.0 left out of the debugging entries: they name it nowhere, or without a size"""
    return b is None and not theirs.units(name) and theirs.sizes.get(name.split(' ', 1)[1]) is None


def read_table(path, aspects=ASPECTS):
    """the lines of a table: (number, aspect, pattern, check, text)"""
    rows = []
    with open(path) as f:
        for number, line in enumerate(f, 1):
            if number > 1 and line.strip():
                aspect, pattern, name, reason = line.rstrip('\n').split('\t')
                if aspect not in aspects or name not in CHECKS or not reason:
                    raise ValueError(f'{path}:{number}: no such aspect or check, or no reason')
                rows.append((number, aspect, re.compile(pattern), CHECKS[name], f'{name}, {pattern}'))
    return rows


def compared(ours, theirs, rows, used, everything, aspects=ASPECTS, least=100):
    """prints the differences; whether each has a reason and there are more than `least` names in each aspect"""
    good = True
    for aspect in aspects:
        a, b = ours.found[aspect], theirs.found[aspect]
        differ = [n for n in sorted(a.keys() | b.keys()) if a.get(n) != b.get(n)]
        explained, bare = collections.Counter(), []
        for n in differ:
            for number, of, pattern, holds, _ in rows:
                if of == aspect and pattern.fullmatch(n) and holds(n, ours, theirs, a.get(n), b.get(n)):
                    explained[number] += 1
                    break
            else:
                bare.append(n)
        used += explained
        good &= not bare and len(a) > least and len(b) > least
        print(f'{aspect}: {len(a)} and {len(b)}, {len(differ)} differ, {len(bare)} without a reason')
        for number, of, _, _, text in rows:
            if explained[number]:
                print(f'  {explained[number]:5} {text}')
        for n in bare if everything else bare[:20]:
            print(f'  ? {n}: {a.get(n, "none")} <> {b.get(n, "none")}')
        if len(bare) > 20 and not everything:
            print(f'  ? and {len(bare) - 20} more')
    return good


def tell_idle(rows, used):
    idle = [text for number, _, _, _, text in rows if not used[number]]
    if idle:
        print('lines of the table that explain nothing here: ' + '; '.join(idle))


def arguments(table):
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument('--table', default=table)
    parser.add_argument('--all', action='store_true')
    parser.add_argument('folders', nargs=2)
    return parser.parse_args()


def main():
    try:
        args = arguments(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'compare.tsv'))
    except SystemExit:
        return 2
    try:
        rows = read_table(args.table)
        with multiprocessing.get_context('fork').Pool(2) as pool:
            ours, theirs = pool.map(Kernel, args.folders)
    except (OSError, ValueError, IndexError, KeyError, struct.error) as e:
        print(f'compare: {e}', file=sys.stderr)
        return 2
    used = collections.Counter()
    good = compared(ours, theirs, rows, used, args.all)
    tell_idle(rows, used)
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
