#!/usr/bin/env python3
"""Turns the symbol table of a ppc Mach-O kernel into a symbol file the cross gdb reads.

usage: names.py <kernel> <symbols.elf> [<layout>]
                                          writes the symbol file, prints what it holds
       names.py --list <kernel>           prints "<address> <name>" for each symbol, by address

<kernel> is a ppc Mach-O, 32-bit or 64-bit as its own header says, thin or a slice of a fat file: the 32-bit one, of a
file without one the 64-bit one. The cross gdb reads ELF, not Mach-O. The
symbol file is a big-endian PowerPC ELF without code: one section per Mach-O section, at its address and of its size,
and one symbol per entry of LC_SYMTAB that has an address (the debugger's entries, N_STAB, and undefined ones are left
out). Symbols in sections that hold instructions are functions; each symbol reaches to the next one of its section.
It is a 64-bit ELF although the kernel is 32-bit code: QEMU's stub describes 64-bit registers (powerpc:common64), and
with a 32-bit file gdb rejects that description and misreads every register.

A name loses the one underscore the Mach-O compiler puts in front of a C name: _ppc_init becomes ppc_init, __start
becomes _start, and a C++ name (__ZN...) takes the form gdb demangles (_ZN...). Names without it stay as they are.
Where that would give two addresses one name, the entry keeps its name as the table writes it.

Apple's release kernels were linked with their local symbols left out: a static function or a local label of the
assembly files has no name, and an address in it is given as an offset from the named function before it. Of a 64-bit
kernel the labels that begin with .L are left out for the same reason: gdb takes them for a compiler's own.

<layout> gets gdb commands for xnu.py: of a 64-bit kernel the size of a pointer and where the fields of a thread and a
savearea lie (LAYOUT below), nothing of a 32-bit one. The fields are taken from assym.s, which genassym makes in the
kernel's build and the assembly files of that kernel are compiled with. It is looked for, in this order, in the file
the environment variable XNU_ASSYM names, in <kernel>.assym.s, and in the build folder whose sources the debugger's
entries of the kernel name. One is taken only when the instructions with which thandler, the handler of exceptions, puts a
savearea on its thread have the same offsets in the kernel itself. Without one the reason is printed, and xnu.py does
not follow a stack through an exception.

Exit status: 0; 1 when the file is no such kernel or has no symbols (nothing is written); 2 usage or read error.
Sources: mach-o/loader.h, mach-o/nlist.h and mach-o/fat.h (xnu-1228.15.4 EXTERNAL_HEADERS/mach-o); of the 64-bit kernel
xnu-1504.15.3's, mach/ppc/thread_status.h for its LC_UNIXTHREAD, and osfmk/ppc/hw_exception.s, thandler; the ELF layout
as binutils' include/elf/common.h, external.h and ppc.h name it.
"""
import glob
import os
import re
import struct
import sys

CPU_TYPE_POWERPC, CPU_TYPE_POWERPC64 = 18, 0x01000012
LC_SEGMENT, LC_SYMTAB, LC_UNIXTHREAD, LC_SEGMENT_64 = 0x1, 0x2, 0x5, 0x19
N_SO = 0x64                                     # a source file: mach-o/stab.h
# magic and cputype: bits, size of the header, a segment's command, where its number of sections and its sections lie, size
# of a section, address with size and offset in the file of one, its flags, a symbol, flavor of the registers and srr0
FORMATS = {(0xFEEDFACE, CPU_TYPE_POWERPC): (32, 28, LC_SEGMENT, 48, 56, 68, '>III', 56, '>IBBHI', 1, '>I'),
           (0xFEEDFACF, CPU_TYPE_POWERPC64): (64, 32, LC_SEGMENT_64, 64, 72, 80, '>QQI', 64, '>IBBHQ', 5, '>Q')}
