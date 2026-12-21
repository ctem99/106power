"""gdb commands for a 32-bit ppc xnu kernel stopped in QEMU, on the symbol file names.py makes.
gdb.sh loads both.

  xnu-where [frames]   the function and offset of pc, of lr and of each return address on the back chain
  xnu-panic            the panic text, and the functions of the addresses in it
  xnu-regs             the registers, with the functions the addresses in them lie in

They do for a kernel without debug information what xnu-1228.15.4's kgmacros do with it (showcurrentstacks,
paniclog). gdb's own `backtrace` is of no use here: it looks for return addresses where the ELF ABI keeps them (4
bytes into a frame), Mac OS X keeps them 8 bytes into the caller's frame (xnu-1228.15.4 osfmk/ppc/model_dep.c,
dump_backtrace: LRindex 2).

A breakpoint in the kernel is a hardware one (`hbreak ppc_init`). Commands act on the thread of the stub that is
selected; `thread apply all xnu-where` shows every processor.
"""
import re

import gdb

# MSR's bits counted from the lowest: QEMU 11.1.4 target/ppc/cpu.h, MSR_SF to MSR_LE
MSR_BITS = ((63, 'SF'), (60, 'HV'), (25, 'VEC'), (23, 'VSX'), (15, 'EE'), (14, 'PR'), (13, 'FP'), (12, 'ME'),
            (5, 'IR'), (4, 'DR'), (1, 'RI'), (0, 'LE'))
FRAMES = 34                     # as many as xnu prints: model_dep.c, DUMPFRAMES
SPRS = ('srr0', 'srr1', 'hsrr0', 'hsrr1', 'dar', 'dsisr', 'pvr')


def register(name):
    return int(gdb.parse_and_eval('$' + name)) & 0xFFFFFFFFFFFFFFFF


def address(value):
    """a register's value as an address: 32 bits of it when the processor runs in 32-bit mode"""
    return value if register('msr') >> 63 else value & 0xFFFFFFFF


def located(addr, returned=False):
    """'function+0x10' for an address, None outside what the symbol file names. A return address belongs to the call
    before it: where that call ends its function, as one to panic() may, the address itself lies in the next one."""
    at = addr - 4 if returned else addr
    if at < 0:
        return None
    said = gdb.format_address(at, gdb.current_progspace(), gdb.selected_inferior().architecture())
    found = re.fullmatch(r'0x[0-9a-f]+ <(.*?)(?:\+(\d+))?>', said)
    if found is None:
        return None
    return '%s+0x%x' % (found.group(1), int(found.group(2) or 0) + addr - at)


def name(addr, returned=False):
    return located(addr, returned) or '(no name)'


def memory(addr, size):
    return bytes(gdb.selected_inferior().read_memory(addr, size))


def word(addr):
    return int.from_bytes(memory(addr, 4), 'big')


class Physical:
    """reads physical addresses. The kernel's own image lies at the same physical as virtual address, and is read this
    way whatever the processor's address translation is at the stop."""

    def packet(self, text):
        connection = gdb.selected_inferior().connection
        if not isinstance(connection, gdb.RemoteTargetConnection):
            return b''
        return connection.send_packet(text)

    def __enter__(self):
        self.before = self.packet('qqemu.PhyMemMode')       # b'' from a stub that has no such mode
        if self.before:
            self.packet('Qqemu.PhyMemMode:1')

    def __exit__(self, *_):
        if self.before:
            self.packet(b'Qqemu.PhyMemMode:' + self.before)


def symbol(name):
    try:
        return int(gdb.parse_and_eval("(unsigned long) &'%s'" % name))
    except gdb.error as e:
        raise gdb.GdbError('%s: %s' % (name, e))


class Command(gdb.Command):
    def __init__(self):
        super().__init__(self.name, gdb.COMMAND_STATUS)

    def invoke(self, argument, from_tty):
        if gdb.selected_thread() is None:
            raise gdb.GdbError('%s: no machine attached (target remote :<port>)' % self.name)
        self.run(argument.strip())


