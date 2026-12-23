#!/usr/bin/env python3
"""P2: sets the kernel extensions of two builds of the same source side by side: this Mac's (src/p2-snowleopard/build.sh) and those
Xcode 3.1.4 makes in the Leopard guest (build.sh --host guest). By the means of src/p6-xnu/compare.py, which names what is compared
of a kernel and how names are written, this compares of each kext:
  symbol   every name, defined and undefined, with its section and whether it is external, private external or static
  size     every data object: its size by the directives of the compiler's assembly; for one without assembly here (Apple's
           libkmod, libcc_kext), or with less room in the binary than that, "~" and the way to the next symbol
  vtable   every entry of every vtable, by the name its relocation gives

Usage: kext_compare.py [--table FILE] [--all] OURS THEIRS
  OURS, THEIRS   folders with NAME.kext and NAME.build/, as build.sh and guest.sh leave them, of the same kexts
  --table FILE   the reasons, in place of reference.tsv beside this file; --all: every difference is printed, not the first 20
The table is that of src/p6-xnu/compare.py with the checks below beside those there: a difference has a reason only when a line's
aspect and pattern fit it and the check holds for that very name in the two kexts.
Prints per kext and aspect how many there are, how many differ, how many each line explains, and those without a reason.
Exits 0 when all have a reason, 1 when one has none or a kext is in one folder only, 2 when something cannot be read."""
import collections
import glob
import os
import re
import struct
import sys

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.join(here, '../p6-xnu')]
from compare import CHECKS, Kernel, MachO, arguments, check, compared, plain, read_table, tell_idle      # noqa: E402
import parts                                                                                              # noqa: E402

ASPECTS = 'symbol', 'size', 'vtable'
UNITS = {'.long': 4, '.short': 2, '.byte': 1}
NAME = re.compile(r'[A-Za-z_$][\w$.]*')


def text(literal):
    """how many bytes an .ascii directive makes"""
    return len(re.sub(r'\\([0-7]{1,3}|.)', '.', literal[1:-1]))


def assembled(path):
    """name -> the bytes the assembly puts between that label and the next"""
    found, label = {}, None
    with open(path, encoding='latin-1') as f:
        for line in f:
            words = line.split(None, 1)
            if not words or words[0][0] == '#':
                continue
            if words[0] in ('.zerofill', '.lcomm', '.comm'):
                values = words[1].strip().split(',')
                name, size = values[2:4] if words[0] == '.zerofill' else values[:2]
                found[name] = int(size, 0)
            elif line[0] not in ' \t.' and line.rstrip().endswith(':'):
                label = line.rstrip()[:-1]
                found[label] = 0
            elif label is not None and words[0] in UNITS:
                found[label] += UNITS[words[0]] * (words[1].count(',') + 1)
            elif label is not None and words[0] in ('.space', '.ascii'):
                found[label] += int(words[1].split(',')[0], 0) if words[0] == '.space' else text(words[1].strip())
            elif words[0].startswith('.') and words[0] not in ('.align', '.p2align', '.globl', '.private_extern', '.reference'):
                label = None                             # another section, or code
    return found


class Kext(Kernel):
    """what is compared of one kext: a relocatable object, whose words name what they point to by relocations"""

    def __init__(self, folder, name):
        self.build = f'{folder}/{name}.build'
        path, = glob.glob(f'{folder}/{name}.kext/Contents/MacOS/*')
        self.full = MachO(path)
        self.target = parts.Object(self.full.data).target
        self.names()
        self.found = {a: getattr(self, a)() for a in ASPECTS}

    def named_by(self):
        """name -> the labels of the assembly under which a line names it, its own label apart"""
        if not hasattr(self, 'users'):
            self.users = collections.defaultdict(set)
            for path in sorted(glob.glob(f'{self.build}/*.s')):
                label = None
                with open(path, encoding='latin-1') as f:
                    for line in f:
                        if line[0] not in ' \t.#L' and line.rstrip().endswith(':'):
                            label = plain(line.rstrip()[:-1])
                        elif line[0] == '\t' and line.split(None, 1)[:1] not in (['.globl'], ['.private_extern'], ['.align']):
                            for n in NAME.findall(line):
                                self.users[plain(n)].add(label)
        return self.users

    def size(self):
        self.assembly = collections.defaultdict(list)    # name -> sizes, in the order in which the objects are linked
        for path in sorted(glob.glob(f'{self.build}/*.s')):
            for n, size in assembled(path).items():
                self.assembly[plain(n)].append(size)
        ends = sorted(set(self.named) | {s[2] + s[3] for s in self.full.sections})
        self.objects = collections.defaultdict(list)     # as in Kernel
        for n, places in self.symbols.items():
            data = sorted((v, p) for p, _, v in places if p not in ('absolute', 'undefined') and not p.startswith('__TEXT,__text'))
            exact = self.assembly.get(n, ())
            for i, (value, place) in enumerate(data):
                gap = next(e for e in ends if e > value) - value
                known = len(exact) == len(data) and exact[i] <= gap
                self.objects[n].append((exact[i] if known else gap, known, value, place))
        return {n: ' '.join(sorted(('' if e else '~') + str(size) for size, e, *_ in v)) for n, v in self.objects.items()}

    def meaning(self, word, at=None):
        if at not in self.target:
            return word
        if self.target[at]:
            return '/'.join(sorted(plain(n) for n in self.target[at]))
        return self.full.bytes(word, 4096).split(b'\0', 1)[0]             # a string has no name

    def vtable(self):
        return {f'{n}[{i}]': str(self.meaning(w, at + 4 * i))
                for n, objects in self.objects.items() if n.startswith('__ZTV') for size, _, at, _ in objects
                for i, (w,) in enumerate(struct.iter_unpack('>I', self.full.bytes(at, size)))}


@check
def within(name, ours, theirs, a, b):
    """an inline function that this Mac's compiler put into all its callers: no line of its assembly names it, and they are there"""
    callers = theirs.named_by().get(name, set())
    return a is None and b == '__TEXT,__text:static' and name not in ours.named_by() and bool(callers) \
        and all(any(p == '__TEXT,__text' for p, *_ in ours.symbols.get(c, ())) for c in callers)


@check
def unused(name, ours, theirs, a, b):
    """static data that this Mac's compiler left out: no line of the reference's assembly uses it"""
    return a is None and [s for _, s, _ in theirs.symbols[name]] == ['static'] and name not in theirs.named_by() \
        and name in theirs.assembly and name not in ours.named_by()


def main():
    try:
        args = arguments(os.path.join(here, 'reference.tsv'))
    except SystemExit:
        return 2
    try:
        rows = read_table(args.table, ASPECTS)
        names = [{os.path.basename(p)[:-5] for p in glob.glob(f'{f}/*.kext')} for f in args.folders]
        used, good = collections.Counter(), bool(names[0]) and names[0] == names[1]
        if not good:
            print(f'not the same kexts: {" ".join(sorted(names[0] ^ names[1])) or "none"}')
        for name in sorted(names[0] & names[1]):
            print(f'== {name}')
            good &= compared(*(Kext(f, name) for f in args.folders), rows, used, args.all, ASPECTS, 0)
        tell_idle(rows, used)
    except (OSError, ValueError, IndexError, KeyError, struct.error) as e:
        print(f'kext_compare: {e}', file=sys.stderr)
        return 2
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
