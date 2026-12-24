"""gdb commands for a ppc xnu kernel, 32-bit or 64-bit, stopped in QEMU, on the symbol file names.py makes.
gdb.sh loads both, and before them the layout names.py takes from a 64-bit kernel's build ($xnu_pointer and the offsets
of its structures); a kernel without one is a 32-bit one.

  xnu-where [frames]   the function and offset of pc, of lr and of each return address on the back chain
  xnu-panic            the panic text, and the functions of the addresses in it
  xnu-regs             the registers, with the functions the addresses in them lie in

They do for a kernel without debug information what xnu-1228.15.4's kgmacros do with it (showcurrentstacks,
paniclog). gdb's own `backtrace` is of no use here: it looks for return addresses where the ELF ABI keeps them (4
bytes into a frame), Mac OS X keeps them 8 bytes into the caller's frame (xnu-1228.15.4 osfmk/ppc/model_dep.c,
dump_backtrace: LRindex 2), a 64-bit kernel 16 (xnu-1504.15.3 osfmk/ppc/asm.h, FM_LR_SAVE).

A breakpoint in the kernel is a hardware one (`hbreak ppc_init`). Commands act on the thread of the stub that is
selected; `thread apply all xnu-where` shows every processor, and xnu-cpus says which thread is which processor.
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


def setting(name):
    """a number of the layout, None where names.py gave none"""
    value = gdb.convenience_variable('xnu_' + name)
    return None if value is None else int(value)


def in_program(msr):
    """whether a 64-bit kernel's processor is in a program, whose addresses can be the same as the kernel's. A 32-bit
    kernel's names are given either way"""
    return bool(setting('pointer') and msr >> 14 & 1)


def memory(addr, size):
    return bytes(gdb.selected_inferior().read_memory(addr, size))


def word(addr):
    return int.from_bytes(memory(addr, 4), 'big')


def pointer(addr):
    return int.from_bytes(memory(addr, setting('pointer') or 4), 'big')


class Savearea:
    """what the handlers of a 64-bit kernel kept of the state an exception interrupted (osfmk/ppc/savearea.h)"""

    def __init__(self, at):
        self.before, self.thread, self.pc, self.msr, self.lr, self.r1, self.dar = (
            pointer(at + setting(n)) for n in ('SAVprev', 'SAVact', 'savesrr0', 'savesrr1', 'savelr', 'saver1', 'savedar'))
        self.dsisr, self.exception = (word(at + setting(n)) for n in ('savedsisr', 'saveexception'))

    def kind(self):
        """the exception's name in the kernel's own table, trap_type of osfmk/ppc/trap.c"""
        number = self.exception // 4                    # T_VECTOR_SIZE, osfmk/ppc/exception.h
        try:
            with Physical():                            # the page of the table need not be in the hash table
                if number < word(symbol('TRAP_TYPES')):
                    return memory(pointer(symbol('trap_type') + 8 * number), 64).split(b'\0')[0].decode('latin-1')
        except (gdb.GdbError, gdb.MemoryError):
            pass
        return 'not in trap_type'


def saveareas():
    """those of the thread the processor runs (sprg1), the newest first: hw_exception.s puts each on ACT_MACT_PCB"""
    if setting('ACT_MACT_PCB') is None:
        return
    seen = set()
    try:
        thread = register('sprg1')
        at = pointer(thread + setting('ACT_MACT_PCB'))
        while at and at not in seen:
            seen.add(at)
            area = Savearea(at)
            if area.thread != thread:
                return
            yield area
            at = area.before
    except gdb.MemoryError as e:
        print('the saveareas of the thread end here: %s' % e)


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
call where the function has made calls of its own. An interrupt's frame points to the stack it came from.

In a 32-bit kernel the function interrupted is not named there, its address is in srr0 (xnu-regs) until the next
interrupt. In a 64-bit kernel each exception on the stack is told, and pc, lr and the frames behind it are those of
the function it interrupted, from the savearea of the running thread. A program ends the chain: its addresses are its
own and have no names here."""

    name = 'xnu-where'

    def run(self, argument):
        try:
            limit = int(argument, 0) if argument else FRAMES
        except ValueError:
            raise gdb.GdbError('usage: xnu-where [frames]')
        pc, lr, frame = (address(register(r)) for r in ('pc', 'lr', 'r1'))
        if in_program(register('msr')):
            self.program(pc, register('msr'))
            return
        self.state(pc, lr)
        areas, seen, inner, number = saveareas(), set(), True, 0
        area = next(areas, None)
        while True:
            if frame == 0:
                if area is None or not area.exception and not area.pc:      # a thread that has never been in a program
                    return
                print('back chain ends; the thread has an exception that it does not lead to')
            if area and frame in (0, area.r1):          # the handler's frame points to the stack it came from
                print('exception 0x%02x, %s: DAR 0x%x, DSISR 0x%08x, MSR 0x%x'
                      % (area.exception, area.kind(), area.dar, area.dsisr, area.msr))
                if in_program(area.msr):
                    self.program(area.pc, area.msr)
                    return
                self.state(area.pc, area.lr)
                frame, inner, area = area.r1, True, next(areas, None)
                continue
            if number == limit and not inner:
                print('back chain goes on: xnu-where <frames> shows more than %d' % limit)
                return
            if frame & 0xF:
                print('back chain ends: frame 0x%08x is not aligned' % frame)
                return
            if frame in seen:
                print('back chain ends: frame 0x%08x comes a second time' % frame)
                return
            seen.add(frame)
            try:
                if not inner:                           # the innermost function keeps no return address in its own frame
                    number += 1
                    back = pointer(frame + 2 * (setting('pointer') or 4))
                    print('#%-2d 0x%08x  %s  (frame 0x%08x)' % (number, back, name(back, returned=True), frame))
                frame = pointer(frame)
            except gdb.MemoryError:
                print('back chain ends: frame 0x%08x cannot be read (MSR 0x%x)' % (frame, register('msr')))
                return
            inner = False

    @staticmethod
    def state(pc, lr):
        print('pc  0x%08x  %s' % (pc, name(pc)))
        print('lr  0x%08x  %s' % (lr, name(lr, returned=True)))

    @staticmethod
    def program(pc, msr):
        print('pc  0x%08x  in a %d-bit program' % (pc, 64 if msr >> 63 else 32))


class Cpus(Command):
    """The processors of a 64-bit kernel, a line for each: xnu-cpus [number]