class Where(Command):
    """The function and offset of pc, lr and the back chain: xnu-where [frames]

The first return address on the back chain is that of the function pc is in, or, before that function has made its
frame and in one that makes none, that of its caller; lr then holds the function's own. lr is left from the last
call where the function has made calls of its own. An interrupt's frame points to the stack it came from: the
function interrupted is not named there, its address is in srr0 (xnu-regs) until the next interrupt."""

    name = 'xnu-where'

    def run(self, argument):
        try:
            limit = int(argument, 0) if argument else FRAMES
        except ValueError:
            raise gdb.GdbError('usage: xnu-where [frames]')
        pc, lr, frame = (address(register(r)) for r in ('pc', 'lr', 'r1'))
        print('pc  0x%08x  %s' % (pc, name(pc)))
        print('lr  0x%08x  %s' % (lr, name(lr, returned=True)))
        seen = set()
        for number in range(limit + 1):
            if frame == 0:
                return
            if frame & 0xF:
                print('back chain ends: frame 0x%08x is not aligned' % frame)
                return
            if frame in seen:
                print('back chain ends: frame 0x%08x comes a second time' % frame)
                return
            seen.add(frame)
            try:
                if number:
                    back = word(frame + 8)
                    print('#%-2d 0x%08x  %s  (frame 0x%08x)' % (number, back, name(back, returned=True), frame))
                frame = word(frame)
            except gdb.MemoryError:
                print('back chain ends: frame 0x%08x cannot be read (MSR 0x%x)' % (frame, register('msr')))
                return
        if frame:
            print('back chain goes on: xnu-where <frames> shows more than %d' % limit)


class Panic(Command):
    """The panic text (debug_buf up to debug_buf_ptr, as paniclog of kgmacros) and the functions of its addresses"""

    name = 'xnu-panic'

    def run(self, argument):
        start, pointer, panicked = symbol('debug_buf'), symbol('debug_buf_ptr'), symbol('panicstr')
        with Physical():
            try:
                end, panicked = word(pointer), word(panicked)
                size = word(symbol('debug_buf_size'))
                if start < end <= start + min(size, 0x10000):
                    text = memory(start, end - start)
                else:
                    text = b''
            except gdb.MemoryError as e:
                raise gdb.GdbError('xnu-panic: %s' % e)
        if not text:
            print('no panic text (panicstr 0x%08x, debug_buf 0x%08x, debug_buf_ptr 0x%08x)' % (panicked, start, end))
            return
        if not panicked:
            print('not in a panic (panicstr is 0); the buffer holds:')
        text = text.replace(b'\0', b'').decode('latin-1')
        print(text.rstrip('\n'))
        named = {}
        for found in re.finditer(r'\b0x([0-9a-fA-F]{5,8})\b', text):
            addr = int(found.group(1), 16)
            place = located(addr, returned=True)
            if place:
                named.setdefault(addr, place)
        if named:
            print('addresses in it:')
            for addr, place in named.items():
                print('    0x%08x  %s' % (addr, place))


class Regs(Command):
    """The registers: pc, msr with its bits, lr, ctr, cr, xer, r0-r31 and what the last interrupt left"""

    name = 'xnu-regs'

    def run(self, argument):
        msr = register('msr')
        bits = ' '.join(b for n, b in MSR_BITS if msr >> n & 1)
        print('pc    %016x  %s' % (register('pc'), name(address(register('pc')))))
        print('msr   %016x  %s' % (msr, bits or '-'))
        print('lr    %016x  %s' % (register('lr'), name(address(register('lr')), returned=True)))
        print('ctr   %016x  %s' % (register('ctr'), name(address(register('ctr')))))
        print('cr    %08x          xer %08x' % (register('cr'), register('xer')))
        for i in range(32):
            value = register('r%d' % i)
            place = located(address(value)) if address(value) >= 0x1000 else None
            print(('r%-4d %016x  %s' % (i, value, place or '')).rstrip())
        for spr in SPRS:
            try:
                value = register(spr)
            except (gdb.error, TypeError):
                continue                        # a stub that does not list it
            place = located(address(value)) if spr in ('srr0', 'hsrr0') else None
            print(('%-5s %016x  %s' % (spr, value, place or '')).rstrip())


for command in (Where, Panic, Regs):
    command()
