#!/usr/bin/env python3
"""Lists the instructions of a PowerPC kernel or kernel extension that POWER8 takes differently from the 970.

usage: p8scan.py [--class NAME,...] [--arch ppc|ppc64] [--data SYMBOL,...] [--counts] <Mach-O file>...

The classes, with what each processor does and the page that says so, are in p8scan.tsv beside this file. Files are
Mach-O, thin or fat, 32-bit ppc and 64-bit ppc64; of a fat file every ppc slice is read, or the one --arch names.

One line for each place, tab-separated: slice, class, address, word, instruction, routine, and where the routine has no
symbol, the symbols it is entered from. A routine is named by the last symbol at or before the place (several symbols of
one address joined by /). A place that another symbol's code calls or jumps to and that has no symbol of its own begins
a routine too, named symbol+offset: the ml_phys routines of xnu keep their HID4 writes in two such. A routine of xnu's
commpage is named by its descriptor, which stands behind it (osfmk/ppc/commpage/commpage.h, COMMPAGE_DESCRIPTOR).
Then the counts for each class and form. --counts leaves the places out.

Code only. Sections: those whose flags say instructions, those with the names xnu gives its code, whose flags do not
say it (__text, initcode, __interrupts), and any other that code already read jumps into. Data in them: a word is data
when no path from a symbol or a branch leads to it and the words around it, up to the next symbol or the next
instruction that never goes on, hold one that no PowerPC has (primary opcode 0, 1, 5, 6, 9 or 22; ISA 2.07B p. 1372),
zeros that fill up the space before an aligned address left aside; or when it belongs to a symbol --data names. A word that would be listed but is data is shown with the class "data" and
not counted, so that nothing goes unseen.

What the list does not say is whether POWER8 gets to a place: code for the G3 and G4 behind a test of the processor's
features is listed too.

Exit status 0 when every file was read, whatever was found; 2 for a usage or read error, which is named.
"""
import argparse
import bisect
import os
import struct
import sys

CODE_NAMES = {'__text', 'initcode', '__interrupts'}
CPUS = {18: 'ppc', 0x01000012: 'ppc64'}
NO_INSTRUCTION = {0, 1, 5, 6, 9, 22}


class Unreadable(Exception):
    pass


def spr_of(word):
    return word >> 16 & 31 | (word >> 11 & 31) << 5


class Form:
    """a line of p8scan.tsv"""

    def __init__(self, fields):
        self.cls, self.name, match, self.effect = fields[:4]
        self.sprs = None
        if '/' in match:
            self.value, self.mask = (int(x, 16) for x in match.split('/'))
            if self.value & ~self.mask:
                raise Unreadable('p8scan.tsv: %s has bits outside its mask' % match)
            return
        moves, _, numbers = match.partition(' ')
        self.moves = {{'mfspr': 0x7C0002A6, 'mtspr': 0x7C0003A6}[m] for m in moves.split(',')}
        self.but = numbers.startswith('none of ')
        self.sprs = {int(n) for n in numbers.replace('none of ', '').split(',')}

    def fits(self, word):
        if self.sprs is None:
            return word & self.mask == self.value
        return word & 0xFC0007FE in self.moves and (spr_of(word) in self.sprs) != self.but


def table(path):
    with open(path, encoding='utf-8') as f:
        lines = [l.rstrip('\n').split('\t') for l in f if l.strip() and not l.startswith('#')]
    for l in lines:
        if len(l) != 8 or not all(l):
            raise Unreadable('%s: not eight filled columns: %s' % (path, l))
    return [Form(l) for l in lines[1:]]


