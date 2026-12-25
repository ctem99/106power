#!/usr/bin/env python3
"""The console side of drive.sh, which calls it with everything it needs (its head says what the two do).
What to do next is read from the machine each time: the console shows petitboot's menu, a shell or a login prompt, and on
the live system step.sh says which steps are done. So a lost line, or a new start of drive.sh, goes on where the machine
is. Every wait is for text on the console; the limit ends only a run in which it never comes.
Exit: 0 done, 1 failed, 4 stopped for the yes to the disk.
"""
import argparse, errno, functools, hashlib, http.server, os, pty, re, secrets, select, shlex, signal, subprocess, sys, threading, time
import tty

STEPS = ["00-disk", "01-stage3", "02-base", "03-kernel", "04-desktop"]
ADDRESS = "0:2:2"
STEP = "/root/p15/src/p15-gentoo/step.sh"
WORK = "/home/user/106power"
CODES = re.compile(rb"\x1b(?:\[[0-9;?]*[ -/]*[@-~]|[()][0-9A-Z]|[^\[()])|[\x00-\x08\x0b-\x1f\x7f]")
CUT = re.compile(rb"\x1b(?:\[[0-9;?]*[ -/]*|[()])?\Z")
MENU = r"Petitboot \(|Welcome to Petitboot"
SHELL = r"(?:^|\n)[^\n]{0,60}# \Z"
LOGIN = r"login: \Z"
QUIET = 15
REDRAW, ENTER = "\x0c", "\r"


class Lost(Exception):
    """The line ended or the console did not say what was waited for: look again."""


class Stop(Exception):
    def __init__(self, text, code=1):
        super().__init__(text)
        self.code = code


def say(text):
    print(f"{time.strftime('%H:%M:%S')} {text}", flush=True)


class Console:
    def __init__(self, command, record, limit, before=None):
        self.command, self.limit, self.before = command, limit, before
        self.process, self.text, self.rest, self.count = None, "", b"", 0
        self.token = secrets.token_hex(2)
        self.record = open(os.open(record, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600), "wb", buffering=0)

    def open(self):
        self.close()
        if self.before:
            self.before()
        self.line, side = pty.openpty()
        tty.setraw(side)
        self.process = subprocess.Popen(self.command, shell=True, stdin=side, stdout=side, stderr=side,
                                        start_new_session=True)
        os.close(side)
        self.text, self.rest, self.heard = "", b"", time.monotonic()

    def close(self):
        if self.process:
            try:
                os.killpg(self.process.pid, signal.SIGTERM)
            except (ProcessLookupError, PermissionError):   # it has ended by itself
                pass
            self.process.wait()
            os.close(self.line)
            self.process = None

    def read(self, seconds):
        """Takes what the console says within that time; False when it said nothing."""
        if not select.select([self.line], [], [], max(0, seconds))[0]:
            return False
        try:
            data = os.read(self.line, 65536)
        except OSError:
            data = b""
        if not data:
            raise Lost("the console's line ended")
        self.heard = time.monotonic()
        self.record.write(data)
        data = self.rest + data
        cut = CUT.search(data)
        self.rest = data[cut.start():] if cut else b""
        self.text += CODES.sub(b"", data[:cut.start()] if cut else data).decode(errors="replace")
        return True

    def wait(self, patterns, quiet=None, each=None):
        """The name and match of the first of the named patterns the text holds, which is dropped up to the match's end;
        (None, None) when the console said nothing for `quiet` seconds. The lines before the match go to `each`."""
        while True:
            for name, pattern in patterns.items():
                found = re.search(pattern, self.text)
                if found:
                    if each:
                        for line in self.text[:found.start()].split("\n"):
                            each(line)
                    self.text = self.text[found.end():]
                    return name, found
            if each and "\n" in self.text:
                lines, self.text = self.text.rsplit("\n", 1)
                for line in lines.split("\n"):
                    each(line)
                self.text = "\n" + self.text
            self.text = self.text[-262144:]
            if not self.read(quiet or self.limit):
                if time.monotonic() - self.heard > self.limit - 1:
                    raise Lost(f"the console said nothing for {self.limit} s")
                return None, None

    def type(self, text):
        """In pieces, each after an answer to the one before, so that no buffer on the way runs over."""
        for at in range(0, len(text), 16):
            os.write(self.line, text[at:at + 16].encode())
            self.read(5)

    def look(self, keys):
        """What the console shows: menu, shell or login. The keys are typed one after another, the last one repeated."""
        name, count = None, 0
        while not name:
            self.type(keys[min(count, len(keys) - 1)])
            count += 1
            name, _ = self.wait({"login": LOGIN, "shell": SHELL, "menu": MENU}, quiet=QUIET)
        return name

    def begin(self, command):
        """Types a command between two marks; printf fills the values in, so the echo of the line is not taken for them."""
        self.count += 1
        mark = f"{self.token}{self.count}"
        self.type(f"\x15printf '\\n@@%s@@\\n' b{mark}; {command}; printf '\\n@@%s=%s@@\\n' e{mark} $?\r")
        if not self.wait({"begin": f"@@b{mark}@@\n"}, quiet=8 * QUIET)[0]:
            raise Lost("the shell did not take a command")
        return {"end": rf"\n@@e{mark}=(\d+)@@\n"}

    def run(self, command, show=None):
        """Exit code and output of a command; its lines go to `show` as they come."""
        lines = []

        def line(text):
            if text.strip():
                lines.append(text)
                if show:
                    show(text)
        _, found = self.wait(self.begin(command), each=line)
        return int(found[1]), "\n".join(lines)


