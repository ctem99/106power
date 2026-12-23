#!/usr/bin/env python3
# registers.py r300-registers.txt OUT.h: the table of registers a client's commands are checked at. As Linux's mkregtable.c
# reads the file: the first line names the last register, each other line a register that may be written freely; in the table a
# set bit asks for the check.
import sys

lines = [l.split() for l in open(sys.argv[1]) if l.strip()]
last = int(lines[0][1], 16)
table = [0xffffffff] * (last // 4 // 32 + 1)
for words in lines[1:]:
    reg = int(words[0], 16)
    if reg > last or reg & 3:
        sys.exit("registers.py: %s is no register up to %#x" % (words[0], last))
    table[reg // 4 // 32] &= ~(1 << (reg // 4 % 32))
with open(sys.argv[2], "w") as out:
    out.write("/* made by registers.py */\nstatic const UInt32 r300Checked[%d] = {\n" % len(table))
    for i in range(0, len(table), 8):
        out.write("\t" + " ".join("0x%08x," % w for w in table[i:i + 8]) + "\n")
    out.write("};\n")
