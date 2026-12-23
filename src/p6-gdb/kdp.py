#!/usr/bin/env python3
"""Talks to the debugger of a stopped ppc kernel over the serial line that is also its console.

usage: kdp.py [-k <mach_kernel>] [-c <command>] ... [--log <file>] <line>

<line> is one of
  -- <program> [<argument> ...]   a program that carries the line on its input and output; it gets a terminal of its own. For the
                                  console of an IBM Power machine: -- tools/s822-access/ipmi sol activate usesolkeepalive
  --fd <number>[,<number>]        descriptors this process has been given: for both ways, or one to read and one to write
  --device <path>                 a serial device or a pseudo-terminal
  --connect <host>:<port> or <path of a socket>      for a serial line of QEMU's (-serial tcp:..., unix:...,server)

The kernel is one with src/p6-xnu/patches/0701-debugger-over-opal-console.patch, started with the boot-args
  kdp_match_name=serial debug=0x4      a panic waits for this program; debug=0x5 stops the kernel at its start too
-k names the same kernel's file: its symbols serve as addresses and name the places shown (best mach_kernel.sys, which has the
static ones too).

Without -c it is the console: what the kernel writes is shown, what is typed goes to it. Control-] stops a running kernel (it must
read its keyboard on the line: serial=2 or 3; this sends control-_ three times), and control-\\ ends the program. When the kernel
stops, by a panic, a breakpoint or that key, the prompt "kdp> " takes commands. With -c the program waits until the kernel
is stopped, does each command and ends; answers go to its output, the console's text to its error output. --log keeps all
characters of the line as they came.

Commands; numbers are hexadecimal, an <address> is one, a name of the kernel's or a register with a $ in front, with +<number> or
-<number> behind:
  r                        the registers at the stop, all 64 bits of them; msr is SRR1, with the bits that tell the interrupt
  set <register> <value>   changes one: r0 to r31, pc, msr, cr, xer, lr, ctr
  bt                       the calls that led here
  x <address> [<bytes>]    memory as the kernel's translation shows it
  xp <address> [<bytes>]   memory by its real address, also above 4 GB
  text <address>           the text that begins there
  save <address> <bytes> <file>      memory into a file; savep by the real address
  w <address> <word> ...   writes 32-bit words and reads them back
  b <address>, d <address>, bl       sets a breakpoint, deletes one, lists them
  s                        one instruction
  c                        goes on until the next stop
  goon                     after a panic: lets panic() return, then goes on
  info                     the processors that run, the protocol's version
  break                    stops a running kernel, as control-] does
  detach                   ends the connection: breakpoints go, the kernel goes on (after a panic it stays and waits)
  quit                     ends this program; the kernel stays as it is, and a later kdp.py goes on from there

How the line is used: a request and its answer are frames of printable text, "{k", base64 of the packet and its CRC-32, "}";
everything else on the line is the console's text. A stopped kernel that hears nothing says so every two seconds, with the sequence
number it waits for. Nothing is sent before that was heard, and a request is repeated when the kernel shows that it, or its answer,
was lost; so no time is taken for granted, and nothing is typed into a kernel that runs.

Sources: xnu-1228.15.4 osfmk/kdp/kdp_protocol.h, kdp.c, kdp_udp.c, ml/ppc/kdp_vm.c, osfmk/mach/ppc/_structs.h.
Exits 0; with -c 1 when a command failed or the line ended; 2 on a usage or read error.
"""
import argparse
import base64
import bisect
import binascii
import os
import pty
import queue
import re
import select
import socket
import struct
import sys
import termios
import threading
import time
import tty

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))     # python3 -I leaves it out
import names                                                       # noqa: E402

(CONNECT, DISCONNECT, HOSTINFO, VERSION, MAXBYTES, READMEM, WRITEMEM, READREGS, WRITEREGS, LOAD, IMAGEPATH, SUSPEND, RESUME,
 EXCEPTION, TERMINATION, BREAK_SET, BREAK_REMOVE) = range(17)
ERRORS = {1: 'already connected', 2: 'too many bytes', 3: 'no such registers', 100: 'no room for another breakpoint',
          101: 'no breakpoint there', 102: 'a trap stands there already'}
