#!/usr/bin/env python3
"""The text console of a guest that src/p2-guests/run.sh runs, through its monitor socket: reads it, waits for it, types.

usage: console.py <record> text                      prints the screen's text (src/p2-guests/screentext.py)
       console.py <record> wait <regex> [<still>]    until a line of the screen matches <regex> (Python, multi-line);
                                                     then prints the screen's text
       console.py <record> type [<line>]             types the line, or without it the line of standard input (a password:
                                                     so it is in no command line), and Return
       console.py <record> enter <line>              types the line where the screen shows what is typed, three characters
                                                     at a time, each three once those before them are on the screen, and
                                                     Return: QEMU's USB keyboard holds 16 key events (hw/input/hid.h
                                                     QUEUE_LENGTH) and drops the rest while a slow guest reads them
       console.py <record> shot <png>                a screendump
       console.py <record> quit                      ends the guest as the monitor's "quit" does

<record> is the folder run.sh prints. wait judges by progress, not by a time for the whole boot, since the Mac's load
changes that: it gives up when the screen has stayed the same for <still> seconds (default 900), when a panic is on it, or
when the guest has ended. The cursor, a cell that is no character, is left out of the text.
Exits 0 when it is done, 1 when the wait or enter gave up (the reason goes to standard error) or the guest is gone, 2 on a
usage error.
"""
import os, re, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = "/Volumes/osport/common/tools/qemu"
SCREENTEXT = os.path.join(HERE, "screentext.py")
sys.dont_write_bytecode = True
sys.path.insert(0, TOOLS)  # python3 -I leaves it out
import drive

PANIC = re.compile(r"^panic\(|^panic: |We are hanging here", re.M)


class Gone(Exception):
    pass


def monitor(record, *commands):
    """The commands to the guest's monitor; the socket is there from qemu's start to its end."""
    try:
        with open(os.path.join(record, "logs/run.cmdline")) as f:
            sock = re.search(r" -monitor '?unix:([^,]*\.sock),", f.read()).group(1)
    except FileNotFoundError:
        raise Gone("the guest of %s has ended, or not started" % record)
    r = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "mon.py"), sock, *commands],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if r.returncode and commands != ("quit",):
        raise Gone("the monitor of %s does not answer" % record)


def shot(record, png):
    monitor(record, "screendump %s -f png" % png)


def screen(record):
    """(the screendump's bytes, its text or "" when the screen shows no console text)"""
    with tempfile.TemporaryDirectory() as d:
        png = os.path.join(d, "s.png")
        shot(record, png)
        r = subprocess.run([sys.executable, "-I", SCREENTEXT, png], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if r.returncode == 2:
            raise OSError(r.stderr.decode().strip())
        with open(png, "rb") as f:
            raw = f.read()
    text = r.stdout.decode().partition("\n")[2] if r.returncode == 0 else ""
    return raw, "\n".join(l.replace("\ufffd", "").rstrip() for l in text.splitlines()).rstrip("\n")


def wait(record, pattern, still):
    rx, last, since = re.compile(pattern, re.M), None, time.monotonic()
    while True:
        raw, text = screen(record)
        why = None
        if rx.search(text):
            print(text)
            return 0
        if raw != last:
            last, since = raw, time.monotonic()
        if PANIC.search(text):
            why = "the guest's kernel panicked"
        elif time.monotonic() - since > still:
            why = "the screen has stayed the same for %d s" % still
        if why:
            sys.stderr.write("%s\nconsole: no line matches %r: %s\n" % (text, pattern, why))
            return 1
        time.sleep(2)


def enter(record, line, still=300):
    start, typed = screen(record)[1].rpartition("\n")[2], ""
    for i in range(0, len(line), 3):
        typed += line[i:i + 3]
        monitor(record, *[drive.sendkey_cmd(c) for c in line[i:i + 3]])
        since = time.monotonic()
        # the screen's text has no blanks at a line's end, so the prompt's own is not in start
        while not re.search(re.escape(start) + " ?" + re.escape(typed.rstrip()) + r"\Z", screen(record)[1]):
            if time.monotonic() - since > still:
                sys.stderr.write("console: the screen does not show %r typed after %r\n" % (typed, start))
                return 1
            time.sleep(0.5)
    monitor(record, drive.sendkey_cmd("\r"))
    return 0


def main(args):
    if len(args) < 2:
        return None
    record, what, rest = args[0], args[1], args[2:]
    if what == "text" and not rest:
        print(screen(record)[1])
    elif what == "wait" and (len(rest) == 1 or len(rest) == 2 and rest[1].isdigit()):
        return wait(record, rest[0], int(rest[1]) if len(rest) == 2 else 900)
    elif what == "type" and len(rest) <= 1:
        line = rest[0] if rest else sys.stdin.readline().rstrip("\n")
        monitor(record, *[drive.sendkey_cmd(c) for c in line + "\r"])
    elif what == "enter" and len(rest) == 1:
        return enter(record, rest[0])
    elif what == "shot" and len(rest) == 1:
        shot(record, os.path.abspath(rest[0]))
    elif what == "quit" and not rest:
        monitor(record, "quit")
    else:
        return None
    return 0


if __name__ == "__main__":
    try:
        rc = main(sys.argv[1:])
    except (Gone, OSError, ValueError) as e:
        sys.exit("console: %s" % e)
    if rc is None:
        sys.stderr.write(re.search(r"usage:.*?\n\n", __doc__, re.S).group(0))
        rc = 2
    sys.exit(rc)
