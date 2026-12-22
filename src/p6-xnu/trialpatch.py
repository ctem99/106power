#!/usr/bin/env python3
"""Writes the six trial changes for POWER8 into a copy of a ppc mach_kernel. A bench: the port's own changes are
made in xnu's source (src/p6-xnu/patches/).

usage: trialpatch.py [--pvr VERSION] [--without CHANGE] <kernel> <copy>
       trialpatch.py --undo segesid <kernel> <copy>

<kernel> is a thin 32-bit ppc Mach-O (a fat file's slice: tests/p6/kernel_entry_check.py slice). VERSION is the
upper half of the POWER8's PVR, 0x004D unless given (skiboot include/processor.h lines 208-210: 0x004b Murano,
0x004d Venice, 0x004c Naples). --without leaves one change out, for a test that shows what it is for. The first
five changes are those src/sl-powernv8/main.c makes in memory to the 10A190 kernel, each explained there above its
function, but that dseg clears the whole DSISR here and dsiMiss alone there: with a stale dsiProt handlePF gives up
too, and the segment fault repeats without end. The sixth is for the segment that copyin and copyout use:

  pvr970  processor_types: the 970 entry matches the POWER8's PVR
  dcbz32  mapalc1, mapalc2: std loops, placed in 32-bit paths a 64-bit processor never runs, for 32-byte dcbz
  hvrfid  switch_in, EmulExit: MSR[HV] set in SRR1 before rfid
  noscc   PE_find_scc returns 0
  dseg    handleDSeg clears the saved DSISR, which is another fault's
  segesid handlePF gives slbmte an ESID without the page and byte of the faulting address

--undo writes no change into the copy but takes one out of it, from a kernel built with src/p6-xnu/patches/, again for a test
that shows what it is for: segesid is one instruction there, `rldicr r9,r9,0,35`, which becomes a nop.

A place is found from a symbol of the kernel by the instructions expected there. Every word a change replaces, and
the words that show it is the right place, must be the expected ones, and in one place only. If not, the word that
differs is named (change, symbol, address, value found, value expected), nothing is written and the exit status is
1; 2 is a usage or read error. Each word written is printed as "patch <change> (<what>) at <address>
<symbol>+<offset>: <old> -> <new>".
"""
import argparse
import os
import struct
import sys

ANY = (0, 0)            # a word that may hold anything
NOP = 0x60000000


class Refused(Exception):
    pass


class Kernel:
    """a thin ppc Mach-O: its words by address, its symbols (LC_SYMTAB without the debugger's entries)"""

    def __init__(self, image):
        self.image, self.segments, self.symbols = bytearray(image), [], {}
        magic, cputype, _, _, ncmds = struct.unpack_from('>5I', image)
        if magic != 0xFEEDFACE or cputype != 18:
            raise Refused('not a thin 32-bit ppc Mach-O (magic 0x%08x, cputype %d)' % (magic, cputype))
        off = 28
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('>II', image, off)
            if cmd == 1:                                    # LC_SEGMENT
                vmaddr, vmsize, fileoff, filesize = struct.unpack_from('>4I', image, off + 24)
                self.segments.append((vmaddr, fileoff, min(filesize, vmsize)))
            elif cmd == 2:                                  # LC_SYMTAB
                symoff, nsyms, stroff, _ = struct.unpack_from('>4I', image, off + 8)
                for i in range(nsyms):
                    strx, kind, _, _, value = struct.unpack_from('>IBBHI', image, symoff + 12 * i)
                    if not kind & 0xE0:
                        end = image.index(b'\0', stroff + strx)
                        self.symbols.setdefault(image[stroff + strx:end].decode('latin-1'), value)
            off += size

    def offset(self, addr):
        for vmaddr, fileoff, size in self.segments:
            if vmaddr <= addr and addr + 4 <= vmaddr + size:
                return fileoff + addr - vmaddr
        return None

    def word(self, addr):
        off = self.offset(addr)
        return None if off is None else struct.unpack_from('>I', self.image, off)[0]


