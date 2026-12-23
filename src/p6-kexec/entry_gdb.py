"""Run by gdb for kexec.py: the state in which the firmware layer and then the kernel are entered.
usage: gdb -nx -batch -ex "python record = '<record dir>'" -x entry_gdb.py      (the rest is in <record dir>/gdb.json)

At the layer's first instruction and at the kernel's, <layer|kernel>.json gets for every thread of the machine all registers
QEMU's stub has, and <layer|kernel>.monitor.txt QEMU's own view of the processors, the interrupt controllers and which PCI
devices may be masters of the bus. Between the two, dma.json: the processor that enters the layer runs in a loop of 3000
million instructions and nothing else runs, so what differs afterwards in the RAM was written by a device or by a
thread waiting in OPAL; the 64-KiB blocks that differ are listed, with QEMU's RAM (a file) read before and after.
At the kernel's entry also what tests/p6/kernel_entry_check.py reads: registers.txt, monitor.txt, low.bin, fb.bin.
gdb.ready, layer.done and kernel.done say how far it is. Then gdb lets go of the machine, which runs on.
"""
import hashlib
import json
import mmap
import os
import re
import struct
import sys

import gdb

BLOCK = 1 << 16
SPIN = 3000 * 1000 * 1000
MASK = (1 << 64) - 1
at = json.load(open(os.path.join(record, "gdb.json")))        # noqa: F821  record is set on gdb's command line


def path(name):
    return os.path.join(record, name)                         # noqa: F821


def write(name, text=""):
    with open(path(name) + ".part", "w") as f:
        f.write(text)
    os.rename(path(name) + ".part", path(name))


def value(name):
    return int(gdb.parse_and_eval("$" + name).cast(gdb.lookup_type("unsigned long"))) & MASK


def threads():
    """per thread (its PIR) every register; a vector or a floating-point register as its bytes"""
    here, all_ = gdb.selected_thread(), {}
    for t in sorted(gdb.selected_inferior().threads(), key=lambda t: t.num):
        t.switch()
        frame, regs = gdb.newest_frame(), {}
        for r in frame.architecture().registers():
            try:
                v = frame.read_register(r)
                regs[r.name] = "%x" % (int(v) & MASK) if v.type.code == gdb.TYPE_CODE_INT or v.type.code == gdb.TYPE_CODE_PTR \
                    else bytes(v.bytes).hex()
            except (gdb.error, AttributeError):
                pass
        all_["%x" % int(regs["pir"], 16)] = regs
    here.switch()
    return {"entered": "%x" % value("pir"), "threads": all_}


def state(name):
    write(name + ".json", json.dumps(threads(), indent=1))
    text = ""
    for command in "info version", "info registers -a", "info pic", "info mtree":
        text += "(qemu) %s\n%s\n" % (command, gdb.execute("monitor " + command, to_string=True))
    write(name + ".monitor.txt", text)


def digests():
    """the 64-KiB blocks of the RAM; None for one never touched"""
    size, out = os.path.getsize(at["ram"]), []
    zero = bytes(BLOCK)
    with open(at["ram"], "rb") as f, mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ) as m:
        for i in range(0, size, BLOCK):
            b = m[i:i + BLOCK]
            out.append(None if b == zero else hashlib.blake2b(b, digest_size=16).digest())
    return out


def watch():
    """entry: bdnz entry; the breakpoint is on the word after it, which is put back as nothing else was changed"""
    pc, ctr = value("pc"), value("ctr")
    inferior = gdb.selected_inferior()
    word = bytes(inferior.read_memory(pc, 4))
    inferior.write_memory(pc, struct.pack(">I", 0x42000000))
    gdb.execute("set $ctr = %d" % SPIN)
    before = digests()
    stop = gdb.Breakpoint("*0x%x" % (pc + 4), type=gdb.BP_HARDWARE_BREAKPOINT)
    gdb.execute("continue")
    if value("pc") != pc + 4:
        raise gdb.GdbError("the loop at the layer's entry did not come to its end: pc 0x%x" % value("pc"))
    after = digests()
    stop.delete()
    inferior.write_memory(pc, word)
    gdb.execute("set $ctr = %d" % ctr)
    gdb.execute("set $pc = %d" % pc)
    changed = [i * BLOCK for i in range(len(before)) if before[i] != after[i]]
    write("dma.json", json.dumps({"instructions": SPIN, "blocks": len(before), "written": sum(b is not None for b in before),
                                  "changed": ["%x" % a for a in changed]}, indent=1))


def stop_at(address, real_mode):
    b = gdb.Breakpoint("*0x%x" % address, type=gdb.BP_HARDWARE_BREAKPOINT)
    write("gdb.ready")
    while True:
        gdb.execute("continue")
        if value("pc") == address and not (real_mode and value("msr") & 0x30):
            break
    b.delete()


def kernel_entry():
    image = open(at["kernel"], "rb").read()
    off = 28
    for _ in range(struct.unpack_from(">I", image, 16)[0]):
        cmd, size = struct.unpack_from(">II", image, off)
        if cmd == 5:                                          # LC_UNIXTHREAD of a ppc kernel: srr0
            return struct.unpack_from(">I", image, off + 16)[0]
        off += size
    raise gdb.GdbError("the kernel file names no entry")


gdb.execute("set pagination off")
gdb.execute("set confirm off")
gdb.execute("set architecture powerpc:common64")
gdb.execute("set endian big")
gdb.execute("target remote 127.0.0.1:%d" % at["stub"])
stop_at(int(at["layer"], 0), True)
state("layer")
if at["ram"]:
    watch()
write("layer.done")

stop_at(kernel_entry(), True)
state("kernel")
write("registers.txt", "".join("%s 0x%016x\n" % (n, value(n)) for n in ["pc", "msr", "lr", "ctr", "cr"] + ["r%d" % i for i in range(32)]))
# QEMU's view of the thread that entered: gdb's thread n is its processor n - 1, and skiboot does not always take the first
views = gdb.execute("monitor info registers -a", to_string=True)
number = gdb.selected_thread().num - 1
write("monitor.txt", gdb.execute("monitor info version", to_string=True)
      + re.search(r"^CPU#%d\n(.*?)(?=^CPU#|\Z)" % number, views.replace("\r", ""), re.M | re.S)[1])
if at["ram"]:
    with open(at["ram"], "rb") as f:
        for name, start, size in ("low.bin", 0, 0x2000000), ("fb.bin", 0x1E000000, 0x300000):
            f.seek(start)
            with open(path(name), "wb") as g:
                g.write(f.read(size))
write("kernel.done")
gdb.execute("detach")
sys.stdout.flush()
