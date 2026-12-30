#!/usr/bin/env python3
"""The console side of first.sh, which calls it with everything it needs (its head says what the two do).

Every wait has an end: a step that does not say what it is to say in its time stops the run. The end is one of three, and is said:
the machine is switched off (after the kexec always, whatever happened); it stands in petitboot, where first.sh can be started again;
or, when the service processor does not answer, its state is not known. A second process, which signals do not reach, switches the
machine off when this one ends without having come to an end of its own.
"""
import argparse, base64, errno, functools, gzip, hashlib, http.server, os, pty, re, secrets, select, signal, struct, subprocess
import sys, threading, time, tty

HERE = os.path.dirname(os.path.abspath(__file__))
# All that the service processor is ever asked. No word of it changes a setting; "sol activate" is the console
ASKED = {"status": ("chassis", "power", "status"), "on": ("chassis", "power", "on"), "off": ("chassis", "power", "off"),
         "free": ("sol", "deactivate"), "console": ("sol", "activate", "usesolkeepalive")}
CODES = re.compile(rb"\x1b(?:\[[0-9;?]*[ -/]*[@-~]|[()][0-9A-Z]|[^\[()])|[\x00-\x08\x0b-\x1f\x7f]")
PLACED = re.compile(rb"\x1b\[[0-9;]*[Hfd]")                  # the cursor goes to another line: petitboot's menu
CUT = re.compile(rb"\x1b(?:\[[0-9;?]*[ -/]*|[()])?\Z")

MENU = r"Petitboot \(|Welcome to Petitboot"
LINUX = r"(?:^|\n)[^\n]{0,60}[#$] \Z"
MAC = r":/ root# \Z"
LOGIN = r"login: \Z"
# another system than petitboot's Linux and ours has begun
OTHER = r"Linux version (?![^\n]*openpower)[^\n]*\n|\n[^\n]*login: |\* (?:Starting|Mounting) [^\n]*\n"
STARTED = r"Starting new kernel|kexec_core: Starting|Sent SIGKILL to all processes"
LOADS = r"OPAL V3 detected|Linux version [^\n]*openpower"      # petitboot's Linux begins
# In petitboot's menu ENTER and a space start the selected entry (v1.4.2 ui/ncurses/nc-menu.c pmenu_process_key). REDRAW only draws the
# screen anew, and in v1.4.2 it ends the countdown as every key does (nc-cui.c cui_process_key); a later version wants another key for
# that, which the x of the way out is
REDRAW, ENTER, UP, DOWN = "\x0c", "\r", "\x1b[A", "\x1b[B"

# Into the loaded kernel by petitboot's own way: init ends the processes, takes the file systems away and then runs kexec -f -e (petitboot v1.4.2
# utils/bb-kexec-reboot; op-build v1.17 openpower/overlay/etc/inittab, "restart", and package/petitboot/kexec-restart). `kexec -e -f` typed in the shell
# leaves that out; with it petitboot's Linux stood still on the machine before the new kernel in two of four starts ("soft lockup", kopald). Its
# messages go to the console from here on, so that one that stands still says where
# Before anything else in its shell: petitboot shows a second menu on the machine's serial port, hvc1. skiboot 5.4.6 keeps a console's event up while its
# output waits or its input is not read (hw/fsp/fsp-console.c), and Linux 4.4.70 takes an event that is up again at once, on the same processor
# (arch/powerpc/platforms/powernv/opal-irqchip.c opal_event_unmask): some 60000 interruptions a second. In each start whose kexec hung that went on from
# the menu to the end, with "soft lockup", kopald, 28 s after the menu and a network that came late. With its users gone hvc1 is closed and its
# interruption freed. Said is the number of each console's event and how often it came in a second, before and after
COUNT = ("c() { awk 'NR==1{n=NF} /hvc_console/{s=0;for(i=2;i<=n+1;i++)s+=$i;printf \"%s%d \",$1,s} END{print \"\"}' /proc/interrupts; }; "
         "c; sleep 1; c")
CALM = "for p in $(pidof petitboot-nc pb-console sh); do ls -l /proc/$p/fd 2>/dev/null | grep -q '/dev/hvc1$' && kill -9 $p; done; sleep 1; " + COUNT
STORM = 20000
INTO = "dmesg -n 8; if grep -q ':restart:.*kexec' /etc/inittab; then kill -QUIT 1; else kexec -e -f; fi"

# From the kexec to the shell: what the console says at each stage, and the seconds it may take. analysis/s822-first-start.md
# says for each what can be otherwise on the machine than under QEMU
STAGES = [
    ("the layer runs", r"p6-firmware: 64-bit mode[^\n]*\n", 40),
    ("interrupts are taken big-endian", r"p6-firmware: big-endian interrupts asked of OPAL[^\n]*\n", 60),
    ("OpenBIOS runs", r">> OpenBIOS [^\n]*\n", 120),
    ("the kernel is started", r">> macosx: starting the kernel[^\n]*\n", 180),
    ("the kernel speaks", r"Darwin Kernel Version[^\n]*\n", 180),
    ("the root is there", r"BSD root: \w+[^\n]*\n", 300),
]
SHELL = ("the shell", MAC, 300)                             # with -s among the boot-args
WHOLE = ("the login window", r"Login Window[^\n]*\n", 900)  # without: the whole system of a disk
# What ends the wait at once: the machine says that it does not go on, or it has started again
DEAD = {"panic": r"panic\(cpu [^\n]*\n|We are hanging here", "the layer gives up": r"p6-firmware: [^\n]*powering down",
        "Linux panics": r"Kernel panic - not syncing[^\n]*\n", "the machine started again": MENU,
        "OPAL restarts the machine": r"OPAL: Reboot request[^\n]*\n",
        "OPAL gives up": r"\*{5,}[^\n]*(?:Unexpected exception|Fatal)[^\n]*\n"}


class Failed(Exception):
    """The run stops here."""


class Late(Failed):
    """What was waited for did not come in its time."""


class NotStarted(Failed):
    """petitboot's Linux did not come through to the layer: a new start from the switch-on can."""


class Other(NotStarted):
    """petitboot has started the system that is its default: that is shut down in order, never by the power."""


class Dead(Failed):
    """What ran on the machine has stopped, or the machine has started again."""


def say(text):
    print(f"{time.strftime('%H:%M:%S')} {text}", flush=True)
    if say.report:
        print(f"{time.strftime('%H:%M:%S')} {text}", file=say.report, flush=True)


say.report = None


