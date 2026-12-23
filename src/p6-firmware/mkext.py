#!/usr/bin/env python3
"""Puts kernel extensions into a driver package (Extensions.mkext, version 1), which BootX or the firmware layer hands to xnu.
usage: mkext.py -o OUT [--arch ppc|ppc64] [--from PACKAGE] [--without ID ...] [KEXT.kext ...]     the package's extensions, each KEXT added or put in
                                                            the place of the one with its CFBundleIdentifier; without those
                                                            of the CFBundleIdentifiers ID, which PACKAGE must have.
                                                            ppc64: for a 64-bit kernel, which takes no other package
       mkext.py --list PACKAGE                              identifier, version and size of the binary of each
The format is xnu-1228.15.4 libsa/libsa/mkext.h: "MKXT", "MOSX", length, adler32 of everything from the version field on,
version 0x01008000, number of extensions, cputype, cpusubtype, then for each extension the Info.plist and the binary as
offset, compressed size, real size, time of change; a compressed size of 0 is an uncompressed file (libsa/catalogue.cpp). It
may stand in a fat file (0xCAFEBABE) with a slice per processor, of which the one of the --arch is read. What
comes from PACKAGE keeps its compressed bytes; what is added is stored uncompressed. Only the binary, its part for that --arch, and
the Info.plist of a kext go in, as in Apple's packages.
"""
import os, plistlib, struct, sys, zlib

HEADER = struct.Struct(">4s4sIIIIii")
FILES = struct.Struct(">IIII")
VERSION = 0x01008000
CPUS = {"ppc": 18, "ppc64": 0x01000012}    # mach/machine.h: CPU_TYPE_POWERPC, CPU_ARCH_ABI64 with it
cpu_type = CPUS["ppc"]


def expand(data, size):
    """LZSS as libsa/mkext.c decompress_lzss: a ring of 4096 bytes set to blanks, matches of 3 to 18 bytes"""
    ring, r, out, pos, flags = bytearray(b" " * 4096), 4096 - 18, bytearray(), 0, 0
    while pos < len(data) and len(out) < size:
        flags >>= 1
        if not flags & 0x100:
            flags = data[pos] | 0xFF00
            pos += 1
            if pos >= len(data):
                break
        if flags & 1:
            piece = data[pos:pos + 1]
            pos += 1
            out += piece
            ring[r] = piece[0]
            r = (r + 1) & 4095
        else:
            if pos + 1 >= len(data):
                break
            i, j = data[pos], data[pos + 1]
            pos += 2
            i |= (j & 0xF0) << 4
            for k in range((j & 0x0F) + 3):
                c = ring[(i + k) & 4095]
                out.append(c)
                ring[r] = c
                r = (r + 1) & 4095
    if len(out) < size:
        sys.exit("mkext: a compressed file ends early")
    return bytes(out[:size])


def slice_of(data):
    """the file for cpu_type of a fat one (mach-o/fat.h: magic, count, then cputype, subtype, offset, size, align), or data"""
    if data[:4] == b"\xca\xfe\xba\xbe":
        for n in range(struct.unpack_from(">I", data, 4)[0]):
            cpu, _, offset, size = struct.unpack_from(">IIII", data, 8 + 20 * n)
            if cpu == cpu_type:
                return data[offset:offset + size]
    return data


def read_package(path):
    """[[identifier, plist dict, (plist bytes, compressed size, real size, time), the same of the binary or None]]"""
    with open(path, "rb") as f:
        data = f.read()
    data = slice_of(data)
    if len(data) < HEADER.size:
        sys.exit(f"mkext: {path}: too short")
    magic, signature, length, adler, version, count, cpu, sub = HEADER.unpack_from(data)
    if (magic, signature, version) != (b"MKXT", b"MOSX", VERSION) or length != len(data):
        sys.exit(f"mkext: {path}: not a driver package of version 1 of its own length")
    if zlib.adler32(data[16:]) != adler:
        sys.exit(f"mkext: {path}: its adler32 is wrong")
    entries = []
    for n in range(count):
        files = []
        for m in range(2):
            offset, packed, real, when = FILES.unpack_from(data, HEADER.size + (2 * n + m) * FILES.size)
            stored = packed or real
            if offset + stored > len(data):
                sys.exit(f"mkext: {path}: a file lies outside it")
            files.append((data[offset:offset + stored], packed, real, when) if real else None)
        text = expand(files[0][0], files[0][2]) if files[0][1] else files[0][0]
        info = plistlib.loads(text.rstrip(b"\0"))
        entries.append([info["CFBundleIdentifier"], info, files[0], files[1]])
    return entries, cpu, sub


