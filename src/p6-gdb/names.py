#!/usr/bin/env python3
"""Turns the symbol table of a ppc Mach-O kernel into a symbol file the cross gdb reads.

usage: names.py <kernel> <symbols.elf>    writes the symbol file, prints what it holds
       names.py --list <kernel>           prints "<address> <name>" for each symbol, by address

<kernel> is a 32-bit ppc Mach-O, thin or the ppc slice of a fat file. The gdb of D15 reads ELF, not Mach-O. The
symbol file is a big-endian PowerPC ELF without code: one section per Mach-O section, at its address and of its size,
and one symbol per entry of LC_SYMTAB that has an address (the debugger's entries, N_STAB, and undefined ones are left
out). Symbols in sections that hold instructions are functions; each symbol reaches to the next one of its section.
It is a 64-bit ELF although the kernel is 32-bit code: QEMU's stub describes 64-bit registers (powerpc:common64), and
with a 32-bit file gdb rejects that description and misreads every register.

A name loses the one underscore the Mach-O compiler puts in front of a C name: _ppc_init becomes ppc_init, __start
becomes _start, and a C++ name (__ZN...) takes the form gdb demangles (_ZN...). Names without it stay as they are.
Where that would give two addresses one name, the entry keeps its name as the table writes it.

Apple's release kernels were linked with their local symbols left out: a static function or a local label of the
assembly files has no name, and an address in it is given as an offset from the named function before it.

Exit status: 0; 1 when the file is no such kernel or has no symbols (nothing is written); 2 usage or read error.
Sources: mach-o/loader.h, mach-o/nlist.h and mach-o/fat.h (xnu-1228.15.4 EXTERNAL_HEADERS/mach-o); the ELF layout
as binutils' include/elf/common.h, external.h and ppc.h name it.
"""
import os
import struct
import sys

CPU_TYPE_POWERPC = 18
LC_SEGMENT, LC_SYMTAB, LC_UNIXTHREAD = 0x1, 0x2, 0x5
N_STAB, N_TYPE, N_EXT, N_ABS, N_SECT = 0xE0, 0x0E, 0x01, 0x02, 0x0E
SOME_INSTRUCTIONS = 0x80000400                  # S_ATTR_PURE_INSTRUCTIONS, S_ATTR_SOME_INSTRUCTIONS
CODE_SECTIONS = ('__text', '__interrupts', 'initcode')      # code whose section does not always carry the flag


class NotAKernel(Exception):
    pass


def text(raw):
    return raw.split(b'\0')[0].decode('latin-1')


class Kernel:
    """sections: (name, address, size, holds code); symbols: (address, section number from 1 or 0 for an absolute
    one, name in the table, external); entry: LC_UNIXTHREAD's srr0"""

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
        for i in range(count):
            cputype, _, offset, size, _ = struct.unpack_from('>5I', image, 8 + 20 * i)
            if cputype == CPU_TYPE_POWERPC:
                return image[offset:offset + size]
        raise NotAKernel('a fat file without a 32-bit ppc slice')

    def read(self, image):
        self.sections, self.symbols, self.entry = [], [], 0
        magic, cputype, _, _, ncmds = struct.unpack_from('>5I', image)
        if magic != 0xFEEDFACE or cputype != CPU_TYPE_POWERPC:
            raise NotAKernel('not a 32-bit ppc Mach-O (magic 0x%08x, cputype %d)' % (magic, cputype))
        off, table = 28, None
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('>II', image, off)
            if cmd == LC_SEGMENT:
                for i in range(struct.unpack_from('>I', image, off + 48)[0]):
                    s = off + 56 + 68 * i
                    name, segment = text(image[s:s + 16]), text(image[s + 16:s + 32])
                    addr, length = struct.unpack_from('>II', image, s + 32)
                    flags = struct.unpack_from('>I', image, s + 56)[0]
                    self.sections.append((segment + '.' + name, addr, length,
                                          bool(flags & SOME_INSTRUCTIONS) or name in CODE_SECTIONS))
            elif cmd == LC_SYMTAB:
                table = struct.unpack_from('>4I', image, off + 8)
            elif cmd == LC_UNIXTHREAD and struct.unpack_from('>I', image, off + 8)[0] == 1:    # PPC_THREAD_STATE
                self.entry = struct.unpack_from('>I', image, off + 16)[0]
            off += size
        if table is None:
            return
        symoff, nsyms, stroff, _ = table
        for i in range(nsyms):
            strx, kind, sect, _, value = struct.unpack_from('>IBBHI', image, symoff + 12 * i)
            if kind & N_STAB or kind & N_TYPE not in (N_SECT, N_ABS):
                continue
            if kind & N_TYPE == N_SECT and not 1 <= sect <= len(self.sections):
                raise NotAKernel('symbol %d names section %d of %d' % (i, sect, len(self.sections)))
            name = image[stroff + strx:image.index(b'\0', stroff + strx)].decode('latin-1')
            if name:
                self.symbols.append((value, sect if kind & N_TYPE == N_SECT else 0, name, bool(kind & N_EXT)))
        self.symbols.sort()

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


def main(args):
    if len(args) != 2 or args[0] in ('-h', '--help'):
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
        if os.path.exists(args[1]) and os.path.samefile(path, args[1]):
            print('names: the symbol file would replace the kernel', file=sys.stderr)
            return 2
        with open(args[1], 'wb') as f:
            f.write(elf(kernel))
    except OSError as e:
        print('names: %s' % e, file=sys.stderr)
        return 2
    except NotAKernel as e:
        print('names: %s: %s' % (path, e), file=sys.stderr)
        return 1
    print('names: %d symbols, %d sections, entry 0x%x' % (len(kernel.symbols), len(kernel.sections), kernel.entry))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
