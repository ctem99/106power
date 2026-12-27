#!/usr/bin/env python3
"""Runs the QEMU of src/p36-leopard/run.sh, which calls it; not meant to be started by hand.

usage: machine.py start <folder> <lock's descriptor> <qemu> <argument> ...
       machine.py stop <folder> [--now]

start   starts QEMU in the background and stays there with it: writes the guest's serial line to <folder>/serial.txt, and gives
        the firmware the kernel's boot-args and "boot" each time its prompt comes, at the start and after a restart of the guest.
        The boot-args are those of $P36_ARGS and behind them the ones set with nvram in the guest, read from <folder>/nvram.pnor,
        which is not written; one of $P36_ARGS is left out where the guest has its own of that name. Without $P36_ARGS nothing is typed:
        petitboot starts what the guest's disk has, and the firmware's prompt means that it has no kernel. Returns 0 once the firmware
        starts the kernel, 1 when QEMU ends or fails before. QEMU keeps the lock's descriptor open, so that the folder
        is locked for as long as the guest runs, whatever becomes of this program.
stop    waits until QEMU has ended by itself; with --now it tells QEMU to end. Exits 0 when it has ended, 1 when not.
<folder>/machine.json has the numbers of the processes and the ssh port of the last start.
"""
import json
import os
import re
import signal
import socket
import subprocess
import sys
import time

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


def follow(qemu, serial, tell, lines):
    """the serial line until QEMU ends; tell(True) once the kernel is started, tell(False) when the firmware does not. lines()
    is what the firmware is told"""
    said, left = b'', None
    while True:
        data = os.read(qemu.stdout.fileno(), 4096)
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
        follow(qemu, serial, tell, lambda: [] if given is None else answers(given.encode(), os.path.join(folder, 'nvram.pnor')))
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
    sys.exit(__doc__)
