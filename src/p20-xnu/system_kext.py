#!/usr/bin/env python3
"""Makes the kernel's own extensions, System.kext and its plug-ins, for a ppc64 kernel: what other kexts link against.

usage: system_kext.py -o <folder> [-x <name> ...] <source of xnu> <kernel>

<source of xnu> is the patched tree src/p20-xnu/build.sh has built, <kernel> the linked kernel. <folder> gets System.kext with the six plug-ins of com.apple.kpi (a 64-bit kext can link against no other:
libkern/c++/OSKext.cpp refuses com.apple.kernel.* on LP64), each with its symbol set, and <plug-in>.missing, the names its lists
have and the kernel has not. -x is one more name for Unsupported.kext: a symbol of a test.

The lists of xnu-1504.15.3 are config/<plug-in>.exports for every processor and one more for each processor; for ppc64 there are
IOKit.ppc64.exports, Private.ppc64.exports and Unsupported.ppc64.exports of the patches alone. A C++ name says the width of its arguments, so that those of ppc and of x86_64 are both taken, and of all of them what the
kernel has. Apple's kextsymboltool puts the short header of a 32-bit file before every processor but x86_64, which the loader of a
64-bit kernel refuses; the file is made here. A name without its kernel's symbol therefore fails no build: it stands in <plug-in>.missing, and a kext that needs it
is refused by the kernel's loader by name.

Exits 0 when all are made, 1 when one is not, 2 on usage.
"""
import argparse
import os
import re
import struct
import sys

PLUGINS = ('BSDKernel', 'IOKit', 'Libkern', 'Mach', 'Private', 'Unsupported')


def symbols(kernel):
    """the names other files may use; the host's nm refuses a 64-bit PowerPC kernel for its LC_UNIXTHREAD"""
    with open(kernel, 'rb') as f:
        d = f.read()
    if struct.unpack_from('>I', d)[0] != 0xFEEDFACF:
        sys.exit('system_kext: %s is not a 64-bit PowerPC Mach-O' % kernel)
    names, off = set(), 32
    for _ in range(struct.unpack_from('>I', d, 16)[0]):
        cmd, size = struct.unpack_from('>II', d, off)
        if cmd == 2:                                    # LC_SYMTAB
            symoff, n, stroff = struct.unpack_from('>III', d, off + 8)
            for i in range(n):
                strx, kind = struct.unpack_from('>IB', d, symoff + 16 * i)
                if kind & 0xF1 == 1 and kind & 0x0E:    # N_EXT, not N_PEXT nor N_STAB, and defined
                    names.add(d[stroff + strx:d.index(b'\0', stroff + strx)].decode())
        off += size
    return names


def symbol_set(names):
    """a Mach-O of 64 bits with nothing but its symbols: a name of the kernel is undefined, an alias indirect (mach-o/nlist.h)"""
    table, strings = b'', b'\0' * 4
    for name in sorted(names):
        name, _, target = (part.strip() for part in name.partition(':'))
        strx, kind, value = len(strings), 0x01, 0           # N_UNDF | N_EXT
        strings += name.encode() + b'\0'
        if target:
            kind, value = 0x0B, len(strings)                # N_INDR | N_EXT, the other name's place
            strings += target.encode() + b'\0'
        table += struct.pack('>IBBHQ', strx, kind, 0, 0, value)
    strings += b'\0' * (-len(strings) % 8)
    # CPU_TYPE_POWERPC64, MH_OBJECT, one command of 24 bytes, MH_INCRLINK as Apple's tool sets it; LC_SYMTAB
    return (struct.pack('>8I', 0xFEEDFACF, 0x01000012, 0, 1, 1, 24, 2, 0) +
            struct.pack('>6I', 2, 24, 56, len(table) // 16, 56 + len(table), len(strings)) + table + strings)


def versions(source):
    """MasterVersion's first line that is no comment, and it without its stage"""
    with open(os.path.join(source, 'config/MasterVersion')) as f:
        long = next(line.strip() for line in f if line.strip() and not line.startswith('#'))
    return long, re.match(r'[0-9.]+', long)[0]


def main():
    p = argparse.ArgumentParser(usage=__doc__.split('\n\n')[1][7:])
    p.add_argument('-o', required=True)
    p.add_argument('-x', action='append', default=[])
    p.add_argument('source')
    p.add_argument('kernel')
    a = p.parse_args()
    config = os.path.join(a.source, 'config')
    there = symbols(a.kernel)
    long, short = versions(a.source)
    system = os.path.join(a.o, 'System.kext')

    def info(relative):
        with open(os.path.join(config, 'System.kext', relative)) as f:
            text = f.read()
        text = text.replace('###KERNEL_VERSION_LONG###', long).replace('###KERNEL_VERSION_SHORT###', short)
        if '###' in text:
            sys.exit('system_kext: %s: a value is not filled in' % relative)
        path = os.path.join(system, relative)
        os.makedirs(os.path.dirname(path))
        with open(path, 'w') as f:
            f.write(text)

    info('Info.plist')
    for name in PLUGINS:
        wanted = set(a.x) if name == 'Unsupported' else set()
        for part in ('', '.ppc', '.x86_64', '.ppc64'):
            path = os.path.join(config, name + part + '.exports')
            if part == '.ppc64' and not os.path.exists(path):
                continue
            with open(path) as f:
                wanted |= {line.split('#')[0].strip() for line in f} - {''}
        # "name:name in the kernel" is an alias; a "*" at the end stands for all that begin so
        many = {w: {t for t in there if t.startswith(w[:-1])} for w in wanted if w.endswith('*')}
        has = {w for w in wanted if w.split(':')[-1].strip() in there}.union(*many.values())
        wanted = {w for w in wanted if not many.get(w)}
        with open(os.path.join(a.o, name + '.missing'), 'w') as f:
            f.write(''.join(n + '\n' for n in sorted(wanted - has)))
        info('PlugIns/%s.kext/Info.plist' % name)
        with open(os.path.join(system, 'PlugIns/%s.kext' % name, name), 'wb') as f:
            f.write(symbol_set(has))
        print('%s: %d names, %d of its lists the kernel has not' % (name, len(has), len(wanted - has)))


if __name__ == '__main__':
    main()