def text(form, word):
    """the instruction as an assembler writes it, with its operands"""
    d, a, b = word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
    if form.sprs is not None:
        name = form.name.split()[-1]
        reg = '%s(%d)' % (name, spr_of(word)) if name not in ('spr', 'new') else str(spr_of(word))
        return 'mtspr %s,r%d' % (reg, d) if word & 0x100 else 'mfspr r%d,%s' % (d, reg)
    name = form.name.split()[0]
    if name in ('tlbie', 'tlbiel', 'tlbld', 'tlbli'):
        return '%s r%d%s' % (name, b, ',1' if form.name.endswith('L=1') else '')
    if name in ('dcbz', 'dcba', 'dcbi'):
        return '%s %s,r%d' % (name, 'r%d' % a if a else '0', b)
    if name in ('eciwx', 'ecowx'):
        return '%s r%d,%s,r%d' % (name, d, 'r%d' % a if a else '0', b)
    if name in ('dst', 'dstst'):
        return '%s r%d,r%d,%d' % (name, a, b, d & 3)
    if name == 'dss':
        return 'dssall' if d & 16 else 'dss %d' % (d & 3)
    if name == 'or':
        return 'or r%d,r%d,r%d' % (a, d, b)
    if name in ('slbmte', 'slbmfev', 'slbmfee', 'mtsrdin'):
        return '%s r%d,r%d' % (name, d, b)
    if name == 'mtsrd':
        return 'mtsrd %d,r%d' % (a & 15, d)
    if name in ('fctiw', 'fctiwz'):
        return '%s%s f%d,f%d' % (name, '.' if word & 1 else '', d, b)
    if name == 'mffs':
        return 'mffs%s f%d' % ('.' if word & 1 else '', d)
    if name == 'mfocrf':
        return 'mfocrf r%d,0x%02x' % (d, word >> 12 & 0xFF)
    if name == 'mcrxr':
        return 'mcrxr cr%d' % (d >> 2)
    return name


