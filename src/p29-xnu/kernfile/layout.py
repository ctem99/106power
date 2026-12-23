#!/usr/bin/env python3
"""Writes the linker script that lays ELF objects out in the segments and sections of a Mach-O kernel.

Usage: layout.py <llvm-readelf> <llvm-nm> <address> <script> <object>...

clang puts __attribute__((section("__SEG,__sect,type,attribute"))) into an ELF section of that whole string. Here each
gets the output section "__SEG,__sect", and the compiler's own ELF sections the Mach-O section that holds their kind.
Renames and alignments are those xnu's makedefs/MakeInc.def gives the static linker for arm64 (LDFLAGS_KERNEL_GENARM64
and LDFLAGS_KERNEL_SEGARM64). For every section$start$, section$end$, segment$start$ and segment$end$ name that an object
refers to and none defines, the script defines it, as Apple's linker does; a section that is only named gets one of size 0.
"""
import collections
import re
import subprocess
import sys

SEGMENT_ALIGN = 0x10000         # the larger of the two base page sizes a POWER8 has, 4 and 64 KiB
HEADER_ROOM = 0x2000            # for the Mach-O header and its load commands, at the start of __TEXT

# The compiler's sections. .toc and .got are read-only once linked: nothing is relocated at run time here.
ELF_SECTIONS = [
    (r'\.text(\..*)?', '__TEXT_EXEC,__text'),
    (r'\.rodata\.str.*', '__TEXT,__cstring'),
    (r'\.rodata(\..*)?', '__TEXT,__const'),
    (r'\.data\.rel\.ro(\..*)?', '__DATA_CONST,__const'),
    (r'\.toc|\.got', '__DATA_CONST,__got'),
    (r'\.(init|ctors)(_array)?(\..*)?', '__DATA_CONST,__mod_init_func'),
    (r'\.data(\..*)?', '__DATA,__data'),
    (r'\.bss(\..*)?', '__DATA,__bss'),
]
RENAMES = {
    '__TEXT,__text': '__TEXT_EXEC,__text',
    '__DATA,__const': '__DATA_CONST,__const',
    '__DATA,__mod_init_func': '__DATA_CONST,__mod_init_func',
    '__DATA,__mod_term_func': '__DATA_CONST,__mod_term_func',
    '__KLD,__const': '__KLDDATA,__const',
    '__KLD,__cstring': '__KLDDATA,__cstring',
}
ALIGNS = {'__DATA,__percpu': 0x4000, '__DATA,__data': 0x4000, '__DATA,__common': 0x1000, '__DATA,__bss': 0x1000}
# LDFLAGS_KERNEL_SEGARM64_SEG_ORDER, less the segments of the page table monitor and __LINKEDIT, which is put last
ORDER = ['__TEXT', '__DATA_CONST', '__TEXT_EXEC', '__KLD', '__KLDDATA', '__DATA', '__BOOTDATA']
ZERO = ['__common', '__bss']
SKIP = re.compile(r'\.(rela?\..*|symtab|strtab|shstrtab|comment|note\..*|llvm.*|eh_frame|group)|')


def output(command):
    return subprocess.run(command, check=True, stdout=subprocess.PIPE, text=True).stdout


def place(name):
    for pattern, target in ELF_SECTIONS:
        if re.fullmatch(pattern, name):
            return target
    parts = [p.strip() for p in name.split(',')]
    if len(parts) < 2 or any(not p or len(p) > 16 for p in parts[:2]):
        raise SystemExit(f'layout.py: no place for section {name!r}')
    target = ','.join(parts[:2])
    return RENAMES.get(target, target)


def main():
    readelf, nm, address, script = sys.argv[1:5]
    objects = sys.argv[5:]
    inputs = collections.OrderedDict()
    defined, wanted, common = set(), set(), False
    for path in objects:
        for line in output([readelf, '-SW', path]).splitlines():
            m = re.match(r'\s*\[\s*\d+\] (.*?)\s+(PROGBITS|NOBITS|INIT_ARRAY)\s+[0-9a-f]{16} [0-9a-f]+ ([0-9a-f]+)', line)
            if not m or SKIP.fullmatch(m.group(1)):
                continue
            inputs.setdefault(place(m.group(1)), [])
            if m.group(1) not in inputs[place(m.group(1))]:
                inputs[place(m.group(1))].append(m.group(1))
        for line in output([nm, path]).splitlines():
            kind, name = line[17:18], line[19:]
            common |= kind == 'C'
            (wanted if kind in 'Uvw' else defined).add(name)
    inputs.setdefault('__TEXT_EXEC,__text', [])
    inputs.setdefault('__DATA_CONST,__got', ['.toc'])
    if common:
        inputs.setdefault('__DATA,__common', [])
    marks = []
    for name in sorted(wanted - defined):
        m = re.fullmatch(r'(section|segment)\$(start|end)\$([^$]+)(?:\$([^$]+))?', name)
        if not m:
            continue
        if m.group(1) == 'section':
            inputs.setdefault(f'{m.group(3)},{m.group(4)}', [])
        marks.append((name, *m.groups()))

    segments = collections.OrderedDict((s, []) for s in ORDER)
    for target in inputs:
        segments.setdefault(target.split(',')[0], []).append(target)
    lines = ['/* Written by layout.py */', 'OUTPUT_FORMAT("elf64-powerpcle")', 'ENTRY(_start)', 'SECTIONS', '{',
             f'\t. = {address};', '\t_mh_execute_header = .;', f'\t. += {HEADER_ROOM:#x};']
    zero_at = {name: i for i, name in enumerate(ZERO, 1)}
    for seg, targets in segments.items():
        if not targets and not any(m[1] == 'segment' and m[3] == seg for m in marks):
            continue
        if seg != '__TEXT':
            lines.append(f'\t. = ALIGN({SEGMENT_ALIGN:#x});')
        start = '_mh_execute_header' if seg == '__TEXT' else '.'
        lines += [f'\t"{n}" = {start};' for n, k, e, s, _ in marks if k == 'segment' and e == 'start' and s == seg]
        targets.sort(key=lambda t: (zero_at.get(t.split(',')[1], 0), t))
        for t in targets:
            names = inputs[t]
            align = f' ALIGN({ALIGNS[t]:#x})' if t in ALIGNS else ''
            lines.append(f'\t"{t}" :{align}')
            lines.append('\t{')
            own = [m for m in marks if m[1] == 'section' and f'{m[3]},{m[4]}' == t]
            lines += [f'\t\t"{m[0]}" = .;' for m in own if m[2] == 'start']
            if t == '__DATA_CONST,__got':
                lines.append('\t\t*(.got) *(.branch_lt)')
            elif t == '__DATA,__common':
                lines.append('\t\t*(COMMON)')
            lines += [f'\t\tKEEP(*("{n}"))' for n in names]
            lines += [f'\t\t"{m[0]}" = .;' for m in own if m[2] == 'end']
            if own and not names:
                lines.append('\t\t. = .;')
            lines.append('\t}')
        lines += [f'\t"{n}" = .;' for n, k, e, s, _ in marks if k == 'segment' and e == 'end' and s == seg]
    lines += ['\t/DISCARD/ : { *(.comment) *(.note.*) *(.llvm_addrsig) *(.eh_frame) }', '}']
    with open(script, 'w') as f:
        f.write('\n'.join(lines) + '\n')


main()
