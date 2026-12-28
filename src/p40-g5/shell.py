#!/usr/bin/env python3
"""Commands for the root shell on the serial line of the guest that src/p40-g5/run.sh starts.
usage: shell.py <socket> [<command> ...]
Waits for the prompt, sends each command and prints the line from there to the next prompt. The wait ends when the line is silent for
600 s. Characters are sent 50 ms apart, since the kernel polls the serial line.
Exits 0 when every prompt came, 1 when one did not, 2 on a usage error.
"""
import socket, sys, time

PROMPT, SILENCE = b"root# ", 600


def answer(line):
    got, since = b"", time.monotonic()
    while not got.endswith(PROMPT):
        try:
            data = line.recv(4096)
        except socket.timeout:
            if time.monotonic() - since > SILENCE:
                break
            continue
        if not data:
            break
        got, since = got + data.replace(b"\r", b"").replace(b"\0", b""), time.monotonic()
    print(got.decode(errors="replace"), end="", flush=True)
    return got.endswith(PROMPT)


if len(sys.argv) < 2:
    print(__doc__, file=sys.stderr)
    sys.exit(2)
line = socket.socket(socket.AF_UNIX)
line.connect(sys.argv[1])
line.settimeout(1)
line.send(b"\n")
done = answer(line)
for command in sys.argv[2:]:
    if not done:
        break
    for character in command.encode() + b"\n":
        line.send(bytes([character]))
        time.sleep(0.05)
    done = answer(line)
print()
sys.exit(0 if done else 1)
