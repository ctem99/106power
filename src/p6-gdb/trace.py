#!/usr/bin/env python3
"""The names of functions for the two plugins of trace.sh, and the texts made of what they wrote.

usage: trace.py plan <kernel> [<until>]            prints "<entry> <from> <to> <until>": the kernel's first instruction, the range
                                                   its code lies in, and the address of <until>, a function or an address (or "-")
       trace.py texts <kernel> <execlog's output> <drcov's output> <folder>
                                                   writes last.txt, instructions.txt and coverage.txt there
       trace.py timed <file> <command> ...         runs a command and writes the time it took, with all it started, to a file

<kernel>: a ppc mach_kernel, thin or fat. Where <kernel>.sys lies beside it and has the same code, the names are taken from
there: that file, which the makefiles of xnu leave, has the static functions and, in its debugger entries, the source files.
A place is the named symbol at or before it; a kernel without its local symbols (Apple's release kernels) gives a static
function or a label of the assembly files as an offset from the named function before it.

Exit status: 0; 1 when the kernel or an output does not have what is needed; 2 usage or read error.
Sources: names.py's; the debugger entries N_FUN and N_SO: mach-o/stab.h (xnu-1228.15.4 EXTERNAL_HEADERS/mach-o); drcov's
output: QEMU 11.1.4 contrib/plugins/drcov.c, printf_header and printf_el.
"""
import bisect
import itertools
import os
import re
import resource
import signal
import struct
import subprocess
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))          # python3 -I leaves it out
import names                                                            # noqa: E402

N_FUN, N_SO = 0x24, 0x64
KEPT = 1000                     # instructions in instructions.txt
LONGEST_LOOP = 12               # functions of a loop that is written once


class Kernel(names.Kernel):
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.image = self.slice(f.read())
        super().__init__(self.image)
        code = [s for s in self.sections if s[3] and s[2]]
        if not code or not self.symbols:
            raise names.NotAKernel('no code or no symbols')
        self.code = [(start, start + size) for _, start, size, _ in code]
        self.start, self.end = min(self.code)[0], max(end for _, end in self.code)
        best = {}               # one name for an address, an external one first
        for value, sect, name, ext in self.names():
            if sect and self.sections[sect - 1][3] and (value not in best or ext and not best[value][1]):
                best[value] = name, ext
        self.at = sorted(best)
        self.name = [best[a][0] for a in self.at]
        self.source = self.sources()

    def sources(self):
        """address of a function: its source file"""
        found, current, off = {}, '', 28
        for _ in range(struct.unpack_from('>I', self.image, 16)[0]):
            cmd, size = struct.unpack_from('>II', self.image, off)
            if cmd == names.LC_SYMTAB:
                symoff, nsyms, stroff, _ = struct.unpack_from('>4I', self.image, off + 8)
                for strx, kind, _, _, value in struct.iter_unpack('>IBBHI', self.image[symoff:symoff + 12 * nsyms]):
                    if kind in (N_FUN, N_SO):
                        text = self.image[stroff + strx:self.image.index(b'\0', stroff + strx)].decode('latin-1')
                        if kind == N_SO:
                            current = re.sub(r'^.*/xnu-[0-9.]+(\.obj)?/', '', text)
                        elif text:
                            found[value] = current
            off += size
        return found

    def index(self, address):
        """the function an address lies in, None outside the kernel's code"""
        if not any(start <= address < end for start, end in self.code):
            return None
        i = bisect.bisect_right(self.at, address) - 1
        return i if i >= 0 else None

    def place(self, address):
        i = self.index(address)
        if i is None:
            return 'outside the kernel'
        return self.name[i] + ('+0x%x' % (address - self.at[i]) if address > self.at[i] else '')

    def find(self, wanted):
        if wanted == '-':
            return 0
        if re.fullmatch('0x[0-9a-fA-F]+', wanted):
            address = int(wanted, 16)
        else:
            have = [a for a, name in zip(self.at, self.name) if name == wanted]
            have = have or [value for value, sect, name, _ in self.names() if name == wanted and sect]
            if len(have) != 1:
                raise names.NotAKernel('%d functions have the name %s' % (len(have), wanted))
            address = have[0]
        if self.index(address) is None or address % 4:
            raise names.NotAKernel('0x%x is no instruction of the kernel' % address)
        return address


def load(path):
    kernel = Kernel(path)
    if os.path.exists(path + '.sys'):
        whole = Kernel(path + '.sys')
        if whole.code == kernel.code and whole.entry == kernel.entry:
            return whole
    return kernel


def shorter(runs):
    """the runs of functions; a loop of up to LONGEST_LOOP of them, gone through three times or more, once with its count"""
    out, i = [], 0
    keys = [r[0] for r in runs]
    while i < len(runs):
        for n in range(2, LONGEST_LOOP + 1):
            times = 1
            while keys[i + times * n:i + (times + 1) * n] == keys[i:i + n]:
                times += 1
            if times >= 3:
                out += [(n, times)] + runs[i:i + n]
                i += n * times
                break
        else:
            out.append(runs[i])
            i += 1
    return out