def ask(command, what, seconds=60):
    """Exit status and words of one question to the service processor."""
    try:
        done = subprocess.run([command, *ASKED[what]], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=seconds)
    except subprocess.TimeoutExpired:
        return 1, "no answer"
    return done.returncode, (done.stdout + done.stderr).strip()


def switch_off(command, slow=1, tell=say):
    """True when the service processor says twice, 20 s apart, that the machine is off: one of this kind may begin a new start by itself
    after it was switched off (open-power/op-test cf5d72c, OpTestFSP.py wait_for_standby)."""
    end, again, off = time.monotonic() + 900 * slow, 0, 0
    while time.monotonic() < end:
        if time.monotonic() >= again:
            code, words = ask(command, "off")
            tell(f"switching off: {words}")
            again = time.monotonic() + (120 if code == 0 else 15)
        code, words = ask(command, "status")
        if code == 0 and "is off" in words:
            if off:
                tell("the machine is off")
                return True
            off, again = 1, time.monotonic() + 60
            time.sleep(20)
            continue
        off = 0
        time.sleep(5)
    return False


class Guard:
    """The second process. It hears by a pipe whether the machine is to be switched off when the pipe closes."""

    def __init__(self, command, report):
        away, self.pipe = os.pipe()
        if os.fork():
            os.close(away)
            return
        os.close(self.pipe)
        os.setsid()
        for number in signal.SIGINT, signal.SIGTERM, signal.SIGHUP:
            signal.signal(number, signal.SIG_IGN)
        armed = False
        while word := os.read(away, 1):
            armed = word == b"1"
        if armed:
            with open(report, "a") as log:
                def tell(text):
                    print(f"{time.strftime('%H:%M:%S')} guard: {text}", file=log, flush=True)
                tell("first.py ended before the machine was in a known state")
                if not switch_off(command, tell=tell):
                    tell("THE STATE OF THE MACHINE IS NOT KNOWN: the service processor did not say that it is off")
        os._exit(0)

    def arm(self, on):
        os.write(self.pipe, b"1" if on else b"0")


