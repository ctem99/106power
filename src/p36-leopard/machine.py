#!/usr/bin/env python3
"""Runs the QEMU of src/p36-leopard/run.sh, which calls it; not meant to be started by hand.

usage: machine.py start <folder> <lock's descriptor> <qemu> <argument> ...
       machine.py stop <folder> [--now]
       machine.py console <folder>

start   starts QEMU in the background and stays there with it: writes the guest's serial line to <folder>/serial.txt, and gives
        the firmware the kernel's boot-args and "boot" each time its prompt comes, at the start and after a restart of the guest.
        The boot-args are those of $P36_ARGS and behind them the ones set with nvram in the guest, read from <folder>/nvram.pnor,
        which is not written; one of $P36_ARGS is left out where the guest has its own of that name. Without $P36_ARGS nothing is typed:
        petitboot starts what the guest's disk has, and the firmware's prompt means that it has no kernel. Returns 0 once the firmware
        starts the kernel, 1 when QEMU ends or fails before. QEMU keeps the lock's descriptor open, so that the folder
        is locked for as long as the guest runs, whatever becomes of this program.
console  the guest's serial line on this terminal, through <folder>/tty, which start serves to one after another; control-] leaves it. Input that
        is no terminal is sent as it is, and what the guest says is written until the guest or start ends or control-] comes.
stop    waits until QEMU has ended by itself; with --now it tells QEMU to end. Exits 0 when it has ended, 1 when not.
<folder>/machine.json has the numbers of the processes and the ssh port of the last start.
"""
import json
import os
import re
import select
import signal
import socket
import subprocess
import sys
import termios
import time
import tty

# the header of the Mac's part of the machine's NVRAM (src/p17-kexts/PowerNVNVRAM); behind it the header of its first partition,
# "common", with a length in units of 16 bytes, and Open Firmware's variables in it, each <name>=<value> and a 0
VARIABLES = re.compile(rb'~.{3}org\.106power(p.(..)common\0{6})', re.S)
LINE = 78                                               # characters; the firmware's prompt takes 80 and drops the rest
PROMPT = re.compile(rb'^0 > ', re.M)
STARTED = b'macosx: starting the kernel'
BEGIN = 600                                             # s until the firmware starts the kernel, on a busy Mac
LINUX = 1800                                            # s for the same with petitboot's Linux before it
END = 240                                               # s for a guest to shut down


def set_in_guest(flash):
    """the boot-args set with nvram in the guest, b'' when there are none"""
    try:
        with open(flash, 'rb') as f:
            data = f.read()
    except OSError:
        return b''
    part = VARIABLES.search(data)
    if part:
        for variable in data[part.end():part.start(1) + 16 * int.from_bytes(part[2], 'big')].split(b'\0'):
            name, _, value = variable.partition(b'=')
            if name == b'boot-args':
                return re.sub(rb'[^!-~]+', b' ', value).strip()     # a line end would end the firmware's line
    return b''


def answers(given, flash):
    """what the firmware is told at its prompt, line by line"""
    own = set_in_guest(flash)
    names = [word.partition(b'=')[0] for word in own.split()]
    args = b' '.join([word for word in given.split() if word.partition(b'=')[0] not in names] + own.split())
    line = b'setenv boot-args ' + args
    if len(line) <= LINE:
        return [line, b'boot']
    size = LINE - len(b'args+ ')                        # put together in a buffer; the firmware says so when it cuts them to 255
    return [b'create args h# 1100 allot variable #args 0 #args !',
            b': args+ linefeed parse dup >r args #args @ + swap move r> #args +! ;',
            *(b'args+ ' + args[at:at + size] for at in range(0, len(args), size)),
            b'args #args @ s" boot-args" $setenv', b'boot']


class Line:
    """the socket <folder>/tty: what one who is connected types goes to the guest, and they see what the guest says"""
    def __init__(self, folder, qemu):
        path = os.path.join(folder, 'tty')
        if os.path.exists(path):                        # of an earlier start: the lock says that nobody serves it
            os.unlink(path)
        self.door, self.qemu, self.guest = socket.socket(socket.AF_UNIX), qemu, None
        self.door.bind(path)
        self.door.listen(1)

    def read(self):
        """what the guest says next, b'' at its end"""
        out = self.qemu.stdout.fileno()
        while True:
            ready = select.select([out, self.guest or self.door], [], [])[0]
            if self.door in ready:
                self.guest = self.door.accept()[0]
                self.guest.settimeout(1)                # one who does not read holds nothing up
            elif self.guest in ready:
                try:
                    typed = self.guest.recv(256)
                except OSError:
                    typed = b''
                if typed:
                    self.qemu.stdin.write(typed)
                    self.qemu.stdin.flush()
                else:
                    self.leave()
            if out in ready:
                data = os.read(out, 4096)
                if self.guest:
                    try:
                        self.guest.sendall(data)
                    except OSError:
                        self.leave()
                return data

    def leave(self):
        self.guest.close()
        self.guest = None