class Section:
    def __init__(self, segment, name, addr, size, offset, flags, image, relocations):
        self.segment, self.name, self.addr, self.flags = segment, name, addr, flags
        self.relocations = relocations
        # zero-fill sections hold nothing in the file
        data = b'' if flags & 0xFF in (1, 0xC, 0x12) else image[offset:offset + size]
        if data and len(data) != size:
            raise Unreadable('section %s,%s ends outside the file' % (segment, name))
        self.size = len(data) & ~3
        self.words = struct.unpack('>%dI' % (self.size // 4), data[:self.size])

    def code(self):
        return bool(self.words) and (bool(self.flags & 0x80000400) or self.name in CODE_NAMES)


class Slice:
    """one ppc or ppc64 Mach-O: its sections and symbols"""

    def __init__(self, image):
        magic = struct.unpack_from('>I', image)[0] if len(image) >= 28 else 0
        if magic not in (0xFEEDFACE, 0xFEEDFACF):
            raise Unreadable('not a big-endian Mach-O (magic 0x%08x)' % magic)
        wide = magic == 0xFEEDFACF
        cpu, _, _, ncmds = struct.unpack_from('>4I', image, 4)
        if CPUS.get(cpu) != ('ppc64' if wide else 'ppc'):
            raise Unreadable('cputype 0x%x is not PowerPC' % cpu)
        self.arch, self.sections, self.symbols, self.entry = CPUS[cpu], [], {}, []
        external, symtab = set(), None
        off = 32 if wide else 28
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('>II', image, off)
            if size < 8:
                raise Unreadable('load command of %d bytes at %d' % (size, off))
            if cmd == (0x19 if wide else 1):                    # LC_SEGMENT_64, LC_SEGMENT
                nsects = struct.unpack_from('>I', image, off + (64 if wide else 48))[0]
                at = off + (72 if wide else 56)
                for _ in range(nsects):
                    sect, segment = (image[at + i:at + i + 16].rstrip(b'\0').decode('latin-1') for i in (0, 16))
                    addr, length = struct.unpack_from('>QQ' if wide else '>II', image, at + 32)
                    offset, _, reloff, nreloc, flags = struct.unpack_from('>5I', image, at + (48 if wide else 40))
                    self.sections.append(Section(segment, sect, addr, length, offset, flags, image,
                                                 self.external_branches(image, reloff, nreloc, addr)))
                    at += 80 if wide else 68
            elif cmd == 2:                                      # LC_SYMTAB
                symtab = struct.unpack_from('>4I', image, off + 8)
            elif cmd == 0xB:                                    # LC_DYSYMTAB: extreloff, nextrel
                external = self.external_branches(image, *struct.unpack_from('>II', image, off + 64), 0)
            elif cmd == 5:                                      # LC_UNIXTHREAD: srr0 comes first
                self.entry.append(struct.unpack_from('>Q' if wide else '>I', image, off + 16)[0])
            off += size
        for s in self.sections:
            s.relocations |= external
        if symtab:
            symoff, nsyms, stroff, _ = symtab
            for i in range(nsyms):
                strx, kind, _, _, value = struct.unpack_from('>IBBHQ' if wide else '>IBBHI', image,
                                                             symoff + (16 if wide else 12) * i)
                if not kind & 0xE0 and kind & 0xE == 0xE and strx:      # in a section, not a debugger's entry
                    name = image[stroff + strx:image.index(b'\0', stroff + strx)].decode('latin-1')
                    self.symbols.setdefault(value, []).append(name)

    @staticmethod
    def external_branches(image, offset, count, base):
        """the addresses whose branch target a linker fills in (r_extern, PPC_RELOC_BR14 or PPC_RELOC_BR24)"""
        found = set()
        for i in range(count):
            address, info = struct.unpack_from('>II', image, offset + 8 * i)
            if not address & 0x80000000 and info & 0x10 and info & 15 in (2, 3):
                found.add(base + address)
        return found


def slices(image):
    if image[:4] != b'\xca\xfe\xba\xbe':
        return [image]
    found = []
    for i in range(struct.unpack_from('>I', image, 4)[0]):
        cpu, _, offset, size, _ = struct.unpack_from('>5I', image, 8 + 20 * i)
        if cpu in CPUS:
            found.append(image[offset:offset + size])
    if not found:
        raise Unreadable('no PowerPC slice in this fat file')
    return found


class Code:
    """the code sections of a slice: what is reached, the routines and who enters them"""

    def __init__(self, macho, data_symbols):
        self.macho = macho
        self.sections = [s for s in macho.sections if s.code()]
        self.starts = sorted(macho.symbols)
        self.commpage = self.descriptors()
        self.named_data = {a for a, names in macho.symbols.items() if data_symbols & set(names)}
        self.reached, self.sources = set(), {}
        self.walk()
        self.unnamed()

    def section(self, addr, sections=None):
        for s in self.sections if sections is None else sections:
            if s.addr <= addr < s.addr + s.size:
                return s
        return None

    def word(self, addr):
        s = self.section(addr)
        return None if s is None else s.words[(addr - s.addr) >> 2]

    def symbol(self, addr):
        """the last symbol at or before addr in its section, else the section's start"""
        i = bisect.bisect_right(self.starts, addr) - 1
        base = self.section(addr).addr
        return self.starts[i] if i >= 0 and self.starts[i] >= base else base

    def descriptors(self):
        """commpage routines: a descriptor begins with the offset back to its code and the code's length, equal but
        for the sign; {start of the code: (end, address of the descriptor)}"""
        found = {}
        for addr in self.starts:
            w = self.word(addr) if not addr & 3 else None
            if w is not None and w >> 31 and (w >> 16) + (w & 0xFFFF) == 0x10000 and w & 3 == 0:
                start = addr - (w & 0xFFFF)
                if self.section(start) is self.section(addr):
                    found[start] = (addr, addr)
        return found

    @staticmethod
    def branch(word, addr):
        """target (None: not in the word), whether it is a call, whether the next word can follow"""
        op = word >> 26
        if op in (16, 18):
            wide = 0x3FFFFFC if op == 18 else 0xFFFC
            d = word & wide
            if d & (wide + 4) >> 1:
                d -= wide + 4
            always = op == 18 or word >> 21 & 0x14 == 0x14
            return d if word & 2 else addr + d, bool(word & 1), bool(word & 1) or not always
        if op == 19:
            xo = word >> 1 & 0x3FF
            if xo in (16, 528):                                 # bclr, bcctr
                return None, bool(word & 1), bool(word & 1) or word >> 21 & 0x14 != 0x14
            if xo in (18, 50, 274):                             # rfid, rfi, hrfid
                return None, False, False
        return None, False, True

    def walk(self):
        """marks every word that a path from a symbol, the entry point or a branch leads to"""
        todo = [a for a in self.starts + self.macho.entry + list(self.commpage)
                if not a & 3 and self.section(a) and a not in self.named_data and self.runs(a)]
        while todo:
            addr = todo.pop()
            s = self.section(addr)
            while s and addr < s.addr + s.size and addr not in self.reached:
                word = s.words[(addr - s.addr) >> 2]
                if word >> 26 in NO_INSTRUCTION:
                    break
                self.reached.add(addr)
                target, _, on = self.branch(word, addr)
                if target is not None and target != addr + 4 and addr not in s.relocations:
                    if self.section(target) is None:
                        other = self.section(target, self.macho.sections)
                        if other:                               # code in a section that does not say so
                            self.sections.append(other)
                    if self.section(target):
                        self.sources.setdefault(target, []).append(addr)
                        if target not in self.reached:
                            todo.append(target)
                if not on:
                    break
                addr += 4

    def runs(self, addr):
        """whether the words from here to the first one that never goes on, or the next symbol, are instructions"""
        i = bisect.bisect_right(self.starts, addr)
        end = self.starts[i] if i < len(self.starts) else 1 << 64
        s = self.section(addr)
        while addr < min(end, s.addr + s.size):
            word = s.words[(addr - s.addr) >> 2]
            if word >> 26 in NO_INSTRUCTION:
                return False
            if not self.branch(word, addr)[2]:
                return True
            addr += 4
        return True

    def data(self, addr):
        if self.symbol(addr) in self.named_data:
            return True
        if addr in self.reached:
            return False
        if not self.runs(addr):
            return True
        first, at = self.symbol(addr), addr - 4
        while at >= first:
            word = self.word(at)
            if word >> 26 in NO_INSTRUCTION:
                while at >= first and not self.word(at):        # zeros that fill up to an aligned address stand
                    at -= 4                                     # behind an instruction that never goes on
                return at < first or self.word(at) >> 26 in NO_INSTRUCTION or self.branch(self.word(at), at)[2]
            if not self.branch(word, at)[2]:
                break
            at -= 4
        return False

    def unnamed(self):
        """places without a symbol that the code of another one enters, or that is called"""
        self.commpage_starts = sorted(self.commpage)
        self.entries = []
        for target, sources in self.sources.items():
            if target in self.macho.symbols or target in self.commpage:
                continue
            own = self.owner(target)
            if any(self.branch(self.word(a), a)[1] or self.owner(a) != own for a in sources):
                self.entries.append(target)
        self.entries.sort()

    def owner(self, addr):
        """the address whose symbol names the code at addr: its commpage descriptor or its symbol"""
        i = bisect.bisect_right(self.commpage_starts, addr) - 1
        if i >= 0:
            end, descriptor = self.commpage[self.commpage_starts[i]]
            if addr < end:
                return descriptor
        return self.symbol(addr)

    def routine(self, addr):
        """(address, whether it has a symbol) of the routine that addr lies in"""
        own = self.owner(addr)
        i = bisect.bisect_right(self.entries, addr) - 1
        if i >= 0 and self.entries[i] > own and self.owner(self.entries[i]) == own:
            return self.entries[i], False
        return own, own in self.macho.symbols

    def name(self, addr):
        own = self.owner(addr)
        s = self.section(own)
        label = '/'.join(sorted(self.macho.symbols.get(own, []))) or '%s,%s' % (s.segment, s.name)
        return label if addr == own else '%s%+#x' % (label, addr - own)

    def entered_from(self, start):
        """the symbols whose code enters the unnamed routine at start, also through other unnamed ones"""
        names, seen, todo = set(), {start}, [start]
        while todo:
            at = todo.pop()
            sources = list(self.sources.get(at, []))
            before = self.word(at - 4)
            if at - 4 in self.reached and self.branch(before, at - 4)[2]:
                sources.append(at - 4)                          # the code before it runs into it
            for a in sources:
                routine, named = self.routine(a)
                if named:
                    names.add(self.name(routine))
                elif routine not in seen:
                    seen.add(routine)
                    todo.append(routine)
        return sorted(names)


def scan(macho, forms, data_symbols):
    """(address, word, form, whether it is data, Code) for every word that fits a form"""
    code, found = Code(macho, data_symbols), []
    cache = {}
    for s in sorted(code.sections, key=lambda s: s.addr):
        for i, word in enumerate(s.words):
            if word >> 26 not in (19, 31, 63):
                continue
            if word not in cache:
                cache[word] = next((f for f in forms if f.fits(word)), None)
            if cache[word]:
                addr = s.addr + 4 * i
                found.append((addr, word, cache[word], code.data(addr)))
    return code, found


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--class', dest='classes', help='only these classes, comma-separated')
    parser.add_argument('--arch', choices=sorted(CPUS.values()), help='only this slice')
    parser.add_argument('--data', default='', help='symbols whose words are data, comma-separated')
    parser.add_argument('--counts', action='store_true', help='only the counts')
    parser.add_argument('files', nargs='+')
    args = parser.parse_args()
    try:
        forms = table(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'p8scan.tsv'))
        wanted = set(args.classes.split(',')) if args.classes else {f.cls for f in forms}
        unknown = wanted - {f.cls for f in forms}
        if unknown:
            raise Unreadable('no class %s in p8scan.tsv' % ', '.join(sorted(unknown)))
        for path in args.files:
            try:
                with open(path, 'rb') as f:
                    image = f.read()
                read = [Slice(i) for i in slices(image)]
            except (struct.error, ValueError) as e:
                raise Unreadable('%s: broken Mach-O: %s' % (path, e))
            except Unreadable as e:
                raise Unreadable('%s: %s' % (path, e))
            read = [m for m in read if args.arch in (None, m.arch)]
            if not read:
                raise Unreadable('%s: no %s slice' % (path, args.arch))
            for macho in read:
                report(path, macho, forms, wanted, args)
    except (Unreadable, OSError) as e:
        print('p8scan: %s' % e, file=sys.stderr)
        sys.exit(2)


def report(path, macho, forms, wanted, args):
    code, found = scan(macho, forms, set(filter(None, args.data.split(','))))
    print('# %s: %s, code in %s' % (path, macho.arch, ' '.join(
        '%s,%s' % (s.segment, s.name) for s in sorted(code.sections, key=lambda s: s.addr)) or 'no section'))
    counts, data = {}, 0
    for addr, word, form, is_data in found:
        if form.cls not in wanted:
            continue
        if is_data:
            data += 1
        else:
            counts[form.cls, form.name] = counts.get((form.cls, form.name), 0) + 1
        if not args.counts:
            routine, named = code.routine(addr)
            print('\t'.join((macho.arch, 'data' if is_data else form.cls, '0x%08x' % addr, '%08x' % word,
                             text(form, word), code.name(routine),
                             '' if named or is_data else 'from ' + ' '.join(code.entered_from(routine)))).rstrip())
    for cls in dict.fromkeys(f.cls for f in forms):
        parts = ['%s %d' % (f.name, counts[cls, f.name]) for f in forms if f.cls == cls and (cls, f.name) in counts]
        if parts:
            effects = ' '.join(dict.fromkeys(f.effect for f in forms if f.cls == cls and (cls, f.name) in counts))
            print('# %s: %d (%s; %s)' % (cls, sum(counts[k] for k in counts if k[0] == cls), effects, ', '.join(parts)))
    print('# %d places, %d words in data' % (sum(counts.values()), data))


if __name__ == '__main__':
    main()