EXCEPTIONS = {1: 'memory access', 2: 'instruction', 3: 'arithmetic', 4: 'emulation', 5: 'software', 6: 'breakpoint'}
PORT = 41139                                            # KDP_REMOTE_PORT
MAX_DATA = 1024                                         # MAX_KDP_DATA_SIZE
STATE64 = '>34QI3QI'                                    # ppc_thread_state64, packed to 4 bytes
REGISTERS = ['pc', 'msr'] + ['r%d' % i for i in range(32)] + ['cr', 'xer', 'lr', 'ctr', 'vrsave']
MSR_SE = 0x400
BREAKPOINTS = 100                                       # MAX_BREAKPOINTS
FRAME = re.compile(rb'\{k([A-Za-z0-9+/]+)\}')
PART = re.compile(rb'\{(k[A-Za-z0-9+/]{0,2100})?\Z')    # a frame that may still come to its end
BREAK = b'\x1f\x1f\x1f'
GONE = 15                                               # s without a frame after which a kernel told to go on is taken to have done so


class Lost(Exception):
    """the line has ended"""


class Refused(Exception):
    """the kernel, or this program, cannot do what was asked"""


def frame(packet):
    return b'{k' + base64.b64encode(packet + struct.pack('>I', binascii.crc32(packet))).rstrip(b'=') + b'}'


def unframe(digits):
    """the packet, or None when the frame is damaged"""
    try:
        data = base64.b64decode(digits + b'=' * (-len(digits) % 4), validate=True)
    except binascii.Error:
        return None
    return data[:-4] if len(data) > 4 and struct.unpack('>I', data[-4:])[0] == binascii.crc32(data[:-4]) else None


class Line:
    """two descriptors; a thread reads all the time, so that nothing is lost while nobody asks"""

    def __init__(self, reads, writes, log=None):
        self.reads, self.writes, self.log, self.queue = reads, writes, log, queue.Queue()
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                data = os.read(self.reads, 65536)
            except OSError:                             # a pseudo-terminal whose program has ended
                data = b''
            if data and self.log:
                self.log.write(data)
                self.log.flush()
            self.queue.put(data)
            if not data:
                return

    def read(self, wait):
        """what has come, after at most wait seconds; b'' for nothing"""
        try:
            data = self.queue.get(timeout=wait) if wait else self.queue.get_nowait()
        except queue.Empty:
            return b''
        if not data:
            self.queue.put(data)
            raise Lost('the line has ended')
        return data

    def write(self, data):
        while data:
            try:
                data = data[os.write(self.writes, data):]
            except OSError as e:
                raise Lost('the line takes nothing: %s' % e) from e


