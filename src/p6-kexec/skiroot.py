#!/usr/bin/env python3
"""Commands typed into the shell of petitboot's Linux on a QEMU whose serial console is its stdin and stdout.
usage: skiroot.py <record dir> <limit in seconds> <number of commands> <command>... <QEMU command line>...
Waits for petitboot's menu, leaves it with x, waits until petitboot has mounted the handed-in disk (its folder is
$HANDIN) and runs the commands one after another. Every wait is for text on the console; the limit only ends a run in
which it never comes. Writes console.txt, qemu.txt, <n>.txt and <n>.status; exits 0 when every command came to its end.
"""
import os, re, selectors, shlex, subprocess, sys, time

MENU = rb"Welcome to Petitboot"
PROMPT = rb"No password set, running as root[^\n]*\n[^\n]*# "
DEAD = rb"Kernel panic - not syncing[^\n]*|hard LOCKUP[^\n]*"


class Lost(Exception):
    pass


class Console:
    def __init__(self, record, limit, command):
        self.limit, self.seen, self.at = limit, b"", 0
        self.log = open(os.path.join(record, "console.txt"), "wb")
        with open(os.path.join(record, "qemu.txt"), "w") as errors:
            print(shlex.join(command), file=errors, flush=True)
            self.qemu = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors)
        self.ready = selectors.DefaultSelector()
        self.ready.register(self.qemu.stdout, selectors.EVENT_READ)

    def read(self, seconds, what):
        """Takes what the console says within that time; False when it said nothing."""
        if not self.ready.select(max(0, seconds)):
            return False
        data = os.read(self.qemu.stdout.fileno(), 65536)
        if not data:
            raise Lost(f"QEMU ended while waiting for {what}")
        self.log.write(data)
        self.log.flush()
        self.seen += data.replace(b"\r", b"")
        return True

    def wait(self, pattern, what):
        """The match of pattern in what the console said after the last match."""
        end = time.monotonic() + self.limit
        while True:
            found = re.search(pattern, self.seen[self.at:])
            if found:
                self.at += found.end()
                return found
            dead = re.search(DEAD, self.seen[self.at:])
            if dead:
                raise Lost(f"{dead[0].decode(errors='replace').strip()} while waiting for {what}")
            if not self.read(end - time.monotonic(), what):
                raise Lost(f"{what} did not come in {self.limit} s")

    def type(self, text):
        self.qemu.stdin.write(text.encode())
        self.qemu.stdin.flush()

    def run(self, number, command):
        """Output and exit status of a command of one line. The marks hold values printf fills in, so the echo of the typed line
        is not taken for them."""
        self.type(f"printf '\\n@@%s@@\\n' begin{number}; {{ {command}; }}; printf '\\n@@%s=%s@@\\n' end{number} $?\n")
        self.wait(rb"\n@@begin%d@@\n" % number, f"the start of command {number}")
        found = self.wait(rb"(?s)(.*?)\n@@end%d=(\d+)@@\n" % number, f"the end of command {number}")
        return found[1], int(found[2])

    def close(self):
        self.qemu.kill()
        self.qemu.wait()
        self.log.close()


def main():
    record, limit, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    commands, command = sys.argv[4:4 + count], sys.argv[4 + count:]
    console = Console(record, limit, command)
    try:
        console.wait(MENU, "petitboot's menu")
        console.type("x")
        console.wait(PROMPT, "the shell's prompt")
        console.run(0, "until HANDIN=$(grep -m1 -o '/var/petitboot/mnt/dev/[^ ]*' /proc/mounts); do sleep 1; done; export HANDIN")
        for number, text in enumerate(commands, 1):
            output, status = console.run(number, text)
            with open(os.path.join(record, f"{number}.txt"), "wb") as f:
                f.write(output)
            with open(os.path.join(record, f"{number}.status"), "w") as f:
                print(status, file=f)
    except Lost as lost:
        print(f"skiroot: {lost}", file=sys.stderr)
        return 1
    finally:
        console.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
