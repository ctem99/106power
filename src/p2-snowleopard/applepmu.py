#!/usr/bin/env python3
"""P2: ApplePMU.kext for each Apple 10.6 build, adapted from the binary 10.5.8 runs; Apple's lists have no source of it (D32).

Usage: applepmu.py [--media DIR] [-o DIR] [BUILD ...]
  --media DIR  the folder of `parts.py unpack`; without it the media are unpacked into a temp folder, removed at the end
  -o DIR       where BUILD/ApplePMU.kext is written (an older one is replaced); default out/ beside this file (git-ignored)
  BUILD        10A96 or 10A190 (D19); default both

Prints one line per change and the sha256 of each file written; the same media give the same bytes. Exits 0 when every kext
is written, 1 when a check fails (nothing is written for that build), 2 on a usage error.

How: 10.6 uses vtable slots that 10.5.8 keeps as pads (_RESERVED<Class><n>), so the pads' symbols are gone. For each symbol
`parts.py link` finds missing, the entry of the kext's symbol table is given the name of the method the build's kernel has in
that slot. The new names go to the end of the string table, the last thing in the file; the entries keep their index, which
the relocations use. Changed are therefore only: n_strx of those entries, strsize of LC_SYMTAB, and the bytes added at the
end. The old names stay in the string table, unused. Info.plist and version.plist stay as they are: both builds meet its
OSBundleLibraries. The code signature (_CodeSignature and the links to it) is left out, being the seal of the old binary.

Checked before a file is written, else it fails:
  - each missing symbol is a pad the 10.6 kernel fills, and its new name is defined by the kernel and not yet in the kext;
  - the build's 10.6 SDK (on its DVD) marks the slot used for 32-bit code and declares the method with those parameters;
  - each reference to the pad is the entry of a vtable, at the slot where the kernel has the method;
  - in every vtable of the kext, each entry 10.5.8's kernel has at the same slot of a class is the one the build's has;
  - `parts.py link` finds nothing missing for the result.
"""
import argparse
import bisect
import hashlib
import os
import re
import shutil
import struct
import sys
import tempfile

import parts
from parts import Failed

BINARY_SHA256 = "2c9512c471cee8a34142de06f33abb5f20de3d4404f62c61ee200873f04a1e60"    # 10.5.8 combo update, 2.5.6d2
SDK_PACKAGE = "Optional Installs.localized/Xcode Tools/Packages/MacOSX10.6.pkg"
SDK_HEADERS = "./SDKs/MacOSX10.6.sdk/System/Library/Frameworks/Kernel.framework/Versions/A/Headers/"
# The SDK's typedefs of the methods' parameters, for the kernel and 32-bit code: libkern/OSTypes.h line 51,
# device/device_types.h line 92, mach/port.h lines 138 and 145 (both builds the same).
TYPES = {"UInt32": "unsigned long", "io_user_reference_t": "unsigned long long", "mach_port_t": "ipc_port*"}
KEPT = ["Contents/Info.plist", "Contents/version.plist"]
BINARY = "Contents/MacOS/ApplePMU"
LC_SEGMENT, LC_SYMTAB = 1, 2


# ---- the Mach-O ----------------------------------------------------------------------------------------------------------