# the names in assym.s of the fields xnu.py reads: of a processor, a thread, then a savearea
LAYOUT = ('PP_CPU_NUMBER', 'ACT_MACT_PCB', 'SAVprev', 'SAVact', 'savesrr0', 'savesrr1', 'savelr', 'saver1', 'savedar', 'savedsisr', 'saveexception')
N_STAB, N_TYPE, N_EXT, N_ABS, N_SECT = 0xE0, 0x0E, 0x01, 0x02, 0x0E
SOME_INSTRUCTIONS = 0x80000400                  # S_ATTR_PURE_INSTRUCTIONS, S_ATTR_SOME_INSTRUCTIONS
CODE_SECTIONS = ('__text', '__interrupts', 'initcode')      # code whose section does not always carry the flag


class NotAKernel(Exception):
    pass


def text(raw):
    return raw.split(b'\0')[0].decode('latin-1')


class Kernel:
    """sections: (name, address, size, holds code); symbols: (address, section number from 1 or 0 for an absolute
    one, name in the table, external); entry: LC_UNIXTHREAD's srr0; bits: 32 or 64"""

    def __init__(self, image):
        try:
            self.read(self.slice(image))
        except (struct.error, ValueError) as e:
            raise NotAKernel('the file is cut off or damaged (%s)' % e) from e
        if not self.symbols:
            raise NotAKernel('no symbols (LC_SYMTAB)')

    @staticmethod
    def slice(image):
        magic, count = struct.unpack_from('>II', image)
        if magic != 0xCAFEBABE:
            return image
        slices = {}
        for i in range(count):
            cputype, _, offset, size, _ = struct.unpack_from('>5I', image, 8 + 20 * i)
            slices.setdefault(cputype, (offset, size))
        for cputype in (CPU_TYPE_POWERPC, CPU_TYPE_POWERPC64):
            if cputype in slices:
                offset, size = slices[cputype]
                return image[offset:offset + size]
        raise NotAKernel('a fat file without a ppc or ppc64 slice')

    def read(self, image):
        self.image, self.sections, self.symbols, self.entry, self.parts, self.table = image, [], [], 0, [], (0, 0, 0)
        magic, cputype, _, _, ncmds = struct.unpack_from('>5I', image)
        if (magic, cputype) not in FORMATS:
            raise NotAKernel('not a ppc or ppc64 Mach-O (magic 0x%08x, cputype %d)' % (magic, cputype))
        (self.bits, off, segment_cmd, count_at, first, each, where, flags_at, self.nlist, flavor,
         register) = FORMATS[magic, cputype]
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('>II', image, off)
            if cmd == segment_cmd:
                for i in range(struct.unpack_from('>I', image, off + count_at)[0]):
                    s = off + first + each * i
                    name, segment = text(image[s:s + 16]), text(image[s + 16:s + 32])
                    addr, length, at = struct.unpack_from(where, image, s + 32)
                    flags = struct.unpack_from('>I', image, s + flags_at)[0]
                    code = bool(flags & SOME_INSTRUCTIONS) or name in CODE_SECTIONS
                    self.sections.append((segment + '.' + name, addr, length, code))
                    if code:
                        self.parts.append((addr, length, at))
            elif cmd == LC_SYMTAB:
                self.table = struct.unpack_from('>3I', image, off + 8)
            elif cmd == LC_UNIXTHREAD and struct.unpack_from('>I', image, off + 8)[0] == flavor:      # PPC_THREAD_STATE(64)
                self.entry = struct.unpack_from(register, image, off + 16)[0]
            off += size
        for i, (strx, kind, sect, value) in enumerate(self.entries()):
            if kind & N_STAB or kind & N_TYPE not in (N_SECT, N_ABS):
                continue
            if kind & N_TYPE == N_SECT and not 1 <= sect <= len(self.sections):
                raise NotAKernel('symbol %d names section %d of %d' % (i, sect, len(self.sections)))
            name = self.string(strx)
            if name and not (self.bits == 64 and name.startswith('.L')):
                self.symbols.append((value, sect if kind & N_TYPE == N_SECT else 0, name, bool(kind & N_EXT)))
        self.symbols.sort()

    def entries(self):
        """the symbol table as it is, the debugger's entries too: (offset of the name, type, section, value)"""
        symoff, nsyms, _ = self.table
        for i in range(nsyms):
            strx, kind, sect, _, value = struct.unpack_from(self.nlist, self.image, symoff + struct.calcsize(self.nlist) * i)
            yield strx, kind, sect, value

    def string(self, strx):
        at = self.table[2] + strx
        return self.image[at:self.image.index(b'\0', at)].decode('latin-1')

    def code_at(self, address, size):
        """the bytes of the file at an address of its code, b'' where it has none"""
        for start, length, at in self.parts:
            if start <= address < start + length:
                return self.image[at + address - start:at + min(address - start + size, length)]
        return b''

    def names(self):
        """the symbols with their names as gdb gets them"""
        bare = {}
        for value, _, name, _ in self.symbols:
            bare.setdefault(name.removeprefix('_'), set()).add(value)
        return [(value, sect, name if len(bare[name.removeprefix('_')]) > 1 else name.removeprefix('_'), ext)
                for value, sect, name, ext in self.symbols]


