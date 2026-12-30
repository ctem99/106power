#!/usr/bin/env python3
"""A machine for rehearsals of first.sh on this Mac: QEMU's powernv8 behind a service processor that speaks IPMI 2.0 (RMCP+, cipher
suite 3) on 127.0.0.1, so that the same ipmitool as for the S822 switches the machine and carries its console (serial over LAN).
usage: bench.py [option]... <folder> -- <QEMU command line without -serial>
  --port N         UDP port (6230)
  --rate N         the console gives at most N characters a second (default: as fast as it comes)
  --start S        seconds from the switch-on to the machine's first instruction, in which the console refuses (default 5)
  --drop N         the console's session is cut once after N characters of the machine
  --freeze TEXT    the machine stands still when it has said this, once in its first run
  --deaf N         the first N commands to switch the machine off are taken and do nothing
In <folder>: ready (made when the port is served), bench.txt (what was asked, with the time), qemu.txt. The machine's text without a
session goes to nobody. Ends on SIGTERM, with QEMU. It is made with pyghmi (python3 -m venv; pip install pyghmi==1.6.20).
"""
import argparse, os, select, shlex, signal, socket, subprocess, sys, time

import pyghmi.ipmi.bmc as bmc
import pyghmi.ipmi.private.session as session

USER = PASSWORD = "bench"        # the S822 has an empty name, which pyghmi does not take


class Machine(bmc.Bmc):
    def __init__(self, options, command):
        self.o, self.command = options, command
        self.qemu = self.line = None
        self.begins = None
        self.waiting = b""
        self.given, self.since = 0, time.monotonic()
        self.dropped = not options.drop
        self.text, self.said = 0, b""
        self.log = open(os.path.join(options.folder, "bench.txt"), "a", buffering=1)
        self.path = os.path.join(options.folder, "serial")
        super().__init__({USER: PASSWORD}, port=options.port, address="127.0.0.1")
        session.myself = "127.0.0.1"                        # where its thread wakes itself; set by a client only

    def say(self, text):
        print(f"{time.strftime('%H:%M:%S')} {text}", file=self.log)

    # what the chassis is asked
    def get_power_state(self):
        return "on" if self.qemu or self.begins else "off"

    def power_on(self):
        self.say("power on")
        if self.get_power_state() == "off":
            self.begins = time.monotonic() + self.o.start

    def power_off(self):
        if self.o.deaf:
            self.o.deaf -= 1
            self.say("power off, not done")
            return
        self.say("power off")
        self.begins = None
        self.end()

    # the console
    def is_active(self):
        return self.qemu is not None

    def activate_payload(self, request, client):
        self.say("console asked for: " + ("machine off or not yet started" if not self.is_active() else "in use" if self.activated else "given"))
        super().activate_payload(request, client)
        self.waiting = b""

    def deactivate_payload(self, request, client):
        self.say("console given back")
        super().deactivate_payload(request, client)

    def iohandler(self, data):
        if self.line and not isinstance(data, dict):
            self.line.sendall(data if isinstance(data, bytes) else data.encode())

    def cut(self, why):
        if self.activated:
            self.say(f"console cut: {why}")
            try:
                self.sol.close()
            except Exception as error:                      # the session may be gone already
                self.say(f"  {error!r}")
            self.sol, self.activated = None, False

    # the machine
    def begin(self):
        self.begins = None
        if os.path.exists(self.path):
            os.unlink(self.path)
        command = self.command + ["-serial", f"unix:{self.path},server=on,wait=on"]
        with open(os.path.join(self.o.folder, "qemu.txt"), "a") as out:
            print(shlex.join(command), file=out, flush=True)
            self.qemu = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out, stderr=out)
        while self.qemu.poll() is None:
            try:
                self.line = socket.socket(socket.AF_UNIX)
                self.line.connect(self.path)
                break
            except OSError:
                self.line.close()
                self.line = None
                time.sleep(0.1)
        self.say(f"machine started, QEMU {self.qemu.pid}")

    def end(self):
        self.cut("the machine is off")
        if self.line:
            self.line.close()
        if self.qemu:
            if self.qemu.poll() is None:
                self.qemu.send_signal(signal.SIGCONT)
                self.qemu.terminate()
            self.say(f"machine off, QEMU ended with {self.qemu.wait()}")
        self.qemu = self.line = None

    def turn(self):
        if self.begins and time.monotonic() >= self.begins:
            self.begin()
        if self.qemu and self.qemu.poll() is not None:
            self.end()
        if self.line and len(self.waiting) < 65536 and select.select([self.line], [], [], 0)[0]:
            data = self.line.recv(4096)
            if self.activated:
                self.waiting += data
                self.text += len(data)
            self.said = (self.said + data)[-200:]
            if self.o.freeze and self.o.freeze.encode() in self.said:
                self.say("the machine stands still, as asked by --freeze")
                self.o.freeze = ""
                self.qemu.send_signal(signal.SIGSTOP)
        if self.waiting and self.activated and self.sol and not self.sol.awaitingack:
            room = 200
            if self.o.rate:
                room = min(room, int((time.monotonic() - self.since) * self.o.rate) - self.given)
            if room > 0:
                try:
                    self.sol.send_data(self.waiting[:room])
                except AttributeError:                      # pyghmi's server falls over a session that has gone away
                    self.say("console lost")
                    self.sol = None
                    return
                self.given += len(self.waiting[:room])
                self.waiting = self.waiting[room:]
        if not self.waiting:
            self.given, self.since = 0, time.monotonic()
        if not self.dropped and self.text > self.o.drop:
            self.dropped = True
            self.cut("as asked by --drop")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=6230)
    parser.add_argument("--rate", type=int, default=0)
    parser.add_argument("--start", type=float, default=5)
    parser.add_argument("--drop", type=int, default=0)
    parser.add_argument("--freeze", default="")
    parser.add_argument("--deaf", type=int, default=0)
    parser.add_argument("folder")
    parser.add_argument("command", nargs="+")
    o = parser.parse_args()
    os.makedirs(o.folder, exist_ok=True)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    machine = Machine(o, o.command)
    open(os.path.join(o.folder, "ready"), "w").close()
    try:
        while True:
            session.Session.wait_for_rsp(0.02)
            machine.turn()
    finally:
        machine.end()


if __name__ == "__main__":
    sys.exit(main())