class Binary:
    """A thin ppc MH_OBJECT whose string table ends the file: sections, symbols by index, external relocations."""

    def __init__(self, m):
        self.m, self.sections = m, []
        if m[:4] != b"\xfe\xed\xfa\xce" or struct.unpack(">3I", m[4:16])[::2] != (parts.CPU_PPC, 1):
            raise Failed("not a thin ppc object file")
        self.symtab, offset = None, 28
        for _ in range(struct.unpack(">I", m[16:20])[0]):
            cmd, size = struct.unpack(">II", m[offset:offset + 8])
            if cmd == LC_SEGMENT:
                for n in range(struct.unpack(">I", m[offset + 48:offset + 52])[0]):
                    s = offset + 56 + 68 * n
                    name = m[s:s + 16].rstrip(b"\0").decode()
                    addr, length, _, _, reloff, nreloc = struct.unpack(">6I", m[s + 32:s + 56])
                    self.sections.append((name, addr, length, reloff, nreloc))
            elif cmd == LC_SYMTAB:
                self.symtab = offset
            elif cmd not in (5, 0x1B):      # LC_UNIXTHREAD, LC_UUID: neither points into the file
                raise Failed("load command 0x%x is not expected" % cmd)
            offset += size
        self.symoff, self.nsyms, self.stroff, self.strsize = struct.unpack(">4I", m[self.symtab + 8:self.symtab + 24])
        if self.stroff + self.strsize != len(m):
            raise Failed("the string table does not end the file")
        self.names, self.vtables = [], []
        for i in range(self.nsyms):
            strx, typ, _, _, value = struct.unpack(">IBBhI", m[self.symoff + 12 * i:self.symoff + 12 * i + 12])
            start = self.stroff + strx
            self.names.append(m[start:m.index(b"\0", start)].decode("latin-1"))
            if self.names[i].startswith("__ZTV") and typ & 0x0E:
                self.vtables.append((value, self.names[i]))
        self.vtables.sort()

    def references(self):
        """(section, address, symbol index) of each relocation against a symbol; scattered ones have none."""
        for name, addr, _, reloff, nreloc in self.sections:
            for n in range(nreloc):
                where, info = struct.unpack(">II", self.m[reloff + 8 * n:reloff + 8 * n + 8])
                if not where & 0x80000000 and info & 0x10:
                    yield name, addr + where, info >> 8

    def slots(self):
        """{address: (vtable, slot, name)} of the entries of the vtables that name a symbol."""
        out, starts = {}, [a for a, _ in self.vtables]
        end = {a: a + n for _, a, n, _, _ in self.sections}
        for section, address, symbol in self.references():
            n = bisect.bisect_right(starts, address) - 1
            home = [a for a in end if a <= address < end[a]]
            if section != "__const" or n < 0 or starts[n] < home[0]:
                continue
            slot, odd = divmod(address - starts[n] - 8, 4)
            if slot >= 0 and not odd:
                out[address] = (self.vtables[n][1], slot, self.names[symbol])
        return out

    def renamed(self, names):
        """The file with symbols renamed, {index: new name}, and what was changed, as text."""
        m, strings, changes = bytearray(self.m), bytearray(), []
        for i, name in sorted(names.items()):
            at, strx = self.symoff + 12 * i, self.strsize + len(strings)
            changes.append("file offset 0x%x: n_strx of symbol %d %d -> %d (%s -> %s)"
                           % (at, i, struct.unpack(">I", m[at:at + 4])[0], strx, self.names[i], name))
            m[at:at + 4] = struct.pack(">I", strx)
            strings += name.encode("latin-1") + b"\0"
        strings += b"\0" * (-(self.strsize + len(strings)) % 4)
        size = self.strsize + len(strings)
        changes.append("file offset 0x%x: strsize of LC_SYMTAB %d -> %d" % (self.symtab + 20, self.strsize, size))
        changes.append("file offset 0x%x: %d bytes of new names added at the end" % (len(m), len(strings)))
        m[self.symtab + 20:self.symtab + 24] = struct.pack(">I", size)
        return bytes(m + strings), changes


# ---- the 10.6 SDK --------------------------------------------------------------------------------------------------------

def headers(build, names, tmp):
    """{class: text of Headers/IOKit/<class>.h} from the MacOSX10.6.pkg of the build's DVD."""
    mount, out = os.path.join(tmp, "mnt-" + build), os.path.join(tmp, "sdk-" + build)
    os.mkdir(mount)
    os.mkdir(out)
    image = parts.IMAGES[build][0]
    parts.run(["hdiutil", "attach", "-readonly", "-nobrowse", "-noverify", "-noautofsck", "-shadow",
               os.path.join(tmp, "shadow-" + build), "-mountpoint", mount, image], "attach " + image)
    try:
        parts.run(["xar", "-xf", os.path.join(mount, SDK_PACKAGE), "-C", out, "Payload"], "xar " + SDK_PACKAGE)
    finally:
        parts.run(["hdiutil", "detach", mount], "detach " + mount)
    paths = {n: SDK_HEADERS + "IOKit/%s.h" % n for n in names}
    parts.run(["bsdtar", "-xf", os.path.join(out, "Payload"), "-C", out] + [a for p in paths.values() for a in ("--include", p)],
              "bsdtar -x " + SDK_PACKAGE)
    text = {n: parts.read(os.path.join(out, p)).decode("latin-1") for n, p in paths.items()}
    shutil.rmtree(out)
    return text