class Patcher:
    def __init__(self, kernel):
        self.kernel, self.writes = kernel, []

    def symbol(self, change, name):
        if name not in self.kernel.symbols:
            raise Refused('%s: %s is not in the symbol table' % (change, name))
        return self.kernel.symbols[name]

    def find(self, change, what, name, pattern, reach=0, start=None):
        """the address, 'reach' bytes at most after the symbol (or start), where the words equal the pattern
        (a value, or a pair value and mask); refused with the word that differs at the closest place"""
        base = self.symbol(change, name)
        start = base if start is None else start
        pattern = [w if isinstance(w, tuple) else (w, 0xFFFFFFFF) for w in pattern]
        best, places = (-1, None), []
        for addr in range(start, start + reach + 4, 4):
            words = [self.kernel.word(addr + 4 * i) for i in range(len(pattern))]
            if None in words:
                break
            equal = [w & mask == value for w, (value, mask) in zip(words, pattern)]
            if all(equal):
                places.append(addr)
            elif sum(equal) > best[0]:
                i = equal.index(False)
                best = (sum(equal), (addr + 4 * i, words[i], pattern[i]))
        if len(places) == 1:
            return places[0]
        if places:
            raise Refused('%s: %s: the expected words are in %d places after %s: %s' % (
                change, what, len(places), name, ' '.join('0x%x' % a for a in places)))
        if best[1] is None:
            raise Refused('%s: %s: %s (0x%x) is outside the segments of the file' % (change, what, name, start))
        addr, found, (value, mask) = best[1]
        raise Refused('%s: %s: the word at 0x%x %s+0x%x is 0x%08x, expected 0x%08x%s' % (
            change, what, addr, name, addr - base, found, value,
            '' if mask == 0xFFFFFFFF else ' under mask 0x%08x' % mask))

    def write(self, change, what, name, addr, words):
        for i, new in enumerate(words):
            self.writes.append((change, what, name, addr + 4 * i, new))

    def apply(self):
        written = set()
        for change, what, name, addr, new in self.writes:
            if addr in written:
                raise Refused('%s: %s: the word at 0x%x is written twice' % (change, what, addr))
            written.add(addr)
            print('patch %s (%s) at 0x%x %s+0x%x: 0x%08x -> 0x%08x' % (
                change, what, addr, name, addr - self.kernel.symbols[name], self.kernel.word(addr), new))
        for _, _, _, addr, new in self.writes:
            struct.pack_into('>I', self.kernel.image, self.kernel.offset(addr), new)
        return len(self.writes)


def branch(at, to):
    return 0x48000000 | (to - at) & 0x03FFFFFC


def pvr970(p, version):
    # filter, version and revision, features (start.s, processor_types, "970"), any, 0
    entry = p.find('pvr970', '970 entry of processor_types', '__start',
                   [0xFFFF0000, 0x00390000, 0xDC088090, ANY, 0], 0x2000)
    p.write('pvr970', '970 entry, version', '__start', entry + 4, [version << 16])