def strings(names):
    """an ELF string table and the offset of each name in it"""
    table, at = bytearray(b'\0'), {'': 0}
    for name in names:
        if name not in at:
            at[name] = len(table)
            table += name.encode('latin-1') + b'\0'
    return bytes(table), at


def elf(kernel):
    symbols = kernel.names()
    ends = {}                                   # of a symbol: the next address named in its section, or its end
    for number in range(1, len(kernel.sections) + 1):
        addrs = sorted({value for value, sect, _, _ in symbols if sect == number})
        _, start, size, _ = kernel.sections[number - 1]
        ends.update({(number, a): b for a, b in zip(addrs, addrs[1:] + [start + size])})

    strtab, at = strings(name for _, _, name, _ in symbols)
    entries = [bytes(24)]
    symbols.sort(key=lambda s: s[3])            # local symbols come first
    for value, sect, name, ext in symbols:
        kind = 0 if not sect else 2 if kernel.sections[sect - 1][3] else 1          # NOTYPE, FUNC, OBJECT
        size = max(0, ends[sect, value] - value) if sect else 0
        entries.append(struct.pack('>IBBHQQ', at[name], (16 if ext else 0) | kind, 0, sect or 0xFFF1, value, size))
    first_global = 1 + sum(not s[3] for s in symbols)
    symtab = b''.join(entries)

    count = len(kernel.sections)
    shstrtab, at = strings([s[0] for s in kernel.sections] + ['.symtab', '.strtab', '.shstrtab'])
    symtab_at = 64
    strtab_at = symtab_at + len(symtab)
    shstrtab_at = strtab_at + len(strtab)
    headers_at = (shstrtab_at + len(shstrtab) + 7) & ~7
    headers = [bytes(64)]
    for name, addr, size, code in kernel.sections:      # SHT_NOBITS; SHF_ALLOC with EXECINSTR or WRITE
        headers.append(struct.pack('>IIQQQQIIQQ', at[name], 8, 2 | (4 if code else 1), addr, symtab_at, size, 0, 0, 4, 0))
    headers.append(struct.pack('>IIQQQQIIQQ', at['.symtab'], 2, 0, 0, symtab_at, len(symtab), count + 2, first_global, 8, 24))
    headers.append(struct.pack('>IIQQQQIIQQ', at['.strtab'], 3, 0, 0, strtab_at, len(strtab), 0, 0, 1, 0))
    headers.append(struct.pack('>IIQQQQIIQQ', at['.shstrtab'], 3, 0, 0, shstrtab_at, len(shstrtab), 0, 0, 1, 0))
    header = b'\x7fELF\x02\x02\x01' + bytes(9) + struct.pack(       # 64-bit, big-endian; ET_EXEC, EM_PPC64
        '>HHIQQQIHHHHHH', 2, 21, 1, kernel.entry, 0, headers_at, 0, 64, 0, 0, 64, len(headers), count + 3)
    body = header + symtab + strtab + shstrtab
    return body + bytes(headers_at - len(body)) + b''.join(headers)