class Client:
    """The debugger's side of the connection. text is called with the console's characters, damage counts what was not usable.
    connected and wanted are what the kernel last said of itself; stopped is None until the first word of it."""

    def __init__(self, line, text=lambda data: None, kernel=None):
        self.line, self.text, self.rest = line, text, b''
        self.stopped = self.connected = self.wanted = self.reason = None
        self.seq, self.said, self.sent, self.repeated, self.damaged, self.answers = None, 0, 0, 0, 0, []
        self.heard = 0.0                                # when the last sound frame came
        self.own = {}                                   # breakpoints, for a kernel whose table has no name
        self.places, self.symbols = [], {}
        if kernel:
            for at, section, name, _ in kernel.names():
                self.symbols.setdefault(name, at)
                if section and kernel.sections[section - 1][3]:
                    self.places.append((at, name))

    # the line

    def pump(self, wait=0.0):
        """takes in what has come: text goes on to its reader, frames change the state"""
        data = self.line.read(wait)
        if not data:
            return False
        self.rest += data
        while True:
            m = FRAME.search(self.rest)
            if not m:
                break
            self.text(self.rest[:m.start()])
            self.rest = self.rest[m.end():]
            packet = unframe(m.group(1))
            if packet is not None:
                self.heard = time.monotonic()
                self.take(packet)
            elif len(m.group(1)) < 12:                  # shorter than any frame: text after all
                self.text(m.group(0))
            else:
                self.damaged += 1
        m = PART.search(self.rest)
        keep = m.start() if m else len(self.rest)
        self.text(self.rest[:keep])
        self.rest = self.rest[keep:]
        return True

    def take(self, packet):
        if len(packet) == 6 and packet[:4] == b'STOP':
            self.stopped, self.connected, self.wanted = True, bool(packet[4]), packet[5]
            self.said += 1
        elif len(packet) >= 50 and packet[12:14] == b'\x08\x00' and packet[23] == 17:
            data = packet[42:]
            kind, seq, reply = data[0] >> 1, data[1], data[0] & 1
            if reply:
                self.answers.append((kind, seq, data[8:]))
            elif kind == EXCEPTION and len(data) >= 28:
                self.reason = struct.unpack_from('>4I', data, 12)[1]
                self.stopped = self.connected = True
                self.send(EXCEPTION, seq, b'', 1)       # as often as it comes: the last answer may have been lost

    def send(self, kind, seq, data, reply=0):
        """in the Ethernet, IP and UDP headers the kernel's side looks for"""
        body = struct.pack('>BBHI', kind << 1 | reply, seq, 8 + len(data), 0) + data
        udp = struct.pack('>4H', PORT, PORT, 8 + len(body), 0)
        ip = struct.pack('>BBHHHBBH4s4s', 0x45, 0, 28 + len(body), 0, 0, 60, 17, 0, b'\x0a\0\0\1', b'\xab\xad\xba\xbe')
        self.sent += 1
        self.line.write(frame(b'serial' + b'\x02\0\0\0\0\1' + b'\x08\0' + ip + udp + body))

    def wait_stop(self, until=None):
        """until the kernel is stopped and connected; until(): gives up when it says so"""
        while not self.stopped:
            self.pump(0.2)
            if until and until():
                raise Refused('the kernel did not stop')
        while self.seq is None or not self.connected:
            self.attach(until)

    def attach(self, until=None):
        said = self.said
        while self.said == said:                        # its next word says where it is
            self.pump(0.2)
            if until and until():
                raise Refused('the kernel says nothing')
        if self.connected:                              # by an earlier client: this one goes on in its place
            self.seq = self.wanted
        else:
            self.seq, self.own = 0, {}
            self.request(CONNECT, struct.pack('>HH', PORT, PORT) + b'kdp.py\0\0', '>I')

    def request(self, kind, data=b'', form=''):
        """one request, repeated until its answer is there; the answer's numbers as form names them, and what follows them"""
        if not self.stopped:
            raise Refused('the kernel runs')
        while self.pump():                              # words of it that are old by now
            pass
        need = 2 if kind == RESUME else 1               # one may have been on its way: a kernel that runs must get nothing
        while True:
            self.answers.clear()
            self.send(kind, self.seq, data)
            said = self.said
            self.heard = time.monotonic()
            while True:
                self.pump(0.2)
                answer = next((x for k, s, x in self.answers if (k, s) == (kind, self.seq)), None)
                if answer is not None and len(answer) >= struct.calcsize(form):
                    self.seq = (self.seq + 1) & 0xFF
                    self.connected = kind != DISCONNECT
                    size = struct.calcsize(form)
                    numbers = struct.unpack(form, answer[:size])
                    if form[1:2] == 'I' and kind not in (HOSTINFO, VERSION, MAXBYTES) and numbers[0]:
                        raise Refused(ERRORS.get(numbers[0], 'error %d' % numbers[0]))
                    return numbers, answer[size:]
                if kind == RESUME and (self.reason or time.monotonic() - self.heard > GONE):
                    self.seq = (self.seq + 1) & 0xFF    # it went on, its answer was lost
                    return (), b''
                if self.said - said >= need:
                    break
            if not self.connected and kind != CONNECT:  # it had given this client up
                if kind == DISCONNECT:
                    return (), b''
                self.attach()
            elif self.wanted not in (self.seq, (self.seq + 1) & 0xFF):
                self.seq = self.wanted
            self.repeated += 1

    # what a stopped kernel can be asked

    def registers(self):
        _, data = self.request(READREGS, struct.pack('>II', 0, 5), '>I')
        return dict(zip(REGISTERS, struct.unpack_from(STATE64, data)))

    def set_registers(self, values):
        self.request(WRITEREGS, struct.pack('>II', 0, 5) + struct.pack(STATE64, *(values[r] for r in REGISTERS)), '>I')

    def pieces(self, address, count):
        while count:
            size = min(count, MAX_DATA)
            yield address & 0xFFFFFFFF, size
            address, count = address + size, count - size

    def read(self, address, count):
        out = b''
        for at, size in self.pieces(address, count):
            _, data = self.request(READMEM, struct.pack('>II', at, size), '>I')
            out += data[:size]
            if len(data) < size:
                raise Refused('no memory at 0x%x' % (at + len(data)))
        return out

    def write(self, address, data):
        """the kernel does not say whether it could: it is read back"""
        at = 0
        for place, size in self.pieces(address, len(data)):
            self.request(WRITEMEM, struct.pack('>II', place, size) + data[at:at + size], '>I')
            at += size
        if self.read(address, len(data)) != data:
            raise Refused('0x%x does not hold what was written' % address)

    def word(self, name):
        return struct.unpack('>I', self.read(self.symbol(name), 4))[0]

    def set_word(self, name, value):
        self.write(self.symbol(name), struct.pack('>I', value))

    def read_real(self, address, count):
        """by real addresses of 64 bits: kdp_vm.c has the switch and the high half in variables of its own, and its writes, by
        which they are set back, take no notice of them"""
        out = b''
        switch, high = self.symbol('kdp_trans_off'), self.symbol('kdp_src_high32')
        try:
            while count:
                size = min(count, 0x100000000 - (address & 0xFFFFFFFF))
                self.request(WRITEMEM, struct.pack('>III', high, 4, address >> 32), '>I')
                self.request(WRITEMEM, struct.pack('>III', switch, 4, 1), '>I')
                out += self.read(address, size)
                address, count = address + size, count - size
        finally:
            self.request(WRITEMEM, struct.pack('>III', switch, 4, 0), '>I')
            self.request(WRITEMEM, struct.pack('>III', high, 4, 0), '>I')
        return out

    def breakpoints(self):
        """from the kernel's own table: an earlier client may have set some"""
        if 'breakpoint_list' not in self.symbols:
            return sorted(self.own)
        table = struct.unpack('>%dI' % (2 * BREAKPOINTS), self.read(self.symbols['breakpoint_list'], 8 * BREAKPOINTS))
        return sorted(x for x in table[::2] if x)

    def set_breakpoint(self, address):
        if address & 3:
            raise Refused('0x%x is no address of an instruction' % address)
        self.read(address, 4)
        self.request(BREAK_SET, struct.pack('>I', address), '>I')
        self.own[address] = True

    def remove_breakpoint(self, address):
        self.request(BREAK_REMOVE, struct.pack('>I', address), '>I')
        self.own.pop(address, None)

    def resume(self):
        self.reason = None
        self.request(RESUME, struct.pack('>I', 0xFFFFFFFF))
        if not self.reason:                             # it can have stopped again already
            self.stopped = False

    def step(self, until=None):
        state = self.registers()
        here = state['pc']
        lifted = here in self.breakpoints()
        if lifted:
            self.remove_breakpoint(here)
        self.set_registers({**state, 'msr': state['msr'] | MSR_SE})
        self.resume()
        self.wait_stop(until)
        state = self.registers()
        self.set_registers({**state, 'msr': state['msr'] & ~MSR_SE})
        if lifted:
            self.set_breakpoint(here)

    def go(self, until=None):
        """goes on, over a breakpoint where the kernel stands"""
        if self.registers()['pc'] in self.breakpoints():
            self.step(until)
        self.resume()

    def detach(self):
        for address in self.breakpoints():
            self.remove_breakpoint(address)
        self.request(DISCONNECT)
        self.stopped, self.seq = None, None

    # names

    def symbol(self, name):
        if name not in self.symbols:
            raise Refused('no %s: name the kernel\'s file with -k' % name if not self.symbols else 'the kernel has no ' + name)
        return self.symbols[name]

    def place(self, address):
        i = bisect.bisect_right(self.places, (address, '\x7f')) - 1
        if i < 0 or address - self.places[i][0] > 0x10000:
            return ''
        return self.places[i][1] + ('+0x%x' % (address - self.places[i][0]) if address != self.places[i][0] else '')

    def address(self, text):
        m = re.fullmatch(r'(.+?)(?:([+-])(?:0x)?([0-9a-fA-F]+))?', text)
        base, sign, offset = m.groups()
        if base.startswith('$'):
            state = self.registers()
            if base[1:] not in state:
                raise Refused('no register ' + base[1:])
            value = state[base[1:]]
        elif base in self.symbols:
            value = self.symbols[base]
        elif re.fullmatch(r'(0x)?[0-9a-fA-F]+', base):
            value = int(base, 16)
        else:
            raise Refused('no address: ' + base)
        return value + (int(offset, 16) if offset else 0) * (-1 if sign == '-' else 1)