def last(kernel, log, folder):
    """last.txt and instructions.txt"""
    heads, lines, until = {}, {}, False
    with open(log, encoding='latin-1') as f:
        for line in f:
            head = re.match(r'vcpu (\d+): (\d+) instructions, the last (\d+)$', line)
            insn = head or re.match(r'(\d+), 0x([0-9a-f]+), 0x([0-9a-f]{8}), "(.*)"$', line)
            if head:
                heads[int(head[1])] = int(head[2]), int(head[3])
            elif insn:
                lines.setdefault(int(insn[1]), []).append((int(insn[2], 16), insn[3], insn[4].strip()))
            until = until or line == 'until: reached\n'
    if not heads or any(len(lines.get(v, ())) != n for v, (_, n) in heads.items()):
        raise names.NotAKernel('the output of execlog is not whole, QEMU did not come to its own end: ' + log)
    if not lines:
        raise names.NotAKernel('no instruction of the kernel ran')
    with open(os.path.join(folder, 'last.txt'), 'w') as f, open(os.path.join(folder, 'instructions.txt'), 'w') as g:
        f.write('the last functions, the oldest first; ended %s\n' % ('at the address asked for' if until else 'with the boot'))
        for vcpu, (total, kept) in sorted(heads.items()):
            trace = lines.get(vcpu, [])
            head = '== processor %d: the last %d of %d instructions' % (vcpu, kept, total)
            f.write('%s\n%12s  %-8s  function\n' % (head, 'instructions', 'from'))
            runs = []
            for i, part in itertools.groupby(trace, key=lambda x: kernel.index(x[0])):
                part = list(part)
                runs.append(((i, part[0][0] if i is not None else 0), part[0][0], len(part)))
            for r in shorter(runs):
                if len(r) == 2:
                    f.write('   the next %d, %d times:\n' % r)
                else:
                    source = kernel.source.get(kernel.at[r[0][0]], '') if r[0][0] is not None else ''
                    f.write('%12s  %08x  %s%s\n' % (r[2] if r[0][0] is not None else '-', r[1], kernel.place(r[1]),
                                                    source and '  (%s)' % source))
            inside = [x for x in trace if kernel.index(x[0]) is not None]
            if inside:
                f.write('the last instruction: %08x  %s: %s\n' % (inside[-1][0], kernel.place(inside[-1][0]), inside[-1][2]))
            g.write('== processor %d: the last %d of %d instructions\n' % (vcpu, min(KEPT, len(trace)), total))
            for address, word, text in trace[-KEPT:]:
                g.write('%08x  %-40s  %s  %s\n' % (address, kernel.place(address), word, text))


def coverage(kernel, path, folder):
    """coverage.txt; returns how many functions were reached, and of how many"""
    with open(path, 'rb') as f:
        data = f.read()
    head = re.match(rb'DRCOV VERSION: 2\n.*?\nBB Table: (\d+) bbs\n', data, re.S)
    if not head or len(data) - head.end() != 8 * int(head[1]):
        raise names.NotAKernel('the output of drcov is not whole: ' + path)
    ran = set()
    for start, size, _ in struct.iter_unpack('<IHH', data[head.end():]):
        ran.update(range(start, start + size, 4))
    counts = [0] * len(kernel.at)
    for address in ran:
        i = kernel.index(address)
        if i is not None:
            counts[i] += 4
    ends = kernel.at[1:] + [kernel.end]
    reached = sum(n > 0 for n in counts)
    with open(os.path.join(folder, 'coverage.txt'), 'w') as f:
        f.write('%d of %d functions reached\n%-7s  %-8s  %12s  function\n' % (reached, len(counts), '', 'address', 'bytes run'))
        for address, name, n, end in zip(kernel.at, kernel.name, counts, ends):
            end = min([end] + [e for s, e in kernel.code if s <= address < e])
            source = kernel.source.get(address)
            f.write('%-7s  %08x  %5d of %5d  %s%s\n' % ('reached' if n else 'not', address, n, end - address, name,
                                                      '  (%s)' % source if source else ''))
    return reached, len(counts)


def timed(path, command):
    began = time.time()
    process = subprocess.Popen(command)
    signal.signal(signal.SIGTERM, lambda *_: process.terminate())       # boot.sh ends its qemu
    status = process.wait()
    used = resource.getrusage(resource.RUSAGE_CHILDREN)
    with open(path, 'w') as f:
        f.write('%.2f s of processor time, %.2f s by the clock, the firmware and the script that follows the boot included\n'
                % (used.ru_utime + used.ru_stime, time.time() - began))
    return status if status >= 0 else 128 - status


def main(args):
    if args[:1] == ['timed'] and len(args) > 2:
        return timed(args[1], args[2:])
    if not (args[:1] == ['plan'] and len(args) in (2, 3) or args[:1] == ['texts'] and len(args) == 5):
        print(__doc__.split('\n\n')[1], file=sys.stderr)
        return 2
    try:
        kernel = load(args[1])
        if args[0] == 'plan':
            print('0x%x %x %x 0x%x' % (kernel.entry, kernel.start, kernel.end, kernel.find((args[2:] or ['-'])[0])))
            return 0
        last(kernel, args[2], args[4])
        print('%d of %d functions reached' % coverage(kernel, args[3], args[4]))
    except OSError as e:
        print('trace.py: %s' % e, file=sys.stderr)
        return 2
    except (names.NotAKernel, struct.error) as e:
        print('trace.py: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