def fits(kernel, fields):
    """whether thandler of the kernel puts a savearea (register 4) on its thread (13), before the older one (8), with these offsets"""
    start = [value for value, _, name, _ in kernel.symbols if name == '_thandler']
    code = kernel.code_at(start[0], 0x100) if start else b''
    words = {code[i:i + 4] for i in range(0, len(code), 4)}
    want = ((58, 8, 13, 'ACT_MACT_PCB', 0), (62, 4, 13, 'ACT_MACT_PCB', 0), (62, 8, 4, 'SAVprev', 0), (62, 13, 4, 'SAVact', 0),
            (58, 26, 4, 'saver1', 0), (32, 31, 4, 'savesrr1', 4))         # std, ld, lwz: opcode, register, base, field, offset in it
    return all(struct.pack('>IH', op << 10 | reg << 5 | base, fields[field] + more)[2:] in words
               for op, reg, base, field, more in want)


def layout(kernel, path):
    """the offsets of LAYOUT and the file they are from; NotAKernel says why there are none"""
    built = {m.group(1) for strx, kind, _, _ in kernel.entries() if kind == N_SO
             for m in [re.match(r'(/.*/xnu-[0-9.]+)/osfmk/', kernel.string(strx))] if m}
    if os.environ.get('XNU_ASSYM'):
        places = [os.environ['XNU_ASSYM']]
    elif os.path.exists(path + '.assym.s'):
        places = [path + '.assym.s']
    else:
        places = sorted(p for b in built for p in glob.glob(glob.escape(b) + '.obj/*/osfmk/*/assym.s'))
    if not places:
        raise NotAKernel('no assym.s beside the kernel and none in the folder it was built in, %s'
                         % (', '.join(sorted(built)) or 'which it does not name'))
    good = {}
    for place in places:
        with open(place, encoding='latin-1') as f:
            have = {m.group(1): int(m.group(2)) for m in re.finditer(r'^#define\s+(\w+)\s+(\d+)$', f.read(), re.M)}
        if all(n in have for n in LAYOUT) and fits(kernel, have):
            good[tuple(have[n] for n in LAYOUT)] = place
    if len(good) != 1:
        raise NotAKernel('%s of another kernel: thandler has other offsets' % ', '.join(places) if not good else
                         'more than one assym.s fits: ' + ', '.join(good.values()))
    (values, place), = good.items()
    return dict(zip(LAYOUT, values)), place


def main(args):
    if len(args) not in (2, 3) or len(args) == 3 and args[0] == '--list' or args[0] in ('-h', '--help'):
        print(__doc__.split('\n\n')[1], file=sys.stderr)
        return 2
    listing = args[0] == '--list'
    path = args[1] if listing else args[0]
    try:
        with open(path, 'rb') as f:
            kernel = Kernel(f.read())
        if listing:
            for value, _, name, _ in kernel.names():
                print('%08x %s' % (value, name))
            return 0
        if any(os.path.exists(a) and os.path.samefile(path, a) for a in args[1:]):
            print('names: the symbol file would replace the kernel', file=sys.stderr)
            return 2
        with open(args[1], 'wb') as f:
            f.write(elf(kernel))
        said, commands = '', []
        if len(args) == 3 and kernel.bits == 64:
            commands = ['set $xnu_pointer = 8']
            try:
                fields, place = layout(kernel, path)
                commands += ['set $xnu_%s = %d' % x for x in fields.items()]
                said = 'names: a 64-bit kernel, its offsets from %s' % place
            except NotAKernel as e:
                said = 'names: a 64-bit kernel without offsets, stacks are not followed through exceptions: %s' % e
        if len(args) == 3:
            with open(args[2], 'w') as f:
                f.write(''.join(c + '\n' for c in commands))
    except OSError as e:
        print('names: %s' % e, file=sys.stderr)
        return 2
    except NotAKernel as e:
        print('names: %s: %s' % (path, e), file=sys.stderr)
        return 1
    print('names: %d symbols, %d sections, entry 0x%x' % (len(kernel.symbols), len(kernel.sections), kernel.entry))
    if said:
        print(said)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