def for_32bit(text):
    """The lines a 32-bit compile sees, as far as __LP64__ decides them."""
    out, stack = [], []
    for line in text.split("\n"):
        m = re.match(r"\s*#\s*(if|ifdef|ifndef|else|elif|endif)\b\s*(.*)", line)
        if m and m[1].startswith("if"):
            lp64 = re.match(r"(!?)\s*(?:defined\s*\(?\s*)?__LP64__\b", m[2])
            stack.append(None if not lp64 else (bool(lp64[1]) != (m[1] == "ifndef")))
        elif m and m[1] == "endif":
            stack.pop()
        elif m and stack[-1] is not None:
            stack[-1] = not stack[-1]
        elif False not in stack:
            out.append(line)
    return "\n".join(out)


def parameter(text):
    """A parameter of a declaration as c++filt writes its type."""
    m = re.match(r"^(const\s+)?(\w+)\s*(\**)\s*(\w+)?$", text.split("=")[0].strip())
    if not m:
        return text
    return TYPES.get(m[2], m[2]) + (" const" if m[1] else "") + m[3]


def check_header(text, cls, slot, method, build):
    """That the SDK's class uses the slot in 32-bit code and declares the method; the line of the result."""
    body = re.search(r"^class %s\s*:.*?^\};" % cls, for_32bit(text), re.S | re.M)
    if not body:
        raise Failed("%s: no class %s in the SDK's %s.h" % (build, cls, cls))
    if not re.search(r"OSMetaClassDeclareReservedUsed\(\s*%s,\s*%d\s*\)" % (cls, slot), body[0]):
        raise Failed("%s: the SDK's %s.h does not mark slot %d used" % (build, cls, slot))
    full = parts.run(["c++filt", method], "c++filt").decode().strip()
    m = re.match(r"^%s::(\w+)\((.*)\)$" % cls, full)
    if not m:
        raise Failed("%s: %s (%s) is no method of %s" % (build, method, full, cls))
    declared = [", ".join(parameter(p) for p in d.split(","))
                for d in re.findall(r"virtual\s[\w\s*]*?\b%s\s*\(([^)]*)\)\s*;" % m[1], body[0])]
    if m[2] not in declared:
        raise Failed("%s: the SDK's %s.h declares %s(%s), not %s" % (build, cls, m[1], "), (".join(declared), full))
    return "the SDK's %s.h: OSMetaClassDeclareReservedUsed(%s, %d), virtual %s(%s)" % (cls, cls, slot, m[1], m[2])


# ---- the kext ------------------------------------------------------------------------------------------------------------

def owner(symbol):
    """The class of a mangled method name; None for anything else."""
    m = re.match(r"^__ZNK?(\d+)", symbol)
    return symbol[m.end():m.end() + int(m[1])] if m else None


def check_vtables(old, new, base, system):
    """That each vtable entry the kext inherits from a kernel class of 10.5.8 (the same name at the same slot of the class's
    vtable) is, with the new names, what the build's class has there; how many entries were compared."""
    before, after, compared = old.slots(), new.slots(), set()
    for cls in sorted({owner(name) for _, _, name in before.values()} - {None}):
        was, now = base.kernel.vtable(cls), system.kernel.vtable(cls)
        for address, (vtable, slot, name) in before.items():
            if slot < len(was) and name in was[slot]:
                name = after[address][2]
                if slot >= len(now) or name not in now[slot]:
                    raise Failed("%s: slot %d of %s holds %s, the kernel's %s has %s"
                                 % (system.name, slot, vtable, name, cls, now[slot] if slot < len(now) else "none"))
                compared.add(address)
    return len(compared)