def dump(address, data, digits):
    for i in range(0, len(data), 16):
        row = data[i:i + 16]
        groups = ' '.join(row[k:k + 4].hex() for k in range(0, len(row), 4))
        yield '%0*x  %-35s  %s' % (digits, address + i, groups, ''.join(chr(c) if 32 <= c < 127 else '.' for c in row))


class Commands:
    def __init__(self, client, out):
        self.client, self.out = client, out

    def do(self, line):
        """True when the kernel runs on afterwards, 'quit' to end"""
        words = line.split()
        if not words:
            return False
        name, args = words[0], words[1:]
        try:
            return getattr(self, 'do_' + name)(*args)
        except AttributeError:
            if hasattr(self, 'do_' + name):
                raise
            raise Refused('no command %s; "help" lists them' % name) from None
        except (TypeError, ValueError) as e:
            raise Refused('%s: wrong words behind it (%s)' % (name, e)) from e

    def where(self):
        state = self.client.registers()
        self.out('stopped (%s) at 0x%08x %s' % (EXCEPTIONS.get(self.client.reason, 'waits for a debugger'), state['pc'],
                                               self.client.place(state['pc'])))

    def do_help(self):
        self.out(__doc__.split('\nCommands; ')[1].split('\nHow the line')[0].strip())

    def do_r(self):
        s = self.client.registers()
        for n in ('pc', 'lr', 'ctr'):
            self.out('%-4s %016x  %s' % (n, s[n], self.client.place(s[n])))
        self.out('msr  %016x  cr %08x  xer %016x' % (s['msr'], s['cr'], s['xer']))
        for i in range(0, 32, 4):
            self.out(' '.join('%-3s %016x' % ('r%d' % k, s['r%d' % k]) for k in range(i, i + 4)))

    def do_set(self, register, value):
        state = self.client.registers()
        if register not in state:
            raise Refused('no register ' + register)
        self.client.set_registers({**state, register: self.client.address(value)})

    def do_bt(self):
        s = self.client.registers()
        sp, seen = s['r1'] & 0xFFFFFFFF, 0
        self.out('%08x  %s' % (s['pc'], self.client.place(s['pc'])))
        self.out('%08x  %s (lr)' % (s['lr'], self.client.place(s['lr'])))
        while seen < 64:
            sp, = struct.unpack('>I', self.client.read(sp, 4))
            if not sp:
                return
            back, _, lr = struct.unpack('>3I', self.client.read(sp, 12))
            self.out('%08x  %s' % (lr, self.client.place(lr)))
            if back <= sp:
                return
            seen += 1

    def do_x(self, address, count='40'):
        at = self.client.address(address) & 0xFFFFFFFF
        for row in dump(at, self.client.read(at, int(count, 16)), 8):
            self.out(row)

    def do_xp(self, address, count='40'):
        at = self.client.address(address)
        for row in dump(at, self.client.read_real(at, int(count, 16)), 12):
            self.out(row)

    def do_text(self, address):
        at, found = self.client.address(address), b''
        while b'\0' not in found and len(found) < 0x10000:
            size = 256 - (at + len(found)) % 256
            found += self.client.read(at + len(found), size)
        self.out(found.split(b'\0')[0].decode('latin-1'))

    def do_save(self, address, count, file, real=False):
        at = self.client.address(address)
        data = (self.client.read_real if real else self.client.read)(at, int(count, 16))
        with open(file, 'wb') as f:
            f.write(data)
        self.out('%d bytes in %s' % (len(data), file))

    def do_savep(self, address, count, file):
        self.do_save(address, count, file, True)

    def do_w(self, address, *words):
        self.client.write(self.client.address(address), b''.join(struct.pack('>I', int(w, 16)) for w in words))

    def do_b(self, address):
        at = self.client.address(address)
        self.client.set_breakpoint(at)
        self.out('breakpoint at 0x%08x %s' % (at, self.client.place(at)))

    def do_d(self, address):
        self.client.remove_breakpoint(self.client.address(address))

    def do_bl(self):
        for at in self.client.breakpoints():
            self.out('0x%08x %s' % (at, self.client.place(at)))

    def do_s(self):
        self.client.step()
        self.where()

    def do_c(self):
        self.client.go()
        return True

    def do_goon(self):
        self.client.set_word('return_on_panic', 1)
        return self.do_c()

    def do_info(self):
        (mask, cpu, subtype), _ = self.client.request(HOSTINFO, form='>3I')
        (version, feature), _ = self.client.request(VERSION, form='>2I')
        self.out('processors that run: mask 0x%x; type %d, subtype %d; protocol %d%s' % (
            mask, cpu, subtype, version, ', breakpoints' if feature & 1 else ''))
        c = self.client
        self.out('line: %d frames sent, %d requests repeated, %d frames came damaged' % (c.sent, c.repeated, c.damaged))

    def do_break(self):
        if self.client.stopped:
            raise Refused('the kernel is stopped')
        self.client.line.write(BREAK)
        return True

    def do_detach(self):
        self.client.detach()
        return True

    def do_quit(self):
        return 'quit'


