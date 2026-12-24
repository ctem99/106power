#!/usr/bin/env python3
"""Runs the QEMU of src/p36-leopard/run.sh, which calls it; not meant to be started by hand.

usage: machine.py start <folder> <lock's descriptor> <qemu> <argument> ...
       machine.py stop <folder> [--now]

start   starts QEMU in the background and stays there with it: writes the guest's serial line to <folder>/serial.txt, and gives
        the firmware its two lines each time its prompt comes, at the start and after a restart of the guest. Returns 0 once the
        firmware starts the kernel, 1 when QEMU ends or fails before. QEMU keeps the lock's descriptor open, so that the folder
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

# no rd=: the kernel then takes the volume of type Apple_HFS (iokit/bsddev/IOKitBSDInit.cpp, IOFindBSDRoot). disk0 is whichever disk
# answers first, so with a second one rd=disk0s3 waits for ever in some starts
ANSWERS = (b'setenv boot-args -v\r', b'boot\r')
PROMPT = re.compile(rb'^0 > ', re.M)
STARTED = b'macosx: starting the kernel'
BEGIN = 600                                             # s until the firmware starts the kernel, on a busy Mac
END = 240                                               # s for a guest to shut down


def follow(qemu, serial, tell):
    """the serial line until QEMU ends; tell(True) once the kernel is started, tell(False) when the firmware does not"""
    said, given = b'', 0
    while True:
        data = os.read(qemu.stdout.fileno(), 4096)
        if not data:
            return
        serial.write(data)
        said = (said + data)[-65536:]
        if STARTED in said:
            said, given = b'', 0
            tell(True)
        elif PROMPT.search(said):
            if given == len(ANSWERS):                   # "boot" came back
                tell(False)
                return
            qemu.stdin.write(ANSWERS[given])
            qemu.stdin.flush()
            said, given = b'', given + 1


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
        awake = environment.pop('P36_AWAKE', '')
        if awake:
            environment['DYLD_INSERT_LIBRARIES'] = awake
        qemu = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                env=environment, pass_fds=(lock,))
        with open(os.path.join(folder, 'machine.json'), 'w') as f:
            json.dump({'qemu': qemu.pid, 'port': int(os.environ['P36_PORT'])}, f)
        signal.signal(signal.SIGALRM, lambda *_: qemu.terminate())
        signal.alarm(BEGIN)
        follow(qemu, serial, tell)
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