class Server(threading.Thread):
    """Serves the files of one folder under a name made for this start."""
    def __init__(self, folder, address, port):
        super().__init__(daemon=True)
        self.token = secrets.token_hex(8)
        token = self.token

        class Files(http.server.SimpleHTTPRequestHandler):
            def translate_path(self, path):
                found = re.fullmatch(rf"/{token}/([a-z0-9]+(?:\.[a-z0-9]+)?)", path)
                return os.path.join(folder, found[1]) if found else os.path.join(folder, "none", "none")

            def log_message(self, *_):
                pass
        make = functools.partial(http.server.ThreadingHTTPServer, RequestHandlerClass=Files)
        try:
            self.server = make((address, port))
        except OSError as error:
            if error.errno != errno.EADDRNOTAVAIL:
                raise
            self.server = make(("127.0.0.1", port))     # an address that is this Mac only for a guest of an emulator
        self.url = f"http://{address}:{self.server.server_address[1]}/{token}"

    def run(self):
        self.server.serve_forever()


class Drive:
    def __init__(self, o, console, url):
        self.o, self.console, self.url, self.installed = o, console, url, ""

    def go(self):
        keys = self.power()
        lost = 0
        self.console.open()
        while True:
            try:
                shows = self.console.look(keys)
                keys = getattr(self, shows)()
                lost = 0
                if keys is None:
                    return
            except Lost as error:
                lost += 1
                if lost == 5:
                    raise Stop(f"{error}, five times; when the machine hangs, start again with --restart")
                say(f"{error}; taking it up again")
                keys = [REDRAW, REDRAW, ENTER]
                self.console.open()

    def ipmi(self, *words, check=True):
        done = subprocess.run([self.o.ipmi, *words], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        if check and done.returncode:
            raise Stop(f"{os.path.basename(self.o.ipmi)} {' '.join(words)}: {(done.stderr + done.stdout).strip()}")
        return done.stdout

    def power(self):
        """Powers the machine on where that is this command's, and gives the keys look() may type: ENTER in petitboot's menu
        would start its selected entry."""
        if not self.o.ipmi:
            return [REDRAW, REDRAW, ENTER]
        on = "is on" in self.ipmi("chassis", "power", "status")
        if on and self.o.restart:
            self.ipmi("chassis", "power", "off")
            while "is on" in self.ipmi("chassis", "power", "status"):
                time.sleep(5)
            on = False
        if not on:
            self.ipmi("chassis", "power", "on")
            say("the machine is powered on")
        return [REDRAW, REDRAW, ENTER] if on else [REDRAW]

    def menu(self):
        say("petitboot's menu")
        self.console.type("x")
        return [REDRAW, REDRAW, ENTER]

    def shell(self):
        code, _ = self.console.run("[ -d /var/petitboot ]")
        if code == 0:
            return self.petitboot()
        _, name = self.console.run("hostname")
        if name.strip() != "livecd":
            raise Stop(f"a shell of {name.strip()} is on the console, neither petitboot nor the live system")
        return self.live()

    def petitboot(self):
        say("petitboot's shell: fetching what is to be started")
        script = f"{self.url}/petitboot.sh"
        end = self.console.begin(f"n=0; until wget -q -O /tmp/p {script} || [ $n = 60 ]; do n=$((n+1)); sleep 3; done; "
                                 f"sh /tmp/p {self.installed}")
        shows, found = self.console.wait({"start": r"p15: starting ([^\n]*)\n", "no": r"p15: not started, ([^\n]*)\n", **end})
        if shows == "start":
            say(f"starting {found[1]}")
            shows, found = self.console.wait({"no": r"p15: not started, ([^\n]*)\n", "login": LOGIN, "shell": r"livecd[^\n]*# \Z"})
        if shows == "no":
            raise Stop(found[1])
        if shows == "end":
            raise Stop(f"petitboot's Linux does not reach {self.o.serve} over the internet network")
        return [ENTER]

    def live(self):
        run = self.console.run
        say("the live system")
        run("dmesg -n 1")
        code, _ = run(f"n=0; until curl -fsS -o /root/p15.tar {self.url}/p15.tar || [ $n = 60 ]; do n=$((n+1)); sleep 3; done; "
                      "[ $n != 60 ]")
        if code:
            raise Stop(f"the live system does not reach {self.o.serve} over the internet network")
        code, _ = run(f"echo '{self.o.sum}  /root/p15.tar' | sha256sum -c && tar x -C /root -f /root/p15.tar")
        if code:
            raise Stop("the payload did not come whole")
        for step in STEPS:
            while (state := self.state(step)) != "done":
                if step == "00-disk":
                    self.disk()
                    continue
                if state != "running":
                    say(f"{step} starts")
                    code, out = run(f"{' '.join(['env', *map(shlex.quote, self.o.env)])} {STEP} start {step}")
                    if code:
                        raise Stop(out)
                code, _ = run(f"{STEP} wait {step}", show=say)
                if code not in (0, 4):
                    raise Stop(f"{step} did not end with its DONE line; started again, drive.sh goes on from it")
            say(f"{step} is done")
            if step == self.o.until:
                raise Stop(f"stopped after {step}, as asked", 0)
        self.installed = "install"
        say("restarting into the new install")
        self.console.type(f"{STEP} restart\r")
        self.console.wait({"menu": MENU})
        self.console.type("x")
        return [REDRAW]

    def state(self, step):
        code, out = self.console.run(f"{STEP} state")
        found = re.search(rf"^state {step} (\w+)$", out, re.M)
        if code or not found:
            raise Stop(f"step.sh state: {out}")
        return found[1]

    def disk(self):
        """The yes is for the disk's address, model, serial number and size, seen again just before the address is typed."""
        code, out = self.console.run(f"{STEP} disk")
        disk = dict(re.findall(r"^disk (\w+): (.*?) *$", out, re.M))
        if code or len(disk) != 6 or disk["hctl"].rpartition(":")[0] != ADDRESS:
            raise Stop(f"{out}\n00-disk.sh does not take the disk at SCSI {ADDRESS}")
        code = hashlib.sha256("|".join(disk[k] for k in ("hctl", "model", "serial", "size")).encode()).hexdigest()[:12]
        size = int(disk["size"])
        shown = "\n".join([f"  SCSI address  {disk['hctl']} ({disk['name']})", f"  model         {disk['model']}",
                           f"  serial        {disk['serial'] or 'none given'}", f"  size          {size} bytes ({size / 1e9:.1f} GB)",
                           f"  partitions    {disk['partitions'] or 'none'}"])
        if self.o.yes != code:
            other = "This is not the disk the yes was given for.\n" if self.o.yes else ""
            raise Stop(f"{other}The install goes on this disk, which is wiped for it:\n{shown}\n"
                       f"If it is the right one, start again with:\n  {self.o.again} --yes {code}", 4)
        say(f"yes given for the disk\n{shown}")
        end = self.console.begin(f"{STEP.replace('step.sh', '00-disk.sh')}")
        ask = {"ask": rf"Type the SCSI address {ADDRESS} to write over (\w+): \Z"}
        lines = []
        shows, found = self.console.wait({**ask, **end}, each=lines.append)
        if shows == "ask":
            right = found[1] == disk["name"]
            self.console.type(f"{ADDRESS if right else ''}\r")
            _, found = self.console.wait(end, each=lines.append)
            if not right:
                raise Stop("00-disk.sh asked for another disk than its dry run")
        if found[1] != "0" or self.console.run(f"{STEP} keep")[0]:
            raise Stop("\n".join([*filter(str.strip, lines[-20:]), "00-disk did not end with its DONE line"]))

    def login(self):
        """The new install says its address in the lines before its login prompt."""
        tries = 0
        key = ["-i", self.o.key, "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes", "-o", "ConnectTimeout=20", "-o",
               "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR"]
        while True:
            self.console.type(ENTER)
            _, found = self.console.wait({"login": r"(?s)\A(.*)login: \Z"})
            if "-s822-" not in found[1]:
                raise Stop("another system is at its login prompt; to power the machine off and on, start again with --restart")
            machine = self.o.machine or (re.findall(r"\d+\.\d+\.\d+\.\d+", found[1]) or [""])[-1]
            host, _, port = machine.partition(":")
            ssh = ["ssh", *key, "-p", port or "22", f"root@{host}"]
            if host and subprocess.run([*ssh, "true"], stdin=subprocess.DEVNULL).returncode == 0:
                break
            tries += 1
            if tries == 30:
                raise Stop(f"the new install is not reached over SSH ({machine or 'it says no address'})")
            time.sleep(5)
        say(f"the new install, reached at {machine}")
        code = subprocess.run([*ssh, f"uname -r; modprobe kvm_pr; runuser -u user -- {WORK}/src/p15-gentoo/05-record.sh"],
                              stdin=subprocess.DEVNULL).returncode
        logs = subprocess.Popen([*ssh, f"tar c -C {WORK}/runs/P15 ."], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
        back = subprocess.run(["tar", "x", "-C", self.o.runs], stdin=logs.stdout).returncode
        if logs.wait() or back:
            raise Stop(f"the logs did not come back whole to {self.o.runs}")
        say(f"logs and records are in {self.o.runs}")
        if code:
            raise Stop("05-record.sh did not end with its DONE line")
        return None


def main():
    parser = argparse.ArgumentParser()
    for name in ("console", "ipmi", "serve", "machine", "yes", "until", "key", "runs", "www", "sum", "again", "record"):
        parser.add_argument(f"--{name}", default="")
    parser.add_argument("--env", action="append", default=[])
    parser.add_argument("--limit", type=int, default=3600)
    parser.add_argument("--restart", action="store_true")
    o = parser.parse_args()
    address, _, port = o.serve.partition(":")
    server = Server(o.www, address, int(port or 0))
    with open(os.path.join(o.www, "petitboot.sh"), "r+") as script:
        text = script.read()
        script.seek(0)
        script.write(f"url={server.url}\n{text}")
    server.start()
    o.serve = server.url.rpartition("/")[0]
    console = Console(o.console, o.record, o.limit)
    drive = Drive(o, console, server.url)
    if o.ipmi:
        console.before = lambda: drive.ipmi("sol", "deactivate", check=False)
    try:
        drive.go()
        say("the install is done")
        return 0
    except Stop as stop:
        say(str(stop))
        return stop.code
    except KeyboardInterrupt:
        say("stopped; a running step goes on, and drive.sh started again takes it up")
        return 1
    finally:
        console.close()
        if o.ipmi:
            drive.ipmi("sol", "deactivate", check=False)


if __name__ == "__main__":
    sys.exit(main())
