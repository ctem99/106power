#!/usr/bin/env python3
"""The running kernel's types, as Leopard's DTrace reads them.

Leopard's libdtrace takes the kernel's types and symbols from /mach_kernel.ctfsys. It knows 32-bit kernels only: its libelf finds no
section in a 64-bit Mach-O file. This writes the types (__CTF,__ctf), the names of the sections and the symbols of a 64-bit
mach_kernel into a 32-bit Mach-O file, with nothing else of the kernel in it. The types keep the offsets of the 64-bit kernel; that a
pointer among them has eight bytes is libdtrace's to know (levels.sh).

Usage: types.py <mach_kernel> <output>
Exits 0 when the file is written; 1 when the kernel is not a big-endian 64-bit one with types, or a symbol lies past 4 GiB.
"""
import struct
import sys

LC_SEGMENT, LC_SYMTAB, LC_SEGMENT_64 = 0x1, 0x2, 0x19


def fail(what):
    sys.exit(f"types: {what}")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        kernel = f.read()
    if struct.unpack_from(">I", kernel)[0] != 0xFEEDFACF:
        fail(f"{sys.argv[1]} is no big-endian 64-bit Mach-O file")
    filetype, ncmds = struct.unpack_from(">2I", kernel, 12)
    sections, types, symtab, at = [], b"", None, 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from(">2I", kernel, at)
        if cmd == LC_SEGMENT_64:
            for i in range(struct.unpack_from(">I", kernel, at + 64)[0]):
                name, segment, addr, length, offset = struct.unpack_from(">16s16s2QI", kernel, at + 72 + 80 * i)
                sections.append((name, segment, addr))
                if name.rstrip(b"\0") == b"__ctf":
                    types = kernel[offset:offset + length]
        elif cmd == LC_SYMTAB:
            symtab = struct.unpack_from(">4I", kernel, at + 8)
        at += size
    if not types or symtab is None:
        fail(f"{sys.argv[1]} has no types or no symbols")
    symoff, nsyms, stroff, strsize = symtab
    symbols = b""
    for i in range(nsyms):
        name, kind, section, desc, value = struct.unpack_from(">I2BHQ", kernel, symoff + 16 * i)
        if value >> 32:
            fail(f"symbol {i} lies past 4 GiB")
        symbols += struct.pack(">I2BHI", name, kind, section, desc, value)

    # the header, one segment with every section in the kernel's order, which the symbols name by number, the symbols' own command and
    # their segment; then the types, the symbols and, right behind them, the names: that is where libdtrace looks for them
    first = 28 + 56 + 68 * len(sections) + 24 + 56
    types += bytes(-len(types) % 4)
    symoff = first + len(types)
    stroff = symoff + len(symbols)
    out = struct.pack(">7I", 0xFEEDFACE, 18, 0, filetype, 3, first - 28, 0)
    out += struct.pack(">2I16s8I", LC_SEGMENT, 56 + 68 * len(sections), b"", 0, 0, first, len(types), 7, 7, len(sections), 0)
    for name, segment, addr in sections:
        here = name.rstrip(b"\0") == b"__ctf"
        out += struct.pack(">16s16s9I", name, segment, addr, len(types) if here else 0, first if here else 0, 0, 0, 0, 0, 0, 0)
    out += struct.pack(">6I", LC_SYMTAB, 24, symoff, nsyms, stroff, strsize)
    out += struct.pack(">2I16s8I", LC_SEGMENT, 56, b"__LINKEDIT", 0, 0, symoff, len(symbols) + strsize, 7, 1, 0, 0)
    with open(sys.argv[2], "wb") as f:
        f.write(out + types + symbols + kernel[symtab[2]:symtab[2] + strsize])


main()
