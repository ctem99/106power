#!/usr/bin/env python3
"""Starts the firmware layer and a kernel out of petitboot's Linux on a QEMU whose serial console is its stdin and stdout.
usage: kexec.py [option]... <record dir> <limit in seconds> <QEMU command line>...
  --how command|menu|default|direct   command (default): petitboot's shell loads layer.elf and kernel.file of the handed-in disk with the
                    calls petitboot makes itself (discover/boot.c: kexec -l, and -s when that fails, --initrd= and --append=)
                    and starts them with kexec -e -f. menu: the entry TITLE is taken in petitboot's own menu. default: nothing
                    is typed, petitboot starts its default entry when its countdown is over. direct: QEMU
                    itself starts the layer, without a Linux before it, to compare with
  --title TITLE     the entry's name in the menu
  --before COMMAND  typed in petitboot's shell before the kexec, one line; several run in their order (command only)
  --args ARGS       the kernel's boot-args, set at the layer's prompt, where the kernel is then started. Without it nothing is typed
                    there: the entry has the arguments, and the layer starts the kernel itself
  --until REGEX     what the console says when the kernel has come far enough
  --until-run COMMAND   the same asked of a program every 2 s: far enough when it exits 0
  --udp PORT        datagrams go to this port of the host from before the kexec to the end, so that a network card
                    behind QEMU's hostfwd has something to write into memory
  --gdb GDB --stub PORT --layer-at ADDRESS --kernel FILE --ram FILE
                    entry_gdb.py keeps the state at the layer's first instruction and at the kernel's; its head says what
Every wait is for text on the console or for a program; the limit only ends a run in which it never comes. Writes console.txt
and qemu.txt, for a command <n>.txt and <n>.status, and what entry_gdb.py writes. Exits 0 when the kernel came far enough.
"""
import argparse, json, os, re, signal, socket, subprocess, sys, threading, time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)                                    # python3 -I leaves it out
from skiroot import MENU, PROMPT, Console, Lost             # noqa: E402

OK = rb"\n0 > "
LAYER = rb"p6-firmware: "
# a line of the menu under the cursor: ncurses writes the mark, then the name in reverse video
CURSOR = rb"\x1b\[(?:0;10;)?7m\x0f?([^\x1b]*[^\x1b\s][^\x1b]*)\x1b"


def traffic(port, stop):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        n = 0
        while not stop.wait(0.005):
            n += 1
            try:
                s.sendto((b"DMA?%08x" % n) * 100, ("127.0.0.1", port))
            except OSError:
                pass


class Gdb:
    def __init__(self, options, record, limit):
        self.record, self.limit = record, limit
        with open(os.path.join(record, "gdb.json"), "w") as f:
            json.dump({"record": record, "stub": options.stub, "layer": options.layer_at, "kernel": options.kernel,
                       "ram": options.ram}, f)
        self.log = open(os.path.join(record, "gdb.txt"), "w")
        self.process = subprocess.Popen(
            [options.gdb, "-nx", "-batch", "-ex", f"python record = {record!r}",
             "-x", os.path.join(HERE, "entry_gdb.py")], stdin=subprocess.DEVNULL, stdout=self.log, stderr=subprocess.STDOUT)

    def reached(self, mark, console):
        """waits until entry_gdb.py has written the file"""
        end = time.monotonic() + self.limit
        while not os.path.exists(os.path.join(self.record, mark)):
            if self.process.poll() is not None and not os.path.exists(os.path.join(self.record, mark)):
                raise Lost(f"gdb ended before {mark}: see gdb.txt")
            if time.monotonic() > end:
                raise Lost(f"gdb: {mark} did not come in {self.limit} s")
            console.read(0.2, mark)

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        self.log.close()


def load(console, record, number):
    """What petitboot's kexec_load does: --append is "" with its quotation marks when an entry has no arguments."""
    for action in "-l", "-s":
        out, status = console.run(number, f"kexec {action} --initrd=$HANDIN/kernel.file '--append=\"\"' $HANDIN/layer.elf 2>&1")
        keep(record, f"load{action}", out, status)
        if status == 0:
            return
    raise Lost("neither kexec -l nor kexec -s loads the layer")


def keep(record, name, out, status):
    with open(os.path.join(record, f"{name}.txt"), "wb") as f:
        f.write(out)
    with open(os.path.join(record, f"{name}.status"), "w") as f:
        print(status, file=f)


def choose(console, title):
    """Moves the cursor of petitboot's menu up to the entry and takes it; the first key stops petitboot's own countdown."""
    console.wait(re.escape(title), "the entry in petitboot's menu")
    for _ in range(40):
        console.type("\x1b[A")
        if console.wait(CURSOR, "the menu's cursor")[1].strip().endswith(title):
            console.type("\r")
            return
    raise Lost("the cursor does not come to the entry")


def main():
    parser = argparse.ArgumentParser(add_help=False)
    for name in "title", "args", "until", "until-run", "gdb", "layer-at", "kernel", "ram":
        parser.add_argument("--" + name)
    parser.add_argument("--how", choices=("command", "menu", "default", "direct"), default="command")
    parser.add_argument("--before", action="append", default=[])
    parser.add_argument("--udp", type=int)
    parser.add_argument("--stub", type=int)
    parser.add_argument("record")
    parser.add_argument("limit", type=int)
    parser.add_argument("qemu", nargs=argparse.REMAINDER)
    o = parser.parse_args()
    command = o.qemu + (["-gdb", f"tcp:127.0.0.1:{o.stub}"] if o.gdb else []) + (["-S"] if o.gdb and o.how == "direct" else [])
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))   # so that QEMU and gdb end too
    console, gdb, stop = Console(o.record, o.limit, command), None, threading.Event()
    try:
        if o.how == "command":
            console.wait(MENU, "petitboot's menu")
            console.type("x")
            console.wait(PROMPT, "the shell's prompt")
            console.run(0, "until HANDIN=$(grep -m1 -o '/var/petitboot/mnt/dev/[^ ]*' /proc/mounts); do sleep 1; done; export HANDIN")
            for number, text in enumerate(o.before, 1):
                keep(o.record, str(number), *console.run(number, text))
            load(console, o.record, len(o.before) + 1)
        elif o.how != "direct":
            console.wait(MENU, "petitboot's menu")
            console.at = 0 if o.how == "menu" else console.at
        if o.udp:
            threading.Thread(target=traffic, args=(o.udp, stop), daemon=True).start()
        if o.gdb:
            gdb = Gdb(o, o.record, o.limit)
            gdb.reached("gdb.ready", console)
        if o.how == "command":
            console.type("kexec -e -f\n")
        elif o.how == "menu":
            choose(console, o.title.encode())
        if o.args is None:
            console.wait(LAYER, "the firmware layer")
        else:
            console.wait(OK, "the layer's prompt")
            console.type(f"setenv boot-args {o.args}\r")
            console.wait(OK, "the layer's second prompt")
            console.type("boot\r")
        if gdb:
            gdb.reached("kernel.done", console)
        if o.until:
            console.wait(o.until.encode(), "the kernel's text")
        if o.until_run:
            end = time.monotonic() + o.limit
            while subprocess.run(o.until_run, shell=True, stdout=subprocess.DEVNULL).returncode:
                if time.monotonic() > end:
                    raise Lost(f"the kernel did not come far enough in {o.limit} s")
                console.read(2, "the kernel")
        print("kexec: the kernel came far enough")
    except Lost as lost:
        print(f"kexec: {lost}", file=sys.stderr)
        return 1
    finally:
        stop.set()
        if gdb:
            gdb.close()
        console.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