def program(arguments):
    """a program on a terminal of its own, which passes every character on as it is"""
    pid, fd = pty.fork()
    if pid == 0:
        try:
            tty.setraw(0)
            os.execvp(arguments[0], arguments)
        except OSError as e:
            os.write(2, ('kdp: %s: %s\r\n' % (arguments[0], e)).encode())
        os._exit(127)
    return fd, fd


def open_line(a):
    if a.program:
        return program(a.program)
    if a.fd:
        fds = [int(x) for x in a.fd.split(',')]
        return fds[0], fds[-1]
    if a.device:
        fd = os.open(a.device, os.O_RDWR | os.O_NOCTTY)
        if os.isatty(fd):
            tty.setraw(fd)
        return fd, fd
    host, colon, port = a.connect.rpartition(':')
    s = (socket.create_connection((host, int(port))) if colon and '/' not in a.connect
         else socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
    if s.family == socket.AF_UNIX:
        s.connect(a.connect)
    fd = s.detach()
    return fd, fd


def console(client):
    """the terminal is the kernel's until it stops; False when the user wants to end"""
    before = termios.tcgetattr(0)
    tty.setraw(0, termios.TCSADRAIN)                    # what was typed ahead stays
    os.write(1, b'(the console: control-] stops the kernel, control-\\ ends this program)\r\n')
    try:
        while not client.stopped:
            client.pump(0.02)
            if not select.select([0], [], [], 0)[0]:
                continue
            data = os.read(0, 1024)
            if not data:
                return False
            typed, ends, _ = data.partition(b'\x1c')
            client.line.write(typed.replace(b'\x1d', BREAK))
            if ends:
                return False
        return True
    finally:
        termios.tcsetattr(0, termios.TCSADRAIN, before)


def interactive(client, commands):
    try:
        import readline                                 # noqa: F401  the prompt's line editing
    except ImportError:
        pass
    while True:
        try:
            if not client.stopped or client.seq is None or not client.connected:
                if not client.stopped and not console(client):
                    print()
                    return 0
                client.wait_stop()
                commands.where()
            while client.pump():
                pass
            line = input('kdp> ')
            if commands.do(line) == 'quit':
                return 0
        except Refused as e:
            print('kdp: %s' % e)
        except EOFError:
            print()
            return 0
        except KeyboardInterrupt:
            print()


def main():
    p = argparse.ArgumentParser(usage=__doc__.split('\n\n')[1][7:], add_help=False)
    p.add_argument('-k', dest='kernel')
    p.add_argument('-c', dest='commands', action='append')
    p.add_argument('--log')
    line = p.add_mutually_exclusive_group()
    for name in ('--fd', '--device', '--connect'):
        line.add_argument(name)
    args, sep, rest = sys.argv[1:], [], []
    if args[:1] in (['-h'], ['--help']):
        print(__doc__.strip())
        return 0
    if '--' in args:
        at = args.index('--')
        args, sep, rest = args[:at], ['--'], args[at + 1:]
    a = p.parse_args(args)
    a.program = rest
    if bool(rest) + sum(x is not None for x in (a.fd, a.device, a.connect)) != 1 or (sep and not rest):
        p.error('one line, please')
    try:
        kernel = None
        if a.kernel:
            with open(a.kernel, 'rb') as f:
                kernel = names.Kernel(f.read())
        log = open(a.log, 'ab') if a.log else None
        fds = open_line(a)
    except (OSError, ValueError, names.NotAKernel, termios.error) as e:
        print('kdp: %s' % e, file=sys.stderr)
        return 2
    shown = sys.stderr.buffer if a.commands else sys.stdout.buffer

    def text(data):
        shown.write(data)
        shown.flush()

    client = Client(Line(*fds, log), text, kernel)
    commands = Commands(client, lambda row: print(row, flush=True))
    try:
        if not a.commands:
            return interactive(client, commands)
        for command in a.commands:
            if command.split()[:1] != ['break']:
                client.wait_stop()
            if commands.do(command) == 'quit':
                break
        return 0
    except (Refused, Lost) as e:
        print('kdp: %s' % e, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