def adapt(media, build, target, tmp):
    """Writes the build's kext to target; what was done, as lines."""
    kext, base, system = media["10.5.8"].kext("ApplePMU"), media["10.5.8"], media[build]
    data = parts.read(kext.executable())
    if hashlib.sha256(data).hexdigest() != BINARY_SHA256:
        raise Failed("%s is not the binary of the 10.5.8 combo update" % kext.executable())
    binary = Binary(data)
    said, methods, pads = [], {}, {}
    for f in parts.link(media, kext, build):
        if f[0] != "undefined" or not f[2]:
            raise Failed("%s: not a pad slot in use: %s" % (build, parts.finding(f)))
        if f[2] not in system.kernel.defined or f[2] in binary.names or binary.names.count(f[1]) != 1:
            raise Failed("%s: %s cannot take the place of %s" % (build, f[2], f[1]))
        methods[f[1]] = f[2]
        pads[f[1]] = parts.PAD.match(f[1])
    if not methods:
        raise Failed("%s: nothing is missing" % build)
    text = headers(build, sorted({m[2] for m in pads.values()}), tmp)
    slots = binary.slots()
    for pad, method in sorted(methods.items()):
        cls = pads[pad][2]
        said.append("symbol %s -> %s" % (pad, method))
        said.append("  " + check_header(text[cls], cls, int(pads[pad][4]), method, build))
        kernel, where = system.kernel.vtable(cls), []
        for section, address, symbol in binary.references():
            if binary.names[symbol] != pad:
                continue
            vtable, slot, _ = slots.get(address, (None, None, None))
            if vtable is None or slot >= len(kernel) or method not in kernel[slot]:
                raise Failed("%s: %s is used at %s 0x%x, not in the kernel's slot" % (build, pad, section, address))
            where.append("%s[%d]" % (vtable, slot))
        said.append("  used by: " + ", ".join(where))
    out, changes = binary.renamed({binary.names.index(p): n for p, n in methods.items()})
    said.append("vtable entries inherited from the kernel's classes: %d, each as the build's kernel has it"
                % check_vtables(binary, Binary(out), base, system))
    said += changes

    work = os.path.join(tmp, build + ".kext")
    os.makedirs(os.path.dirname(os.path.join(work, BINARY)))
    files = {f: parts.read(os.path.join(kext.path, f)) for f in KEPT}
    files[BINARY] = out
    for name, content in files.items():
        with open(os.path.join(work, name), "wb") as f:
            f.write(content)
        os.chmod(os.path.join(work, name), 0o644)
    findings = parts.link(media, parts.Kext(work, "ApplePMU.kext"), build)
    if findings:
        raise Failed("%s: the result still misses: %s" % (build, "; ".join(parts.finding(f) for f in findings)))
    said.append("left as they are: " + ", ".join(KEPT))
    dropped = sorted({os.path.relpath(os.path.join(d, n), kext.path) for d, _, names in os.walk(kext.path) for n in names}
                     - set(files))
    if any("Code" not in d for d in dropped):
        raise Failed("a file that is no signature would be left out: %s" % ", ".join(dropped))
    said.append("left out (the old binary's signature): " + ", ".join(dropped))
    if os.path.isdir(target):
        shutil.rmtree(target)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    shutil.move(work, target)
    said += ["sha256 %s  %s" % (hashlib.sha256(files[n]).hexdigest(), n) for n in sorted(files)]
    return said


# ---- the command ---------------------------------------------------------------------------------------------------------

def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("--media")
    a.add_argument("-o", dest="out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "out"))
    a.add_argument("builds", nargs="*", metavar="BUILD")
    args = a.parse_args()
    if set(args.builds) - set(parts.BUILDS):
        a.error("BUILD is one of " + ", ".join(parts.BUILDS))
    status, tmp = 0, tempfile.mkdtemp(prefix="p2-applepmu.")
    try:
        folder = args.media
        if folder is None:
            folder = os.path.join(tmp, "media")
            parts.unpack(folder)
        media = parts.Media(folder)
        for build in args.builds or parts.BUILDS:
            target = os.path.join(args.out, build, "ApplePMU.kext")
            try:
                said = adapt(media, build, target, tmp)
            except (Failed, OSError, struct.error, KeyError) as e:
                print("applepmu.py: %s: %s" % (type(e).__name__, e), file=sys.stderr)
                status = 1
                continue
            print("%s: ApplePMU.kext 2.5.6d2 of 10.5.8 -> %s" % (build, os.path.join(build, "ApplePMU.kext")))
            print("".join("  %s\n" % line for line in said), end="")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (Failed, OSError) as e:
        print("applepmu.py: %s: %s" % (type(e).__name__, e), file=sys.stderr)
        sys.exit(1)