def follow(line, qemu, serial, tell, lines):
    """the serial line until QEMU ends; tell(True) once the kernel is started, tell(False) when the firmware does not. lines()
    is what the firmware is told"""
    said, left = b'', None
    while True:
        data = line.read()
        if not data:
            return
        serial.write(data)
        said = (said + data)[-65536:]
        if STARTED in said:
            said, left = b'', None
            tell(True)
        elif PROMPT.search(said):
            if left is None:                            # anew at each start: a restarted guest may have set others
                left = lines()
            if not left:                                # "boot" came back
                tell(False)
                return
            qemu.stdin.write(left.pop(0) + b'\r')
            qemu.stdin.flush()
            said = b''


def start(folder, lock, *command):
    ready, tell_end = os.pipe()
    if os.fork():
        os.close(tell_end)
        return os.read(ready, 1) != b'y'                # nothing comes when the other side has ended
    os.setsid()
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    os.close(ready)
    told = []

    def tell(good):
        if not told:
            signal.alarm(0)
            told.append(good)
            os.write(tell_end, b'y' if good else b'n')
            os.close(tell_end)
    with open(os.path.join(folder, 'serial.txt'), 'wb', 0) as serial:
        for stream in (0, 1, 2):
            os.dup2(serial.fileno() if stream else os.open(os.devnull, os.O_RDONLY), stream)
        environment = dict(os.environ)
        given = environment.pop('P36_ARGS', None)
        awake = environment.pop('P36_AWAKE', '')
        if awake:
            environment['DYLD_INSERT_LIBRARIES'] = awake
        qemu = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                env=environment, pass_fds=(lock,))
        with open(os.path.join(folder, 'machine.json'), 'w') as f:
            json.dump({'qemu': qemu.pid, 'port': int(os.environ['P36_PORT'])}, f)
        signal.signal(signal.SIGALRM, lambda *_: qemu.terminate())
        signal.alarm(LINUX if given is None else BEGIN)
        follow(Line(folder, qemu), qemu, serial, tell, lambda: [] if given is None else answers(given.encode(), os.path.join(folder, 'nvram.pnor')))
        if told != [True]:
            qemu.terminate()
        status = qemu.wait()
        serial.write(b'\nqemu ended with status %d\n' % status)
    os._exit(0)


def runs(folder):
    """whether a QEMU holds the folder's lock"""
    return subprocess.run(['/usr/bin/lockf', '-s', '-k', '-t', '0', os.path.join(folder, 'lock'), '/usr/bin/true'],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0


def quit_now(folder):
    with socket.socket(socket.AF_UNIX) as s:
        s.settimeout(10)
        s.connect(os.path.join(folder, 'qmp'))
        s.sendall(b'{"execute": "qmp_capabilities"}\n{"execute": "quit"}\n')
        while s.recv(4096):                             # until QEMU closes it
            pass


def console(folder):
    with socket.socket(socket.AF_UNIX) as s:
        try:
            s.connect(os.path.join(folder, 'tty'))
        except OSError as e:
            sys.exit('machine: the serial line is not served: %s' % e)
        sources, before = [s, 0], None
        if os.isatty(0):
            before = termios.tcgetattr(0)
            tty.setraw(0)
        try:
            while True:
                ready = select.select(sources, [], [])[0]
                if s in ready:
                    data = s.recv(4096)
                    if not data:
                        return False
                    os.write(1, data)
                if 0 in ready:
                    typed = os.read(0, 256)
                    kept, leave, _ = typed.partition(b'\x1d')
                    s.sendall(kept)
                    if leave:
                        return False
                    if not typed:                       # the end of a file: only what the guest says is left
                        sources = [s]
        finally:
            if before:
                termios.tcsetattr(0, termios.TCSADRAIN, before)


def stop(folder, now=None):
    if now:
        try:
            quit_now(folder)
        except OSError as e:
            print('machine: QEMU does not answer: %s' % e, file=sys.stderr)
    end = time.monotonic() + (30 if now else END)
    while runs(folder):
        if time.monotonic() > end:
            return True
        time.sleep(0.5)
    return False


if __name__ == '__main__':
    if sys.argv[1:2] == ['start'] and len(sys.argv) > 5:
        sys.exit(start(sys.argv[2], int(sys.argv[3]), *sys.argv[4:]))
    if sys.argv[1:2] == ['stop'] and sys.argv[3:] in ([], ['--now']):
        sys.exit(stop(*sys.argv[2:]))
    if sys.argv[1:2] == ['console'] and len(sys.argv) == 3:
        sys.exit(console(sys.argv[2]))
    sys.exit(__doc__)
