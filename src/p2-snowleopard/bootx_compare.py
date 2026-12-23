#!/usr/bin/env python3
"""Sets a BootX built by src/p2-snowleopard/bootx.sh beside one of Apple's.

usage: bootx_compare.py <Apple's bootx.bootinfo or bootx.xcoff> <the built one>

Each is an XCOFF file, behind a "<CHRP-BOOT>" header in bootx.bootinfo, whose .text begins with the Mach-O header it was made
from. Printed are the script of the header, the XCOFF sections, the Mach-O sections, the number of instructions and of
returns (blr), and the strings only one of the two has.
Exits 0 when the header, the XCOFF sections (address, size, place in the file) and the strings are the same, 1 when one
differs, 2 when a file is not such a BootX. The code itself is not judged: another compiler wrote it.
"""
import struct, sys

HEAD = 20 + 72 + 3 * 40  # the file header, the optional header, three section headers


def load(path):
    data = open(path, "rb").read()
    at = data.find(b"\x01\xdf\x00\x03")  # magic, three sections
    if at < 0:
        raise ValueError("%s: no XCOFF file of three sections" % path)
    x = data[at:]
    sections = {}
    for n in range(3):
        name, _, addr, size, offset = struct.unpack(">8s4I", x[92 + 40 * n:92 + 40 * n + 24])
        sections[name.rstrip(b"\0").decode()] = (addr, size, offset)
    text = x[HEAD:HEAD + sections[".text"][1]]
    if text[:4] != b"\xfe\xed\xfa\xce":
        raise ValueError("%s: .text does not begin with a Mach-O header" % path)
    parts, at_command = {}, 28
    for _ in range(struct.unpack(">I", text[16:20])[0]):
        command, length = struct.unpack(">II", text[at_command:at_command + 8])
        if command == 1:  # LC_SEGMENT
            for n in range(struct.unpack(">I", text[at_command + 48:at_command + 52])[0]):
                s = text[at_command + 56 + 68 * n:][:68]
                addr, size, offset = struct.unpack(">3I", s[32:44])
                name = (s[16:32].rstrip(b"\0") + b"," + s[:16].rstrip(b"\0")).decode()
                parts[name] = (addr, size, x[HEAD + offset:HEAD + offset + size] if offset else b"")
        at_command += length
    return data[:at], sections, struct.unpack(">I", x[36:40])[0], parts


def main(args):
    if len(args) != 2:
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    try:
        apple, built = load(args[0]), load(args[1])
    except (OSError, ValueError, struct.error) as e:
        print("bootx_compare: %s" % e, file=sys.stderr)
        return 2
    same = True

    def line(what, a, b, judged=True):
        nonlocal same
        same = same and (a == b or not judged)
        print("%-18s %-30s %-30s %s" % (what, a, b, "same" if a == b else "differs"))

    line("header, bytes", len(apple[0]), len(built[0]), bool(apple[0] and built[0]))
    if apple[0] and built[0]:
        line("header, content", *["CHRP-BOOT" if h.startswith(b"<CHRP-BOOT>") else "other" for h in (apple[0], built[0])])
        same = same and apple[0] == built[0]
        print("%-18s %s" % ("", "byte for byte the same" if apple[0] == built[0] else "the bytes differ"))
    for name in (".text", ".data", ".bss"):
        line(name, *["%#x + %#x at %#x" % v[1][name] for v in (apple, built)])
    line("entry", *["%#x" % v[2] for v in (apple, built)], False)
    for name in sorted(set(apple[3]) | set(built[3])):
        line(name, *["%#x + %#x" % v[3][name][:2] if name in v[3] else "none" for v in (apple, built)], False)
    code = [[w for (w,) in struct.iter_unpack(">I", v[3]["__TEXT,__text"][2][:v[3]["__TEXT,__text"][1] & ~3])] for v in (apple, built)]
    line("instructions", *[len(c) for c in code], False)
    line("returns (blr)", *[c.count(0x4E800020) for c in code], False)
    strings = [sorted(v[3]["__TEXT,__cstring"][2].split(b"\0")) for v in (apple, built)]
    line("strings", *[len(s) for s in strings])
    for side, own, other in ((args[0], *strings), (args[1], *reversed(strings))):
        for s in sorted(set(own) - set(other)):
            same = False
            print("only in %s: %r" % (side, s.decode("latin-1")))
    return 0 if same else 1


sys.exit(main(sys.argv[1:]))