def dcbz32(p):
    # addi r7,r6,32; dcbz r6,r12; dcbz r7,r12; bnelr+
    one = p.find('dcbz32', 'dcbz pair of mapalc1', '_mapalc1',
                 [0x38E60020, 0x7C0667EC, 0x7C0767EC, 0x4CE20020], 0x200)
    # addi r7,r6,32; addi r8,r6,64; addi r9,r6,96; dcbz r6..r9,r12; bnelr+
    two = p.find('dcbz32', 'four dcbz of mapalc2', '_mapalc2',
                 [0x38E60020, 0x39060040, 0x39260060, 0x7C0667EC, 0x7C0767EC, 0x7C0867EC, 0x7C0967EC, 0x4CE20020],
                 0x200)
    # the 32-bit path after `bt++ pf64Bitb`: lwz r11,4(r11) and the loops that clear the hash table and the PCA
    path1 = p.find('dcbz32', '32-bit path of hw_hash_init', '_hw_hash_init',
                   [0x816B0004, 0x7C036040, 0x40800010, 0x7C035FEC, 0x38630020, 0x4BFFFFF0, 0x558CE13A, 0x3860FFFC,
                    0x7D8C00D0, 0x7C83592E, 0x3863FFFC], 0x200)
    # the 32-bit path after `bt++ pf64Bitb`: li r9,0; sync; isync; the sixteen writes of the BATs
    path2 = p.find('dcbz32', '32-bit path of hw_setup_trans', '_hw_setup_trans',
                   [0x39200000, 0x7C0004AC, 0x4C00012C] +
                   [0x7D2003A6 | (spr & 31) << 16 | (spr >> 5) << 11 for spr in (*range(536, 544), *range(528, 536))],
                   0x200)

    def loop(at, size, back):   # add r6,r6,r12; li r7,0; std r7,0(r6) ...; b back
        std = [0xF8E60000 | off for off in range(0, size, 8)]
        return [0x7CC66214, 0x38E00000] + std + [branch(at + 4 * (2 + len(std)), back)]

    p.write('dcbz32', 'std loop for mapalc1', '_hw_hash_init', path1, loop(path1, 64, one + 4))
    p.write('dcbz32', 'mapalc1 to its loop', '_mapalc1', one, [branch(one, path1), NOP, NOP])
    p.write('dcbz32', 'std loop for mapalc2', '_hw_setup_trans', path2, loop(path2, 128, two + 4))
    p.write('dcbz32', 'mapalc2 to its loop', '_mapalc2', two, [branch(two, path2)] + [NOP] * 6)


def hvrfid(p):
    # mr r3,r4; mtsrr0 r5; mtsrr1 r6; bne+ .+8; rfi; rfid
    sw = p.find('hvrfid', 'rfid of switch_in', '_switch_in',
                [0x7C832378, 0x7CBA03A6, 0x7CDB03A6, 0x40E20008, 0x4C000064, 0x4C000024], 0x200)
    # li r3,1; rldimi r6,r3,60,3; mr r3,r4; mtsrr0 r5; mtsrr1 r6; rfid
    p.write('hvrfid', 'switch_in: SRR1 |= HV', '_switch_in', sw,
            [0x38600001, 0x7866E0CE, 0x7C832378, 0x7CBA03A6, 0x7CDB03A6, 0x4C000024])
    # lwz r3,saveexception(r13); mtsrr0 r20; mtsrr1 r21; bt++ pf64Bitb,.+8; rfi; rfid
    ex = p.find('hvrfid', 'exception exit of EmulExit', '_EmulExit',
                [0x806D01B8, 0x7E9A03A6, 0x7EBB03A6, 0x41FB0008, 0x4C000064, 0x4C000024], 0x1000)
    # li r3,1; rldimi r21,r3,60,3; lwz r3,saveexception(r13); mtsrr0 r20; mtsrr1 r21; rfid
    p.write('hvrfid', 'EmulExit exception exit: SRR1 |= HV', '_EmulExit', ex,
            [0x38600001, 0x7875E0CE, 0x806D01B8, 0x7E9A03A6, 0x7EBB03A6, 0x4C000024])
    # the 32-bit return (mtsprg 2,r31; mfsprg r31,3; rfi; 0) gives room; the 64-bit one: mtsrr0 r25; ld; mtsrr1 r8; ld
    r32 = p.find('hvrfid', '32-bit interrupt return', '_EmulExit', [0x7FF243A6, 0x7FF342A6, 0x4C000064, 0], 0x1000)
    r64 = p.find('hvrfid', '64-bit interrupt return', '_EmulExit',
                 [0x7F3A03A6, (0xE8000000, 0xFF000000), 0x7D1B03A6, (0xE8000000, 0xFF000000)], 0x1000, r32)
    # li r6,1; rldimi r8,r6,60,3; mtsrr1 r8; b back
    p.write('hvrfid', 'interrupt return: SRR1 |= HV', '_EmulExit', r32,
            [0x38C00001, 0x78C8E0CE, 0x7D1B03A6, branch(r32 + 12, r64 + 12)])
    p.write('hvrfid', 'interrupt return: to it', '_EmulExit', r64 + 8, [branch(r64 + 8, r32)])


def noscc(p):
    # mflr r0; stmw r?,?(r1)
    scc = p.find('noscc', 'PE_find_scc', '_PE_find_scc', [0x7C0802A6, (0xBC010000, 0xFC1F0000)])
    p.write('noscc', 'PE_find_scc: li r3,0; blr', '_PE_find_scc', scc, [0x38600000, 0x4E800020])