gdb's thread, the kernel's number of the processor, its PIR, the kernel's thread it runs and where it is. The number is
that of the per_proc sprg0 points to; a hardware thread the kernel has not started has none. With a number, that
processor is selected for the commands that follow."""

    name = 'xnu-cpus'

    def run(self, argument):
        try:
            wanted = int(argument, 0) if argument else None
        except ValueError:
            raise gdb.GdbError('usage: xnu-cpus [number]')
        if setting('PP_CPU_NUMBER') is None:
            raise gdb.GdbError('xnu-cpus: the layout of a 64-bit kernel is needed')
        before = gdb.selected_thread()
        running, programs, found = 0, 0, None
        for thread in sorted(gdb.selected_inferior().threads(), key=lambda t: t.num):
            thread.switch()
            number, msr, pc = processor(), register('msr'), register('pc')
            if number is None:
                if wanted is None:
                    print('thread %-4d not started    PIR 0x%03x' % (thread.num, register('pir')))
                continue
            running += 1
            programs += in_program(msr)
            if number == wanted:
                found = thread
            if wanted in (None, number):
                print('thread %-4d processor %-4d PIR 0x%03x  runs 0x%x  %s' % (thread.num, number, register('pir'), register('sprg1'),
                      'in a program' if in_program(msr) else name(address(pc))))
        (found or before).switch()
        if wanted is None:
            print('%d processors, %d of them in a program' % (running, programs))
        elif found is None:
            raise gdb.GdbError('xnu-cpus: no processor has the number %d' % wanted)


def processor():
    """the kernel's number of the processor that is selected, None before the kernel has given it a per_proc"""
    at = register('sprg0')                      # its real address, start.s
    if not at:
        return None
    try:
        with Physical():
            return int.from_bytes(memory(at + setting('PP_CPU_NUMBER'), 2), 'big')
    except gdb.MemoryError:
        return None


class Panic(Command):
    """The panic text (debug_buf up to debug_buf_ptr, as paniclog of kgmacros) and the functions of its addresses"""

    name = 'xnu-panic'

    def run(self, argument):
        start, ends, panicked = symbol('debug_buf'), symbol('debug_buf_ptr'), symbol('panicstr')
        with Physical():
            try:
                end, panicked = pointer(ends), pointer(panicked)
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
        digits, exact = '5,16' if setting('pointer') else '5,8', set()
        if setting('pointer'):                          # a saved state's pc is the instruction itself, a program's has no name here
            for pc, msr in re.findall(r'\bPC=0x([0-9a-fA-F]+); MSR=0x([0-9a-fA-F]+)', text):
                if not in_program(int(msr, 16)):
                    exact.add(int(pc, 16))
            text = re.sub(r'\bPC=0x[0-9a-fA-F]+; (MSR=0x([0-9a-fA-F]+).*?) LR=0x[0-9a-fA-F]+',
                          lambda m: m.group(1) if in_program(int(m.group(2), 16)) else m.group(0), text)
        for found in re.finditer(r'\b0x([0-9a-fA-F]{%s})\b' % digits, text):
            addr = int(found.group(1), 16)
            if setting('pointer') and addr < 0x1000:                                   # with its zeros, but no address
                continue
            place = located(addr, returned=addr not in exact)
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
        program = in_program(msr)               # whose addresses have no names here
        told = (lambda value, returned=False: 'in a program') if program else name
        bits = ' '.join(b for n, b in MSR_BITS if msr >> n & 1)
        print('pc    %016x  %s' % (register('pc'), told(address(register('pc')))))
        print('msr   %016x  %s' % (msr, bits or '-'))
        print('lr    %016x  %s' % (register('lr'), told(address(register('lr')), returned=True)))
        print('ctr   %016x  %s' % (register('ctr'), told(address(register('ctr')))))
        print('cr    %08x          xer %08x' % (register('cr'), register('xer')))
        for i in range(32):
            value = register('r%d' % i)
            place = located(address(value)) if address(value) >= 0x1000 and not program else None
            print(('r%-4d %016x  %s' % (i, value, place or '')).rstrip())
        for spr in SPRS:
            try:
                value = register(spr)
            except (gdb.error, TypeError):
                continue                        # a stub that does not list it
            place = located(address(value)) if spr in ('srr0', 'hsrr0') else None
            print(('%-5s %016x  %s' % (spr, value, place or '')).rstrip())


for command in (Where, Cpus, Panic, Regs):
    command()
