#!/usr/bin/env python3
"""model.py [--modes]: the registers a model of the card has to have, as the C tables of the QEMU device ati-r7-430
(src/p16-qemu/patches/r7430, hw/display/ati_r7430.c), made from registers.tsv and stages.tsv beside this file.

Without --modes those of stages 1 and 2: what ASIC_Init reads and writes, and what a driver touches up to its end. With --modes all
rows of both files. The tables give first and last address of each run; behind an index register, first and last index."""
import os
import re
import sys

args = sys.argv[1:]
if args not in ([], ['--modes']):
    sys.exit(__doc__)
here = os.path.dirname(os.path.abspath(__file__))
own = {0x30, 0x34, 0x2A44, 0x2A48}      # the index and data registers, which the log names by what lies behind them
behind = {0x34: set(), 0x2A48: set()}
if args:                                # and what the driver itself sets there, as driverrun's log has it
    behind[0x34].add(0x1C)
    behind[0x2A48].update(range(0x6F, 0x9B))    # the list in oland_mc.bin lies in these


def rows(name):
    with open(os.path.join(here, name)) as f:
        return [line.rstrip('\n').split('\t') for line in f if not line.startswith('#')]


for row in rows('registers.tsv'):
    counts = [int(n) for n in row[1:] if n.isdigit()]
    if any(counts if args else counts[:2]):
        address, index = re.fullmatch(r'0x(\w+)(?:\[0x(\w+)\])?', row[0]).groups()
        if index:
            behind[int(address, 16)].add(int(index, 16))
        else:
            own.add(int(address, 16))
for row in rows('stages.tsv'):
    if row[2] == 'register' and (args or row[0] in '12'):
        own.update(int(a, 16) for a in re.findall(r'0x(\w+)', row[4]))
    elif row[2] == 'registers' and args:            # a range: all of it, or groups with a distance
        first, last = (int(a, 16) for a in re.findall(r'0x(\w+)', row[4]))
        groups = re.search(r'groups of (\d+) registers, 0x(\w+) apart', row[10])
        each, apart = (int(groups[1]), int(groups[2], 16)) if groups else (1, 4)
        own.update(at + 4 * i for at in range(first, last + 1, apart) for i in range(each) if at + 4 * i <= last)


def table(name, numbers, step, digits):
    runs = []
    for n in sorted(numbers):
        if runs and n == runs[-1][1] + step:
            runs[-1][1] = n
        else:
            runs.append([n, n])
    print('static const Registers %s[] = {' % name)
    line = '   '
    for run in runs:
        item = ' { 0x%0*x, 0x%0*x },' % (digits, run[0], digits, run[1])
        if len(line + item) > 78:
            print(line)
            line = '   '
        line += item
    print(line + '\n};\n')


table('modelled', own, 4, 4)
table('modelled_pcie', behind[0x34], 1, 2)
table('modelled_mc_debug', behind[0x2A48], 1, 3)