class Console:
    def __init__(self, command, folder, name="console", clock=False):
        self.command, self.clock = command, clock
        self.process, self.text, self.rest, self.count = None, "", b"", 0
        self.token = secrets.token_hex(2)
        self.raw = open(os.path.join(folder, f"{name}.raw"), "ab", buffering=0)
        self.lines = open(os.path.join(folder, f"{name}.txt"), "a", buffering=1)
        self.began, self.part = time.monotonic(), ""
        self.opened = self.cuts = 0

    def open(self, fresh=False):
        self.close()
        ask(self.command, "free")
        if fresh:                                           # what an earlier start said last is no prompt of this one
            self.text = ""
        self.line, side = pty.openpty()
        tty.setraw(side)
        self.process = subprocess.Popen([self.command, *ASKED["console"]], stdin=side, stdout=side, stderr=side, start_new_session=True)
        os.close(side)
        self.rest = b""
        self.opened = time.monotonic()

    def close(self):
        if self.process:
            self.process.terminate()
            try:
                self.process.wait(10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
            os.close(self.line)
            self.process = None

    def note(self, text):
        """console.txt: the text without control codes, each line with the seconds since the start, or with the time of day."""
        *whole, self.part = (self.part + text).split("\n")
        for line in whole:
            print(f"{time.strftime('%m-%d %H:%M:%S') if self.clock else f'{time.monotonic() - self.began:8.1f}'} {line}", file=self.lines)

    def read(self, seconds):
        """Takes what comes in that time; False when nothing did. A line that ends is taken up again, at most every 5 s."""
        if not self.process:
            time.sleep(max(0, min(seconds, self.opened + 5 - time.monotonic())))
            if time.monotonic() < self.opened + 5:
                return False
            self.open()
        if not select.select([self.line], [], [], max(0, seconds))[0]:
            return False
        try:
            data = os.read(self.line, 65536)
        except OSError:
            data = b""
        if not data:
            self.note("\n[the console's line ended]\n")
            self.cuts += 1
            self.close()
            return False
        self.raw.write(data)
        data = self.rest + data
        cut = CUT.search(data)
        self.rest = data[cut.start():] if cut else b""
        text = CODES.sub(b"", PLACED.sub(b"\n", data[:cut.start()] if cut else data)).decode(errors="replace")
        self.note(text)
        self.text = (self.text + text)[-1 << 20:]
        return True

    def wait(self, patterns, seconds, quiet=None, whole=None):
        """Name and match of the first of the named patterns in the text, which is dropped up to the match's end. (None, None) when
        nothing came for `quiet` seconds, or none of them in `whole` seconds; Late when none of them came in `seconds`."""
        began = heard = time.monotonic()
        end = began + seconds
        while True:
            hits = [(found.start(), name, found) for name, pattern in patterns.items() if (found := re.search(pattern, self.text))]
            if hits:
                _, name, found = min(hits, key=lambda hit: hit[0])
                self.before, self.text = self.text[:found.start()], self.text[found.end():]
                return name, found
            now = time.monotonic()
            if now >= end:
                raise Late(f"nothing of {', '.join(patterns)} in {seconds:.0f} s; the last words: {self.last()}")
            if quiet and now - heard >= quiet or whole and now - began >= whole:
                return None, None
            if self.read(min(end - now, 1)):
                heard = time.monotonic()

    def last(self):
        lines = [line.strip() for line in (self.text or self.part).split("\n") if line.strip()]
        return " / ".join(lines[-3:])[-300:] or "none"

    def settle(self, seconds, most):
        """Hears on until nothing came for `seconds`, at most `most`."""
        end = heard = time.monotonic()
        while time.monotonic() - heard < seconds and time.monotonic() - end < most:
            if self.read(1):
                heard = time.monotonic()

    def type(self, text):
        """In pieces, each after an answer to the one before, so that no buffer on the way runs over."""
        for at in range(0, len(text), 16):
            if self.process:
                try:
                    os.write(self.line, text[at:at + 16].encode())
                except OSError:
                    pass                                    # read() finds the line ended and opens it again
            self.read(5)

    def run(self, command, seconds):
        """Exit status and output of one line in a shell. Its marks are filled in by printf, so the echo of the line is not taken for them;
        a line lost on the way is typed again, at most three times, as long as it has not begun. When the console's session is cut meanwhile
        the end may lie in the gap: it is asked for again, and the shell answers when the command is over."""
        for _ in range(3):
            self.count += 1
            mark = f"{self.token}{self.count}"
            self.type(f"\x15printf '\\n@@%s@@\\n' b{mark}; {command}; s=$?; printf '\\n@@%s=%s@@\\n' e{mark} $s\r")
            try:
                self.wait({"the command's begin": f"@@b{mark}@@\n"}, 60)
                break
            except Late:
                self.type("\x03")
        else:
            raise Late(f"the shell does not take a command; the last words: {self.last()}")
        self.began_at = time.monotonic()
        name, cuts, end = None, self.cuts, time.monotonic() + seconds
        while not name:
            name, found = self.wait({"end": rf"\n?@@e{mark}=(\d+)@@\n", **DEAD}, max(1, end - time.monotonic()), quiet=15 if self.cuts > cuts else None)
            if not name:
                cuts = self.cuts
                self.type(f"\rprintf '\\n@@%s=%s@@\\n' e{mark} $s\r")
        if name != "end":
            self.settle(20, 60)
            raise Dead(f"{name}: {found[0].strip()[:200]}")
        return int(found[1]), self.before.strip("\n")


class Server(threading.Thread):
    """Gives the files of one folder and takes those the machine sends, both under a name made for this start."""

    def __init__(self, folder, into, address, port):
        super().__init__(daemon=True)
        token, pieces = secrets.token_hex(8), {}

        class Files(http.server.BaseHTTPRequestHandler):
            def answer(self, code, data=b""):
                self.send_response(code)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def keep(self, name, data):
                if name != "sent":                          # the bytes made by programs/net.c are only counted
                    with open(os.path.join(into, name), "wb") as f:
                        f.write(data)
                self.answer(200, f"{hashlib.sha256(data).hexdigest()} {hashlib.md5(data).hexdigest()}\n".encode())

            def do_GET(self):
                found = re.fullmatch(rf"/{token}/(?:(new|add|end)/)?([\w.-]+)(?:/([0-9a-f]+))?", self.path)
                if not found or found[2].startswith("."):
                    return self.answer(404)
                what, name, part = found.groups()
                if what == "new":
                    pieces[name] = b""
                    return self.answer(200)
                if what == "add" and name in pieces and part and len(part) % 2 == 0:
                    pieces[name] += bytes.fromhex(part)
                    return self.answer(200)
                if what == "end" and name in pieces:
                    try:
                        return self.keep(name, gzip.decompress(pieces.pop(name)))
                    except (OSError, EOFError):
                        return self.answer(400)
                path = os.path.join(folder, name)
                if what or not os.path.isfile(path):
                    return self.answer(404)
                with open(path, "rb") as f:
                    self.send_response(200)
                    self.send_header("Content-Length", str(os.fstat(f.fileno()).st_size))
                    self.end_headers()
                    while data := f.read(1 << 20):
                        self.wfile.write(data)

            def do_POST(self):
                found = re.fullmatch(rf"/{token}/put/([\w.-]+)", self.path)
                size = int(self.headers.get("Content-Length") or 0)
                if not found or found[1].startswith(".") or size > 1 << 28:
                    return self.answer(404)
                self.keep(found[1], self.rfile.read(size))

            def log_message(self, *_):
                pass
        make = functools.partial(http.server.ThreadingHTTPServer, RequestHandlerClass=Files)
        try:
            self.server = make((address, port))
        except OSError as error:
            if error.errno != errno.EADDRNOTAVAIL:
                raise
            self.server = make(("127.0.0.1", port))         # an address that is this Mac only for a guest of QEMU's
        self.server.handle_error = lambda *_: None          # who breaks off says so itself
        self.url = f"http://{address}:{self.server.server_address[1]}/{token}"

    def run(self):
        self.server.serve_forever()


def tree(path):
    """Of a flattened device tree: processors, threads, bytes of memory, timebase (Devicetree Specification, chapter 5)."""
    data = open(path, "rb").read()
    magic, _, at, strings = struct.unpack_from(">4I", data)
    if magic != 0xD00DFEED:
        raise ValueError(f"{path} is no device tree")
    names, node, nodes = [], {}, []
    while True:
        token, = struct.unpack_from(">I", data, at)
        at += 4
        if token == 1:
            end = data.index(b"\0", at)
            names.append(data[at:end].decode())
            node = {"path": "/".join(names)}
            nodes.append(node)
            at = end + 4 & ~3
        elif token == 2:
            names.pop()
        elif token == 3:
            size, name = struct.unpack_from(">2I", data, at)
            name += strings
            node[data[name:data.index(b"\0", name)].decode()] = data[at + 8:at + 8 + size]
            at = at + 8 + size + 3 & ~3
        elif token == 9:
            break
    cores = [n for n in nodes if n.get("device_type") == b"cpu\0" and n.get("status", b"okay\0") == b"okay\0"]
    memory = [n for n in nodes if n.get("device_type") == b"memory\0"]
    return {"model": nodes[0].get("model", b"").rstrip(b"\0").decode(), "compatible": nodes[0].get("compatible", b"").decode(),
            "cores": len(cores), "threads": sum(len(n["ibm,ppc-interrupt-server#s"]) // 4 for n in cores),
            "chips": len({n.get("ibm,chip-id") for n in cores}), "banks": len(memory),
            "memory": sum(size for n in memory for _, size in struct.iter_unpack(">2Q", n["reg"])),
            "timebase": struct.unpack(">I", cores[0]["timebase-frequency"])[0]}


class First:
    def __init__(self, o, console, server, guard):
        self.o, self.console, self.server, self.guard = o, console, server, guard
        self.machine = {}
        self.single = "-s" in o.words.split()
        self.where = "untouched"        # untouched, petitboot, on, off: what the end of the run rests on
        self.bad = []
        self.runs = False               # our system is left running: its console goes on being recorded

    # --- to petitboot's shell

    def power(self):
        code, words = ask(self.o.ipmi, "status")
        for _ in range(4):
            if code == 0:
                break
            time.sleep(10)
            code, words = ask(self.o.ipmi, "status")
        if code:
            raise Failed(f"the service processor does not answer: {words}")
        say(f"the service processor answers: {words}")
        if "is on" in words and self.o.shut_down:
            if not self.shut_down():
                raise Failed("the running system did not shut down in 10 minutes and is left as it is; first.sh --only-off switches off at once")
            time.sleep(10)
        elif "is on" in words:
            return False
        self.where = "on"
        self.guard.arm(True)
        for _ in range(20):                                 # just after it was switched off it does not take the word yet
            code, words = ask(self.o.ipmi, "on")
            if not code:
                break
            time.sleep(15)
        else:
            raise Failed(f"the machine is not switched on: {words}")
        self.on_at = time.monotonic()
        self.from_here = os.path.getsize(os.path.join(self.o.record, "console.txt"))
        say("the machine is switched on; its own firmware comes first and is silent for minutes")
        return True

    def shut_down(self):
        """The running system by the command given for it, and the machine off."""
        say(f"the running system is asked to shut down: {self.o.shut_down}")
        end = time.monotonic() + 600 * self.o.slow
        while True:                                         # one that is only being started does not take it yet
            done = subprocess.run(self.o.shut_down, shell=True, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120)
            say(f"  ends with {done.returncode} {(done.stdout + done.stderr).strip()[-300:]}")
            again = time.monotonic() + 30
            while time.monotonic() < min(end, again if done.returncode else end):
                code, words = ask(self.o.ipmi, "status")
                if code == 0 and "is off" in words:
                    self.where = "on"
                    self.guard.arm(True)
                    return switch_off(self.o.ipmi, self.o.slow)
                time.sleep(10)
            if time.monotonic() > end:
                return False

    def other(self):
        """Whether the console has told of another system than ours since the switch-on."""
        with open(os.path.join(self.o.record, "console.txt"), "rb") as f:
            f.seek(self.from_here)
            text = f.read().decode(errors="replace") + self.console.part
        ours = text.rfind("p6-firmware:")
        return re.search(OTHER if ours < 0 else OTHER.split("|")[0], text[ours + 1:])

    def petitboot(self, new):
        """To the shell of petitboot. Its countdown is short: the menu is answered at once. Before it is there no key goes out, unless the
        console was silent for so long that a menu drawn before the session was there has to be drawn again."""
        end = time.monotonic() + (self.o.power_on if new else 180) * self.o.slow
        shows = {"menu": MENU, "Linux's shell": LINUX, "the Mac's shell": MAC, "a login": LOGIN}
        if new:
            shows |= {"petitboot's Linux": LOADS, "another system": STARTED}
        self.console.open(fresh=True)
        gone, said, quiet, keys = 0, False, 0, [REDRAW, REDRAW] if new else [REDRAW, REDRAW, ENTER]
        while True:
            name, _ = self.console.wait(shows, end - time.monotonic(), quiet=15)
            if not name:                                    # a menu drawn before the console was there is drawn again
                if new and not said and "is off" in ask(self.o.ipmi, "status")[1]:
                    gone = gone or time.monotonic()                 # it says so for a minute or two after the switch-on as well
                    if time.monotonic() - self.on_at < 150:         # it swallows a word that comes within some 25 s of the switch-off
                        say(f"it says that the machine is off, switched on once more: {ask(self.o.ipmi, 'on')[1]}")
                    if time.monotonic() - gone > 600:
                        raise Failed("the machine is off again: its own firmware did not come to petitboot; the service processor's log has the reason")
                else:
                    gone = 0
                if said or not new or time.monotonic() - self.on_at > 170:      # its Linux begins 135 s after the switch-on
                    self.console.type(keys[min(quiet, len(keys) - 1)])
                    quiet += 0 if said else 1
                continue
            if name == "petitboot's Linux":
                if not said:
                    say("petitboot's Linux begins")
                said = True
                continue
            if name == "menu":
                say("petitboot's menu")
                if self.o.entry and self.o.by_menu:
                    self.console.type(UP)                           # ends the countdown in every version
                    self.console.settle(20, 90 * self.o.slow)       # the disks are found one after another
                    if not self.choose(self.o.entry):
                        self.where = "petitboot"
                        raise Failed(f"no entry \"{self.o.entry}\" in the menu; the last words: {self.console.last()}")
                    say(f"started: {self.o.entry}")
                    self.where = "on"
                    self.guard.arm(True)
                    return
                if not self.leave_menu():
                    continue
            if new and name in ("a login", "another system"):
                raise Other(f"petitboot was not stopped in time, {name} is on the console")
            if name in ("the Mac's shell", "a login", "another system"):
                raise Failed(f"{name} is on the console, not petitboot" + ("" if new else "; it is to be shut down first (first.sh --shut-down)"))
            self.calm()
            # its folder comes some seconds after the menu, with its search for disks and networks
            code, _ = self.console.run("n=0; while [ ! -d /var/petitboot ] && [ $n -lt 45 ]; do n=$((n+1)); sleep 1; done; "
                                       "[ -d /var/petitboot ] || which pb-sos", 90 * self.o.slow)
            if code:
                raise Failed("the shell on the console is not petitboot's")
            self.where = "petitboot"
            self.guard.arm(True)
            say("petitboot's shell")
            return

    def calm(self):
        """Closes the serial port's console and says how often the consoles' events came in a second before and after."""
        def rates(out):
            seen = [dict((n, int(s)) for n, s in re.findall(r"(\d+):(\d+) ", line + " ")) for line in out.split("\n") if re.match(r"\d+:\d+ ", line)]
            return {n: seen[-1][n] - seen[0][n] for n in seen[0]} if len(seen) > 1 else {}
        before = rates(self.console.run(COUNT, 60 * self.o.slow)[1])
        after = rates(self.console.run(CALM, 60 * self.o.slow)[1])
        tell = lambda r: ", ".join(f"{n}: {k}" for n, k in r.items()) or "none"
        say(f"  the consoles' events in a second: {tell(before)}; with the serial port's menu closed: {tell(after)}")
        code, out = self.console.run("dmesg | grep -A45 'soft lockup' | head -n 60", 60 * self.o.slow)
        if "soft lockup" in out:
            say(f"  petitboot's Linux had a processor caught: {re.search(r'soft lockup[^\n]*', out)[0]}; where: "
                + (re.search(r"NIP \[[^\n]*", out) or ["not said"])[0])
        storm = max(before.values(), default=0) > STORM
        say("  the storm of a console's events " + ("WAS THERE before the serial port's menu was closed" if storm else "was not there"))
        if max(after.values(), default=0) > STORM:
            say("  THE STORM GOES ON: this kexec may hang")

    def by_entry(self):
        """The set an entry of our disk's menu names, loaded as petitboot loads it (discover/boot.c: kexec -l), without the menu and the network."""
        title = self.o.entry
        code, out = self.console.run(f"t='{title}'; n=0; f=; while [ -z \"$f\" ] && [ $n -lt 60 ]; do for m in /var/petitboot/mnt/dev/*; do "
                                     "if grep -q \"^$t='\" $m/kboot.conf 2>/dev/null; then f=$m; break; fi; done; n=$((n+1)); [ -n \"$f\" ] || sleep 1; done; "
                                     "[ -n \"$f\" ] && echo \"at $f\" && grep \"^$t='\" $f/kboot.conf", 120 * self.o.slow)
        found = re.search(r"^at (/\S+)\n[^\n']*'(/\S+) initrd=(/\S+) ([^\n']*)'", out, re.M)
        if code or not found:
            raise Failed(f"no disk has a menu with \"{title}\": {out[-300:]}")
        at, layer, initrd, words = found.groups()
        folder = at + os.path.dirname(layer)
        code, out = self.console.run(f"cd {folder} && cat sums && sha256sum layer.elf startup", 120 * self.o.slow)
        sums = re.findall(r"^([0-9a-f]{64})  (\S+)$", out, re.M)
        if len(sums) == 4 and sums[:2] != sums[2:]:
            raise Failed(f"the set on the disk is damaged: {folder}")
        say(f"  {title}: {layer}, " + ("the sums are right" if len(sums) == 4 else "it has no sums"))
        say(f"  boot-args: {words}")
        code, out = self.console.run(f"cd / && kexec -l --initrd={at}{initrd} \"--append={words}\" {at}{layer}", 120 * self.o.slow)
        if code:                                            # a later kernel that is locked down takes files alone, by -s
            code, out = self.console.run(f"kexec -s --initrd={at}{initrd} \"--append={words}\" {at}{layer}", 120 * self.o.slow)
        if code:
            raise Failed(f"not loaded: {out[-300:]}")
        self.o.words, self.single, self.where = words, "-s" in words.split(), "on"

    def choose(self, entry):
        """Moves the cursor up, and from the top down, until the screen, drawn anew, has the mark at the entry, and starts it; False when it
        is not found. ENTER is typed only when the last drawing shows the mark there."""
        key, last = UP, None
        for _ in range(60):
            self.console.type(REDRAW)
            self.console.settle(1, 5)
            screen = self.console.text[self.console.text.rfind("Petitboot ("):]
            marked = re.search(r"\*([^\n]*)", screen)
            marked = marked and marked[1].strip()
            if marked == entry:
                self.console.type(ENTER)
                return True
            if marked == last:
                if key == DOWN:
                    return False
                key, marked = DOWN, None
            last = marked
            self.console.type(key)
        return False

    def leave_menu(self):
        """x is the way out of the menu; where it is not taken, "Exit to shell" is selected with the cursor and started, and only when the
        screen, drawn anew, shows the mark at it."""
        self.console.type("x")
        try:
            if self.console.wait({"shell": LINUX}, 60 * self.o.slow, quiet=8)[0]:
                return True
            return self.choose("Exit to shell") and bool(self.console.wait({"shell": LINUX}, 60 * self.o.slow)[0])
        except Late:
            pass
        return False

    # --- in petitboot's shell

    def part(self, word, seconds):
        """Runs one part of machine.sh; its own lines are said, and files it gives as numbers are kept."""
        code, out = self.console.run(f"sh /tmp/first/machine.sh {word}", seconds * self.o.slow)
        lines = re.findall(r"^first: (.*)$", out, re.M)
        for line in lines:
            say(f"  {line}")
        for name, body, right in re.findall(r"^first= (\S+) begin\n(.*?)^first= \1 end (\w+)$", out, re.M | re.S):
            try:
                data = gzip.decompress(bytes.fromhex("".join(re.findall(rf"^first= {re.escape(name)} ([0-9a-f]+)$", body, re.M))))
            except (ValueError, OSError, EOFError):
                data = b""
            if right not in (hashlib.sha256(data).hexdigest(), hashlib.md5(data).hexdigest()):
                say(f"  {name} did not come whole over the console")
                continue
            with open(os.path.join(self.o.machine, os.path.basename(name)), "wb") as f:
                f.write(data)
            say(f"  {name}: {len(data)} bytes over the console")
        if code:
            raise Failed(lines[-1] if lines else f"machine.sh {word} ends with {code}: {out[-300:]}")
        return out

    def reach(self):
        """machine.sh into the machine's memory: from this Mac, which then gets what the machine shows; or, with --from, from the folder on
        the disk at SCSI 0:2:2."""
        url, tries = self.server.url, 15 if self.o.source else 40
        code, _ = self.console.run(f"mkdir -p /tmp/first; n=0; until wget -q -O /tmp/first/machine.sh {url}/machine.sh; do n=$((n+1)); "
                                   f"[ $n != {tries} ] || break; sleep 3; done; [ $n != {tries} ]", 400 * self.o.slow)
        if not code:
            return
        _, out = self.console.run("ip addr; ip route; dmesg | grep -i 'link is\\|tg3\\|bnx2x' | tail -n 20", 60 * self.o.slow)
        why = f"petitboot's Linux does not reach this Mac on {url.split('/')[2]}: no cable, no address or a closed port"
        if not self.o.source:
            raise Failed(f"{why}\n{out}")
        say(f"{why}; only the files on the disk are used")
        code, out = self.console.run("n=0; F=; until [ -n \"$F\" ] || [ $n = 40 ]; do n=$((n+1)); for d in /sys/class/scsi_device/*:2:2:0/device/block/*; do "
                                     f"for m in /var/petitboot/mnt/dev/${{d##*/}}*{self.o.source}; do [ ! -f $m/machine.sh ] || F=$m; done; done; "
                                     "[ -n \"$F\" ] || sleep 3; done; [ -n \"$F\" ] && cp $F/machine.sh /tmp/first/", 200 * self.o.slow)
        if code:
            raise Failed(f"no {self.o.source}/machine.sh on a file system petitboot has mounted from SCSI 0:2:2")
        _, out = self.console.run("grep _sum= /tmp/first/machine.sh", 30 * self.o.slow)
        with open(os.path.join(self.o.www, "machine.sh")) as f:
            if any(line not in out for line in re.findall(r"^\w+_sum=.*$", f.read(), re.M)):
                raise Failed(f"the files in {self.o.source} are not those of this start: first.sh --files makes them anew")

    def read(self):
        self.reach()
        if self.machine:                                    # a second try
            return
        self.part("read all" if self.o.read_all or self.o.only_read else "read", 900)
        path = os.path.join(self.o.machine, "s822.fdt")
        if os.path.exists(path):
            self.machine = tree(path)
            m = self.machine
            say(f"the machine by its tree: {m['model']}, {m['chips']} chips, {m['cores']} cores, {m['threads']} threads, "
                f"{m['memory'] / (1 << 30):.0f} GiB in {m['banks']} banks, timebase {m['timebase']} Hz")
            if "ibm,powernv" not in m["compatible"]:
                raise Failed(f"this machine does not run OPAL: {m['compatible']!r}")

    def start(self):
        if self.o.entry:
            self.by_entry()
        else:
            self.load()
        say("kexec: the layer and the kernel take over")
        self.console.type(f"\x15{INTO}\r")
        self.follow()

    def load(self):
        folder = ""
        if self.o.source:
            found = None
            try:
                found = re.search(r"^first= disk (\S+)$", self.part(f"disk {self.o.source}", 60), re.M)
            except Failed:
                pass                                        # it is said; the network is the other way
            folder = found[1] if found else ""
        self.part(f"load {folder}", 900)
        self.where = "on"

    def follow(self):
        for name, pattern, seconds in STAGES + [SHELL if self.single else WHOLE]:
            dead = DEAD
            if name == STAGES[0][0]:                        # the menu's last drawing may still come; what petitboot's Linux says counts here
                dead = {k: v for k, v in DEAD.items() if k != "the machine started again"} | {"Linux stands still": r"BUG: soft lockup[^\n]*\n"}
            end, came = time.monotonic() + seconds * self.o.slow, None
            while not came:                                 # a driver may speak into the prompt: ENTER, when it is quiet, gives another
                try:
                    came, found = self.console.wait({name: pattern, **dead}, max(1, end - time.monotonic()), quiet=10 if name == SHELL[0] else None)
                except Late as late:
                    if name == STAGES[0][0]:
                        raise NotStarted(str(late))
                    raise
                if not came:
                    self.console.type(ENTER)
            if came != name:
                self.console.settle(20 * self.o.slow, 120 * self.o.slow)
                raise (NotStarted if name == STAGES[0][0] else Failed)(f"{came} before \"{name}\": {found[0].strip()[:200]}")
            say(f"{name}: {found[0].strip()[:200]}")
            if name == "the root is there" and ("rd=md0" in self.o.words.split()) != ("md0" in found[0]):
                raise Failed("the root is not the one asked for")
            if name == "the root is there" and "md0" not in found[0] and not self.single:
                self.where = "stays"                        # from here on it writes to its disk: only a panic ends it by the power
                self.guard.arm(False)
            if name == SHELL[0] and (self.o.stay or self.o.after):      # a root on a disk is not cut off from its writes
                self.where = "stays"
                self.guard.arm(False)
            if name.startswith("interrupts"):
                self.machine["hid0"] = re.findall(r"0x[0-9a-f]{16}", found[0])[-1]

    def volumes(self):
        """What PowerNVIPR said of each volume: into volumes.txt, compared with the list Linux gave. Without ipr_write all are read-only. A
        volume of another system that wants START UNIT does not get it: the driver leaves it alone and has no device id to show."""
        end = time.monotonic() + 60 * self.o.slow               # the adapter of the S822 is there 24 s after the driver's start
        while True:
            with open(os.path.join(self.o.record, "console.txt")) as f:
                text = re.sub(r"(?m)^ *[0-9.]+ ", "", f.read())
            if "PowerNVIPR" not in text:
                return
            wanted = re.search(r"PowerNVIPR: \S+: \d+ resources: volumes (\d+)", text)
            lines = sorted(set(re.findall(r"PowerNVIPR: (0:2:\d+: handle .*)", text)))
            told = set(re.findall(r"PowerNVIPR: (0:2:\d+): (?:handle|lost)", text))
            if wanted and len(told) >= int(wanted[1]) or "PowerNVIPR: " in text and re.search(r"PowerNVIPR: \S+: given up", text):
                break
            if time.monotonic() > end:
                say("  the adapter's volumes are not all named in 60 s")
                break
            self.console.settle(2, 5)
        with open(os.path.join(self.o.record, "volumes.txt"), "w") as f:
            print("\n".join(lines), file=f)
        here, wrong = {}, []
        asleep = set(re.findall(r"PowerNVIPR: (0:2:\d+): it wants START UNIT, which this volume does not get", text))
        if asleep:
            say(f"  left alone, since they want START UNIT and are other systems': {', '.join(sorted(asleep))}")
        for line in lines:
            say(f"  {line}")
            name, device, aix, rest = re.match(r"(0:2:\d+): .*?device id ([0-9a-f]+),.*AIX's label (yes|no), (.*)", line).groups()
            here[name] = device
            if rest.startswith("WRITABLE") and not re.search(rf"\bipr_write=\S*\b{name}\b", self.o.words):
                wrong.append(f"{name} may be written to")
        if os.path.exists(self.o.volumes):
            with open(self.o.volumes) as f:
                linux = {name: device for name, device in re.findall(r"(?m)^== (0:2:\d+):0\n(?:  .*\n)*?  device_id=0x([0-9a-f]+)", f.read())}
            wrong += [f"{name} is {here.get(name, 'not there')}, Linux has {linux.get(name, 'none')}" for name in sorted(here | linux)
                      if here.get(name) != linux.get(name) and name not in asleep]
            say(f"{len(here)} volumes, {len(linux)} in Linux's list: " + ("; ".join(wrong) or "the same device ids by the same names"))
        if wrong or not here:
            self.bad.append("volumes")
            say("BAD  volumes: " + ("; ".join(wrong) or "none is named on the console"))

    def ports(self):
        """What the driver of the network chip said, each line once."""
        with open(os.path.join(self.o.record, "console.txt")) as f:
            lines = re.findall(r"PowerNVBCM5719: \S+ (port \d: [^\n]*)", f.read())
        for line in dict.fromkeys(lines):
            say(f"  {line[:200]}")

    # --- at the Mac's shell

    def checks(self, rows):
        m = self.machine
        names = {name: m.get(name, "unknown") for name in ("chips", "cores", "threads", "memory", "timebase", "hid0")}
        names["url"] = self.server.url
        names["bundle"] = "unknown"
        if not self.o.entry:
            with open(os.path.join(self.o.www, "machine.sh")) as f:     # the files of this start and their sums, for the network's check
                names["bundle"] = (re.search(r"^bundle_sum=([0-9a-f]{64})", f.read(), re.M) or ["", "unknown"])[1]
        folder = os.path.join(self.o.record, "checks")
        os.makedirs(folder, exist_ok=True)
        with open(rows) as f:
            rows = [line.rstrip("\n").split("\t") for line in f if line.strip() and not line.startswith("#")]
        self.console.settle(5, 60 * self.o.slow)            # drivers still speak when the first prompt is there
        if not os.path.exists(os.path.join(self.o.record, "volumes.txt")):
            self.volumes()
        for name, seconds, right, command in rows:
            command = command.format(**names)
            try:
                cuts = self.console.cuts
                code, out = self.console.run(command, int(seconds) * self.o.slow)
                if self.console.cuts > cuts and not re.search(right.format(**names), f"{out}\nstatus {code}"):
                    say(f"  {name}: the console was cut, once more")
                    code, out = self.console.run(command, int(seconds) * self.o.slow)
            except Dead as dead:
                self.bad.append(name)
                raise Failed(f"the kernel stopped in the check {name}: {dead}")
            except Late as late:
                self.bad.append(name)
                say(f"BAD  {name}: {late}")
                self.console.type("\x03\x03\r")
                self.console.run("true", 30 * self.o.slow)  # a shell that does not come back ends the checks
                continue
            if name == "fsck" and not code and "appears to be OK" in out and re.search("MODIFIED|REPAIRED", out) and "REBOOT" not in out:
                # after a loss of power this is its way to say "repaired": the volume counts when a second look finds nothing to do
                say("  fsck: THE VOLUME WAS REPAIRED (fsck-repaired.txt); it is looked at once more")
                with open(os.path.join(folder, "fsck-repaired.txt"), "w") as f:
                    print(f"$ {command}\n{out}\nstatus {code}", file=f)
                code, out = self.console.run(command, int(seconds) * self.o.slow)
                say("  fsck, the second look: " + ("nothing found, nothing changed" if not code and "appears to be OK" in out
                                                   and not re.search("MODIFIED|REPAIRED", out) else "NOT CLEAN, the start stops here"))
            took = time.monotonic() - self.console.began_at
            out = "\n".join(line.rstrip() for line in out.split("\n"))
            with open(os.path.join(folder, re.sub(r"\W+", "-", name) + ".txt"), "w") as f:
                print(f"$ {command}\n{out}\nstatus {code}, {took:.1f} s", file=f)
            good = re.search(right.format(**names), f"{out}\nstatus {code}")
            if name == "~picture" and good:
                with open(os.path.join(folder, "picture.jpg"), "wb") as f:
                    f.write(base64.b64decode("".join(good[1].split())))
            if name == "clock":
                good = good if 29.5 <= took <= 33 else None
            if good:
                say(f"good {name}, {took:.1f} s: {good[0].splitlines()[0][:150]}")
            else:
                known = name.startswith("~")
                if not known:
                    self.bad.append(name)
                say(f"{'known' if known else 'BAD '} {name}: " + " / ".join([*out.split("\n")[-3:], f"status {code}, {took:.1f} s"])[:400])

    # --- all of it

    def go(self):
        for left in 2, 1, 0:
            try:
                self.petitboot(self.power())
                if self.o.entry and self.o.by_menu:
                    self.follow()
                    break
                if not self.o.entry:
                    self.read()
                if self.o.only_read:
                    say("only read, as asked")
                    return
                self.start()
                break
            except Other as why:
                self.guard.arm(False)
                self.where = "other"
                say(f"{why}")
                if not self.o.shut_down or not self.shut_down():
                    raise Failed("the other system runs and is left alone: it is to be shut down in order (--shut-down), not by the power")
                if not left:
                    raise
                time.sleep(10)
            except NotStarted as why:
                self.where = "on"
                if not left:
                    raise
                say(f"not started: {why}; once more from the switch-on")
                if not switch_off(self.o.ipmi, self.o.slow):
                    raise Failed("the machine does not go off")
                time.sleep(10)
        if self.single:
            self.checks(self.o.checks)
            self.ports()
        if self.o.after:
            self.whole()

    def whole(self):
        """The whole system of a disk, and what is asked in the shell it has on the console (checks-root.tsv puts it there)."""
        if self.single:
            if self.bad:
                raise Failed("the volume does not go on to the whole system with a bad check; its shell is on the console")
            say("the single user's shell ends, the whole system starts")
            self.console.type("\x15exit\r")
            name, pattern, seconds = WHOLE
            name, found = self.console.wait({name: pattern, **DEAD}, seconds * self.o.slow)
            if name != WHOLE[0]:
                self.where = "on"
                raise Failed(f"{name} before the login window: {found[0].strip()[:200]}")
            say(f"{name}: {found[0].strip()[:200]}")
        try:
            self.console.run("true", 120 * self.o.slow)
        except Late:
            say("no shell answers on the console of the whole system")
            self.bad.append("console shell")
            return
        self.checks(self.o.after)

    def end(self):
        """Shuts a running system down by the shell on its console, and waits until its disk is written out and the machine is off."""
        code, words = ask(self.o.ipmi, "status")
        if code or "is on" not in words:
            raise Failed(f"nothing to shut down: {words}")
        self.console.open()
        self.console.run("sync", 120 * self.o.slow)
        say("the system is asked to shut down")
        self.console.type("\x15/sbin/shutdown -h now\r")
        try:
            name, found = self.console.wait({"written out": r"PowerNVIPR: [^\n]*its cache is on the disks[^\n]*\n", **DEAD}, 300 * self.o.slow)
            say(f"{name}: {found[0].strip()[:200]}")
        except Late as late:
            name = ""
            say(f"BAD  the SAS adapter's driver does not say that its cache is on the disks: {late}")
        if name != "written out":
            self.bad.append("cache on the disks")
        end = time.monotonic() + 300 * self.o.slow
        while time.monotonic() < end:
            code, words = ask(self.o.ipmi, "status")
            if code == 0 and "is off" in words:
                say("the machine is off by itself")
                return
            self.console.settle(5, 10)
        raise Failed("the machine is still on; its system is left as it is, first.sh --only-off switches off at once")

    def finish(self, went):
        """Brings the machine to its end state and says it. After the kexec, and when it is not known what runs, that is off, unless
        the system came to its shell and is to stay."""
        if went and (self.o.stay or not self.single) and not self.o.only_read:
            say("the system runs and stays" + ("" if self.single else ", it is to be shut down by itself")
                + "; first.sh --only-off switches the machine off at once")
            self.guard.arm(False)
            self.runs = True
            return True
        if self.where == "stays":
            say("the system runs on, however this ends: first.sh --end shuts it down; --only-off takes the power from it")
            self.runs = True
            return True
        if self.where == "on" and hasattr(self, "from_here"):
            self.console.settle(3, 10)
            if self.other():
                self.where = "other"
        if self.where == "other":
            self.guard.arm(False)
            if self.o.shut_down and self.shut_down():
                self.guard.arm(False)
                return True
            say("another system than ours runs on the machine: it is left alone, to be shut down in order (--shut-down), not by the power")
            return True
        if self.where == "untouched":
            say("the machine is as it was found")
            return True
        if self.where == "petitboot" and not went:
            say("the machine stands in petitboot, nothing was started; first.sh started again goes on there, first.sh --only-off switches it off")
            self.guard.arm(False)
            return True
        if switch_off(self.o.ipmi, self.o.slow):
            self.guard.arm(False)
            return True
        self.guard.arm(False)
        say("THE STATE OF THE MACHINE IS NOT KNOWN: the service processor did not say that it is off. "
            "By hand: ASMI, Power/Restart Control, Immediate Power Off")
        return False


def recorder(path):
    """(pid, record) of the recorder in the background, when there is one."""
    try:
        with open(path) as f:
            pid, record = f.read().split("\n")[:2]
        line = subprocess.run(["ps", "-o", "command=", "-p", str(int(pid))], capture_output=True, text=True).stdout
    except (OSError, ValueError):
        return None
    return (int(pid), record) if "--watch" in line else None


def take_over(path):
    """There is one console session: the recorder of an earlier start gives it up before anything else is done."""
    found = recorder(path)
    if not found:
        return
    os.kill(found[0], signal.SIGTERM)
    end = time.monotonic() + 40
    while recorder(path) and time.monotonic() < end:
        time.sleep(0.5)
    if recorder(path):
        os.kill(found[0], signal.SIGKILL)
    say(f"the console was recorded until now: {found[1]}/after.txt")


def watch(o):
    """The recorder: the console of a system that stays, into after.raw and after.txt of its start's record, each line with the time of day. It opens a
    session that was cut again, and ends when another first.py asks for the console, when the machine is off, or when the command that
    reaches the service processor is gone (a rehearsal's end)."""
    ends = []
    for number in signal.SIGINT, signal.SIGTERM, signal.SIGHUP:
        signal.signal(number, lambda *_: ends.append("the console is wanted elsewhere"))
    with open(o.watch_file, "w") as f:
        print(f"{os.getpid()}\n{o.record}", file=f)
    subprocess.Popen(["caffeinate", "-i", "-w", str(os.getpid())], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    console, heard, off = Console(o.ipmi, o.record, "after", clock=True), time.monotonic(), 0
    console.note("[the recorder begins]\n")
    while not ends:
        if console.read(2):
            heard = time.monotonic()
        if not os.path.exists(o.ipmi):
            ends.append("the way to the service processor is gone")
        elif time.monotonic() - heard > 60:
            heard = time.monotonic()
            code, words = ask(o.ipmi, "status")
            off = off + 1 if code == 0 and "is off" in words else 0
            if off > 1:
                ends.append("the machine is off")
    console.note(f"\n[the recorder ends: {ends[0]}]\n")
    console.close()
    if os.path.exists(o.ipmi):
        ask(o.ipmi, "free")
    for name in ("after.raw", "after.txt") if o.own else ():
        if subprocess.run([o.ipmi, "--not-in", os.path.join(o.record, name)]).returncode:
            os.remove(os.path.join(o.record, name))
    os.remove(o.watch_file)
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--watch-file", required=True)
    for name in ("ipmi", "serve", "www", "record", "machine", "checks", "words", "volumes"):
        parser.add_argument(f"--{name}", required=True)
    parser.add_argument("--from", dest="source", default="")
    parser.add_argument("--shut-down", default="")
    parser.add_argument("--entry", default="")
    parser.add_argument("--after", default="")
    for name in ("only-read", "read-all", "only-off", "stay", "end", "by-menu", "free", "watch", "own"):
        parser.add_argument(f"--{name}", action="store_true")
    parser.add_argument("--power-on", type=float, default=2700)
    parser.add_argument("--slow", type=float, default=1)
    o = parser.parse_args()
    if o.watch:
        return watch(o)
    say.report = open(os.path.join(o.record, "report.txt"), "a", buffering=1)
    take_over(o.watch_file)
    if o.free:
        return 0
    if o.only_off:
        return 0 if switch_off(o.ipmi, o.slow) else 3
    for number in signal.SIGTERM, signal.SIGHUP:
        signal.signal(number, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    guard = Guard(o.ipmi, os.path.join(o.record, "report.txt"))
    address, _, port = o.serve.partition(":")
    server = Server(o.www, o.machine, address, int(port or 0))
    if not o.end and not o.entry:                           # nothing is fetched then
        with open(os.path.join(o.www, "machine.sh"), "r+") as script:
            text = script.read()
            script.seek(0)
            script.write(f"url={server.url}\n{text}")
        server.start()
    first = First(o, Console(o.ipmi, o.record), server, guard)
    went = False
    try:
        first.end() if o.end else first.go()
        went = True
    except Dead as dead:
        first.where = "on"
        say(f"NOT DONE: {dead}")
    except KeyboardInterrupt:
        say("stopped by a signal")
    except Exception as error:                              # whatever it was, the machine comes to its end state
        say(f"NOT DONE: {error if isinstance(error, Failed) else repr(error)}")
    for number in signal.SIGINT, signal.SIGTERM, signal.SIGHUP:
        signal.signal(number, signal.SIG_IGN)
    try:
        known = o.end or first.finish(went)
    finally:
        first.console.close()
        ask(o.ipmi, "free")
        if first.runs or o.end and not went and "is on" in ask(o.ipmi, "status")[1]:
            subprocess.Popen([sys.executable, "-I", os.path.abspath(__file__), "--watch", *(["--own"] if o.own else []), "--watch-file", o.watch_file, "--ipmi", o.ipmi,
                              "--record", o.record, "--serve=", "--www=", "--machine=", "--checks=", "--words=", "--volumes="],
                             start_new_session=True, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=open(os.path.join(o.record, "after.err"), "w"))
            say("the console goes on being recorded, in after.txt of this record, until --end, --only-off, --free or the next start")
    if first.bad:
        say(f"bad checks: {', '.join(first.bad)}")
    say("done, all as it is to be" if went and known and not first.bad else "not all as it is to be")
    return 3 if not known else 0 if went and not first.bad else 1


if __name__ == "__main__":
    sys.exit(main())
