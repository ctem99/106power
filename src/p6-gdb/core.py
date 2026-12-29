#!/usr/bin/env python3
"""Turns a core file of a ppc or ppc64 program of Mac OS X into one the cross gdb for powerpc64-linux-gnu reads, so that it shows all
registers of a POWER8: $r0 to $r31, $f0 to $f31, $vr0 to $vr31, $vs0 to $vs63, $tar, $dscr, $ebbhr, $ebbrr, $bescr.

  core.py <core file of Mac OS X> <new file>
  powerpc64-linux-gnu-gdb -nx -iex 'set osabi GNU/Linux' -core <new file>

Such a core has the flavours of thread state 1 to 6 for each thread and, when the program has used one of these facilities on the
64-bit kernel of src/p20-xnu, 16 to 19 (osfmk/mach/ppc/thread_status.h). The new file has the same as ELF notes, laid out as in QEMU
11.1.4's target/ppc/arch_dump.c, and the memory. A 32-bit program's registers are in it with 64 bits. Without the flavours 16 to 19
gdb is given no VSX. gdb 18.1 shows TAR only beside PPR and the counters (gdb/ppc-linux-tdep.c, ppc_linux_core_read_description):
their notes are there without a value, and gdb says that they are too small and unavailable. The core has no more of them.
Exits 0, 1 when the file is no such core, 2 on a usage error.
"""
import struct
import sys

LC_SEGMENT, LC_THREAD, LC_SEGMENT_64 = 1, 4, 0x19
THREAD, FLOAT, EXCEPTION, VECTOR, THREAD64, EXCEPTION64, VSX, TAR, DSCR, EBB = 1, 2, 3, 4, 5, 6, 16, 17, 18, 19
SIGTRAP = 5


class NotACore(Exception):
    pass


def commands(data):
    """(segments, threads): (address, size in memory, place in the file, size there, protection) and {flavour: bytes}"""
    if len(data) < 32:
        raise NotACore('too short')
    magic, _, _, filetype, count, _, _ = struct.unpack('>7I', data[:28])
    if magic not in (0xFEEDFACE, 0xFEEDFACF) or filetype != 4:
        raise NotACore('no big-endian Mach-O core file')
    at, segments, threads = 28 if magic == 0xFEEDFACE else 32, [], []
    for _ in range(count):
        kind, size = struct.unpack('>2I', data[at:at + 8])
        if size < 8 or at + size > len(data):
            raise NotACore('a load command of %d bytes at 0x%x' % (size, at))
        if kind == LC_SEGMENT:
            address, memory, place, there, _, protection = struct.unpack('>6I', data[at + 24:at + 48])
            segments.append((address, memory, place, there, protection))
        elif kind == LC_SEGMENT_64:
            address, memory, place, there, _, protection = struct.unpack('>4Q2I', data[at + 24:at + 64])
            segments.append((address, memory, place, there, protection))
        elif kind == LC_THREAD:
            states, here = {}, at + 8
            while here < at + size:
                flavour, words = struct.unpack('>2I', data[here:here + 8])
                states[flavour] = data[here + 8:here + 8 + 4 * words]
                here += 8 + 4 * words
            threads.append(states)
        at += size
    if not threads:
        raise NotACore('no thread in it')
    return segments, threads


def note(kind, name, content):
    name += b'\0'
    return (struct.pack('>3I', len(name), len(content), kind) + name + b'\0' * (-len(name) % 4) + content + b'\0' * (-len(content) % 4))


def notes(number, states):
    if THREAD64 in states:
        s = states[THREAD64]
        srr0, srr1, *r = struct.unpack('>34Q', s[:272])
        cr, xer, lr, ctr, vrsave = struct.unpack('>I3QI', s[272:304])
    elif THREAD in states:
        srr0, srr1, *r, cr, xer, lr, ctr, _, vrsave = struct.unpack('>40I', states[THREAD][:160])
    else:
        raise NotACore('a thread without general registers')
    dar = dsisr = trap = 0
    if EXCEPTION64 in states:
        dar, dsisr, trap = struct.unpack('>Q2I', states[EXCEPTION64][:16])
    elif EXCEPTION in states:
        dar, dsisr, trap = struct.unpack('>3I', states[EXCEPTION][:12])
    registers = struct.pack('>44Q', *r, srr0, srr1, r[3], ctr, lr, xer, cr, 0, trap, dar, dsisr, 0)
    status = struct.pack('>12xH18xI76x', SIGTRAP, number) + registers + b'\0' * 40
    out = note(1, b'CORE', status)
    high = 0
    if VSX in states:
        high = struct.unpack('>I', states[VSX][260:264])[0]
    if FLOAT in states:
        out += note(2, b'CORE', states[FLOAT][:256] + struct.pack('>I', high) + states[FLOAT][260:264])
    if VECTOR in states:
        out += note(0x100, b'LINUX', states[VECTOR][:528] + struct.pack('>I12x', vrsave))
    if VSX in states:
        out += note(0x102, b'LINUX', states[VSX][:256])
    if TAR in states:
        out += note(0x103, b'LINUX', states[TAR][:8])
    if DSCR in states:
        out += note(0x105, b'LINUX', states[DSCR][:8])
    if EBB in states:                                        # EBBRR, EBBHR, BESCR
        out += note(0x106, b'LINUX', states[EBB][8:16] + states[EBB][:8] + states[EBB][16:24])
    if TAR in states:                                        # PPR and the counters, unknown
        out += note(0x104, b'LINUX', b'') + note(0x107, b'LINUX', b'')
    return out


def convert(data):
    segments, threads = commands(data)
    all_notes = b''.join(notes(n + 1, states) for n, states in enumerate(threads))
    if any(VSX in states for states in threads):             # AT_HWCAP with decimal numbers: FPSCR has 64 bits
        all_notes += note(6, b'CORE', struct.pack('>4Q', 16, 0x400, 0, 0))
    place = 64 + 56 * (1 + len(segments))
    headers = struct.pack('>2I6Q', 4, 0, place, 0, 0, len(all_notes), 0, 4)
    out, end = [all_notes], place + len(all_notes)
    for address, memory, at, there, protection in segments:
        there = min(there, max(len(data) - at, 0))
        fill = -end % 4096
        out += [b'\0' * fill, data[at:at + there]]
        end += fill
        flags = (protection & 1) << 2 | (protection & 2) | (protection & 4) >> 2
        headers += struct.pack('>2I6Q', 1, flags, end, address, 0, there, memory, 4096)
        end += there
    head = b'\x7fELF\x02\x02\x01' + b'\0' * 9 + struct.pack('>2HI3QI6H', 4, 21, 1, 0, 64, 0, 0, 64, 56, 1 + len(segments), 0, 0, 0)
    return head + headers + b''.join(out), len(threads)


def main(arguments):
    if len(arguments) != 2:
        print('usage: core.py <core file of Mac OS X> <new file>', file=sys.stderr)
        return 2
    try:
        with open(arguments[0], 'rb') as f:
            new, threads = convert(f.read())
    except (NotACore, struct.error) as error:
        print('core.py: %s: %s' % (arguments[0], error), file=sys.stderr)
        return 1
    except OSError as error:
        print('core.py: %s' % error, file=sys.stderr)
        return 2
    with open(arguments[1], 'wb') as f:
        f.write(new)
    print('%s: %d thread%s' % (arguments[1], threads, '' if threads == 1 else 's'))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