def read_kext(path):
    contents = os.path.join(path, "Contents")
    if not os.path.isdir(contents):
        contents = path
    plist = os.path.join(contents, "Info.plist")
    with open(plist, "rb") as f:
        text = f.read()
    info = plistlib.loads(text)
    binary, name = None, info.get("CFBundleExecutable")
    if name:
        for folder in (os.path.join(contents, "MacOS"), contents):
            if os.path.isfile(os.path.join(folder, name)):
                with open(os.path.join(folder, name), "rb") as f:
                    code = slice_of(f.read())
                binary = (code, 0, len(code), int(os.path.getmtime(os.path.join(folder, name))))
                break
        else:
            sys.exit(f"mkext: {path}: no binary {name}")
    if not text.startswith(b"<?xml"):
        text = plistlib.dumps(info)
    text += b"\0"
    return [info["CFBundleIdentifier"], info, (text, 0, len(text), int(os.path.getmtime(plist))), binary]


def write_package(path, entries, cpu, sub):
    table, body, start = b"", b"", HEADER.size + 2 * FILES.size * len(entries)
    for entry in entries:
        for file in entry[2:4]:
            if file is None:
                table += FILES.pack(0, 0, 0, 0)
                continue
            table += FILES.pack(start + len(body), *file[1:])
            body += file[0] + b"\0" * (-len(file[0]) % 4)
    rest = struct.pack(">IIii", VERSION, len(entries), cpu, sub) + table + body
    with open(path, "wb") as f:
        f.write(struct.pack(">4s4sII", b"MKXT", b"MOSX", len(rest) + 16, zlib.adler32(rest)) + rest)


def main(args):
    global cpu_type
    if len(args) == 2 and args[0] == "--list":
        for identifier, info, _, binary in read_package(args[1])[0]:
            print(identifier, info.get("CFBundleVersion", "-"), binary[2] if binary else 0)
        return
    out = package = None
    kexts, without = [], []
    while args:
        a = args.pop(0)
        if a in ("-o", "--from") and args:
            if a == "-o":
                out = args.pop(0)
            else:
                package = args.pop(0)
        elif a == "--arch" and args and args[0] in CPUS:
            cpu_type = CPUS[args.pop(0)]
        elif a == "--without" and args:
            without.append(args.pop(0))
        elif a.startswith("-"):
            sys.exit(__doc__)
        else:
            kexts.append(a)
    if not out or not (package or kexts):
        sys.exit(__doc__)
    # CPU_SUBTYPE_POWERPC_ALL 0
    entries, cpu, sub = read_package(package) if package else ([], cpu_type, 0)
    if cpu != cpu_type:
        sys.exit(f"mkext: {package}: made for processor {cpu:#x}, not {cpu_type:#x}")
    for identifier in without:
        if not any(e[0] == identifier for e in entries):
            sys.exit(f"mkext: {package}: no {identifier} to leave out")
        entries = [e for e in entries if e[0] != identifier]
        print(f"mkext: without {identifier}")
    for path in kexts:
        new = read_kext(path)
        for i, entry in enumerate(entries):
            if entry[0] == new[0]:
                entries[i] = new
                break
        else:
            entries.append(new)
        print(f"mkext: {new[0]} {new[1].get('CFBundleVersion', '-')}")
    write_package(out, entries, cpu, sub)
    print(f"mkext: {out}: {len(entries)} extensions, {os.path.getsize(out)} bytes")


if __name__ == "__main__":
    main(sys.argv[1:])