def dseg(p):
    # li r11,T_DATA_ACCESS; stw r11,saveexception(r13); b handlePF; the padding before handleISeg
    at, pf = p.symbol('dseg', '_handleDSeg'), p.symbol('dseg', '_handlePF')
    p.find('dseg', 'handleDSeg', '_handleDSeg', [0x3960000C, 0x916D01B8, branch(at + 8, pf), NOP, NOP])
    # li r0,0; stw r0,savedsisr(r13); b handlePF
    p.write('dseg', 'handleDSeg: clear the DSISR', '_handleDSeg', at + 8, [0x38000000, 0x900D01B4, branch(at + 16, pf)])


def segesid(p):
    # hpfLoadSeg64: ld r16,validSegs(r19); sldi r8,r29,32; sldi r10,r14,32; not r3,r16; li r0,1; cntlzd r17,r3;
    # xor r12,r12,r4; or r9,r8,r30; cmplwi r17,63
    at = p.find('segesid', 'hpfLoadSeg64 of handlePF', '_handlePF',
                [(0xEA130000, 0xFFFF0003), 0x7BA807C6, 0x79CA07C6, 0x7E0380F8, 0x38000001, 0x7C710074, 0x7D8C2278,
                 0x7D09F378, 0x2811003F], 0x1000)
    # sldi r9,r29,32; and in place of the or: rlwimi r9,r30,0,0,3, bits 32:35 alone
    p.write('segesid', 'ESID, high half', '_handlePF', at + 4, [0x7BA907C6])
    p.write('segesid', 'ESID, bits 32:35', '_handlePF', at + 28, [0x53C90006])


def undo_segesid(p):
    # the words of segesid() above, as they are in the source, and rldicr r9,r9,0,35 behind them
    # cmplwi r17,63 in the source, r17,31 with patches/0108-slb-of-32-entries.patch
    at = p.find('undo segesid', 'hpfLoadSeg64 of handlePF', '_handlePF',
                [(0xEA130000, 0xFFFF0003), 0x7BA807C6, 0x79CA07C6, 0x7E0380F8, 0x38000001, 0x7C710074, 0x7D8C2278,
                 0x7D09F378, (0x2811001F, 0xFFFFFFDF), 0x792900E4], 0x1000)
    p.write('undo segesid', 'ESID, bits 36:63 kept', '_handlePF', at + 36, [NOP])


def main():
    changes = {'pvr970': lambda p: pvr970(p, args.pvr), 'dcbz32': dcbz32, 'hvrfid': hvrfid, 'noscc': noscc,
               'dseg': dseg, 'segesid': segesid}
    ap = argparse.ArgumentParser(usage='trialpatch.py [--pvr VERSION] [--without CHANGE | --undo segesid] <kernel> <copy>')
    ap.add_argument('--pvr', type=lambda s: int(s, 0), default=0x004D)
    one = ap.add_mutually_exclusive_group()
    one.add_argument('--without', choices=list(changes))
    one.add_argument('--undo', choices=['segesid'])
    ap.add_argument('kernel')
    ap.add_argument('copy')
    args = ap.parse_args()
    if not 0 < args.pvr <= 0xFFFF:
        ap.error('VERSION is the upper half of the PVR, 1 to 0xFFFF')
    if os.path.exists(args.copy):
        ap.error('%s exists already' % args.copy)
    with open(args.kernel, 'rb') as f:
        kernel = Kernel(f.read())
    p = Patcher(kernel)
    if args.undo:
        changes = {'undo segesid': undo_segesid}
    for name, change in changes.items():
        if name != args.without:
            change(p)
    count = p.apply()
    with open(args.copy, 'xb') as f:
        f.write(kernel.image)
    print('trialpatch: %d words written into %s' % (count, args.copy))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Refused as e:
        sys.exit('trialpatch: refused: %s' % e)
    except (OSError, struct.error, ValueError) as e:
        sys.stderr.write('trialpatch: %s\n' % e)
        sys.exit(2)
