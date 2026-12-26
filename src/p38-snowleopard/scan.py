#!/usr/bin/env python3
"""P38: reads the packages of each Snow Leopard (and of Leopard 10.5.8) and keeps, for every file, what the comparison needs.

Usage: scan.py [--out DIR] [--jobs N] [SYSTEM ...]

SYSTEM: one of SYSTEMS below; without one, all of them. A package already read is not read again.
Writes DIR/<system>/<package>.jsonl.gz (DIR: work/p38/scan of the main checkout), one line per entry of the package's payload
  (for a volume, of the volume): p path, t type (f file, d folder, l link, o other), s size, and for a file that counts:
  h SHA-1 of the content      m Mach-O slices (below)      pl keys of an Info.plist or version.plist, with
    match, the names of devices and machines a kernel extension is for
  j launchd job's Label, Program and first argument         i a script's first line         lt a link's target
  prj the "PROJECT:name-version" marks in a Mach-O          kv the kernel's version line
Mach-O slice: a architecture (from the fat header and the slice's own, never from lipo), ft file type, id its own library
  name, v and cv its current and compatibility version, l the libraries it loads (re-exported ones again under r), x its
  exported names and u the names it takes from elsewhere, sh the slice's SHA-1, uu its UUID, ts the size of
  its code, tx and cs the SHA-1 of its code and of its strings, pl the keys of an
  Info.plist kept inside it, n the members of a static library.
Only headers, names and lists are kept, no code. Images are attached read-only, with a shadow file and a mount point in a temp
  folder (the osport volume refuses mount points), and detached at the end; nothing is written to them.
"""
import argparse
import gzip
import hashlib
import json
import multiprocessing
import os
import plistlib
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import time

MEDIA = "/Volumes/osport/resources/os/install/macosx"
DVD = "System/Installation/Packages"
SYSTEMS = {
    "10A96": (MEDIA + "/MacOSX-10.6-10A96/10.6_snowleopard_DP_10A96_clientdvd.iso", DVD),
    "10A190": (MEDIA + "/MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso", DVD),
    "10A432": (MEDIA + "/MacOSX-10.6-10A432/Mac_OS_X_Snow_Leopard_10.6_10a432.dmg", DVD),
    "10.6.8-combo": (MEDIA + "/MacOSX-10.6.8-Combo/MacOSXUpdCombo10.6.8.dmg", "."),
    "10.5.4": (MEDIA + "/MacOSX-10.5.4/691-6232-A,2Z,Mac OS X Leopard v10.5.4. Install DVD (DVD DL).toast", DVD),
    "10.5.8-combo": (MEDIA + "/MacOSX-10.5.8-Combo/MacOSXUpdCombo10.5.8.dmg", "."),
    "community-10.6.8-B1": (MEDIA + "/MacOSX-10.6.8-PPC-community-B1/10.6.8_PPC_B1.dmg", None),
}

CPU = {7: "i386", 0x01000007: "x86_64", 18: "ppc", 0x01000012: "ppc64", 12: "arm"}
SUB = {9: "750", 10: "7400", 11: "7450", 100: "970"}
FILETYPE = {1: "object", 2: "execute", 4: "core", 6: "dylib", 7: "dylinker", 8: "bundle", 9: "stub", 11: "kext"}
KEYS = ("CFBundleIdentifier", "CFBundleShortVersionString", "CFBundleVersion", "CFBundleExecutable", "CFBundlePackageType",
        "CFBundleGetInfoString", "LSMinimumSystemVersion", "LSRequiresNativeExecution", "LSArchitecturePriority",
        "OSBundleLibraries", "OSBundleRequired", "ProjectName", "SourceVersion", "BuildVersion", "ProductVersion", "ProductBuildVersion")
PROJECT = re.compile(rb"PROJECT:([A-Za-z0-9_+.\-]+-[0-9][0-9.~]*)")
KERNEL = re.compile(rb"Darwin Kernel Version [0-9][^\0\n]{10,200}")


def arch(cpu, sub):
    name = CPU.get(cpu, "cpu%d" % cpu)
    s = SUB.get(sub & 0xffffff)
    return name + s if name == "ppc" and s else name


def plist_keys(data):
    try:
        d = plistlib.loads(data)
    except Exception:
        try:                                     # some of Apple's hold stray bytes after the document or bad entities
            d = plistlib.loads(data[:data.rindex(b"</plist>") + 8])
        except Exception:
            return {"error": "unreadable"}
    if not isinstance(d, dict):
        return {}
    out, found = {k: d[k] for k in KEYS if k in d}, set()

    def names(value):
        for v in value.values() if isinstance(value, dict) else value if isinstance(value, list) else [value]:
            if isinstance(v, (dict, list)):
                names(v)
            elif isinstance(v, str):
                found.add(v)
    for personality in (d.get("IOKitPersonalities") or {}).values() if isinstance(d.get("IOKitPersonalities"), dict) else ():
        if isinstance(personality, dict):
            for k in ("IONameMatch", "IOPropertyMatch", "IOParentMatch", "IOResourceMatch", "IOPCIMatch", "IOPCIPrimaryMatch", "IOPCISecondaryMatch"):
                if k in personality:
                    names([personality[k]])
    if found:
        out["match"] = sorted(found)[:60]
    return out


def cstr(data, at):
    end = data.find(b"\0", at)
    return data[at:end].decode("utf-8", "replace")


def macho(data):
    """One thin Mach-O."""
    magic = data[:4]
    e = {b"\xfe\xed\xfa\xce": ">", b"\xfe\xed\xfa\xcf": ">", b"\xce\xfa\xed\xfe": "<", b"\xcf\xfa\xed\xfe": "<"}.get(magic)
    if e is None or len(data) < 28:
        return None
    wide = magic in (b"\xfe\xed\xfa\xcf", b"\xcf\xfa\xed\xfe")
    cpu, sub, ft, ncmds, size = struct.unpack_from(e + "5I", data, 4)
    if cpu not in CPU:
        return None
    out = {"a": arch(cpu, sub), "ft": FILETYPE.get(ft, str(ft)), "sh": hashlib.sha1(data).hexdigest()[:16]}
    at, sym = 32 if wide else 28, None
    for _ in range(ncmds):
        if at + 8 > len(data):
            break
        cmd, length = struct.unpack_from(e + "2I", data, at)
        if length < 8:
            break
        c = cmd & 0x7fffffff
        if c in (0xc, 0xd, 0x18, 0x1f, 0x20):    # load, id, weak, re-export, lazy load
            off, _, cur, comp = struct.unpack_from(e + "4I", data, at + 8)
            name = data[at + off:at + length].split(b"\0")[0].decode("utf-8", "replace")
            if c == 0xd:
                out["id"], out["v"], out["cv"] = name, dotted(cur), dotted(comp)
            else:
                out.setdefault("l", []).append(name)
                if c == 0x1f:
                    out.setdefault("r", []).append(name)
                if c == 0x18:
                    out.setdefault("w", []).append(name)
        elif c == 0x12:                          # sub-framework: re-exported by its umbrella
            out["umb"] = cstr(data, at + struct.unpack_from(e + "I", data, at + 8)[0])
        elif c == 0x1b:
            out["uu"] = data[at + 8:at + 24].hex()
        elif c == 0x2:
            sym = struct.unpack_from(e + "4I", data, at + 8)
        elif c in (0x1, 0x19):
            w = c == 0x19
            nsects = struct.unpack_from(e + "I", data, at + (64 if w else 48))[0]
            s = at + (72 if w else 56)
            for _ in range(nsects):
                name = data[s:s + 16].rstrip(b"\0")
                sz, fo = struct.unpack_from(e + ("QI" if w else "II"), data, s + (40 if w else 36))
                if name == b"__text" and "ts" not in out:
                    out["ts"], out["tx"] = sz, hashlib.sha1(data[fo:fo + sz]).hexdigest()[:12]
                elif name == b"__cstring" and "cs" not in out:
                    out["cs"] = hashlib.sha1(data[fo:fo + sz]).hexdigest()[:12]
                elif name == b"__info_plist":
                    k = plist_keys(data[fo:fo + sz].rstrip(b"\0"))
                    if k and "error" not in k:
                        out["pl"] = k
                s += 80 if w else 68
        at += length
    if sym:
        symoff, nsyms, stroff, strsize = sym
        x, u, step = set(), set(), 16 if wide else 12
        strings = data[stroff:stroff + strsize]
        for n in range(nsyms):
            p = symoff + n * step
            if p + step > len(data):
                break
            strx, typ = struct.unpack_from(e + "IB", data, p)
            if typ & 0xe0 or not typ & 1:        # debugger's entry, or local
                continue
            name = cstr(strings, strx)
            if typ & 0x0e == 0:
                u.add(name)
            elif not typ & 0x10:
                x.add(name)
        out["x"], out["u"] = sorted(x), sorted(u)
    return out


def dotted(v):
    return "%d.%d.%d" % (v >> 16, v >> 8 & 255, v & 255)


def archive(data):
    """A static library: the architecture of its members, their number."""
    at, n, found = 8, 0, None
    while at + 60 <= len(data):
        h = data[at:at + 60]
        try:
            size = int(h[48:58])
        except ValueError:
            break
        body, name = at + 60, h[:16].rstrip()
        skip = int(name[3:]) if name.startswith(b"#1/") else 0
        m = macho(data[body + skip:body + skip + min(size - skip, 4096)])
        if m:
            n += 1
            found = found or m["a"]
        at = body + size + (size & 1)
    return {"a": found or "?", "ft": "archive", "n": n} if n else None


def slices(data):
    if data[:8] == b"!<arch>\n":
        m = archive(data)
        return [m] if m else None
    if data[:4] == b"\xca\xfe\xba\xbe" and len(data) > 8:
        n = struct.unpack_from(">I", data, 4)[0]
        if not 0 < n < 19:                       # a Java class has its version here
            return None
        out = []
        for i in range(n):
            if 8 + i * 20 + 20 > len(data):
                return None
            cpu, sub, off, size, _ = struct.unpack_from(">5I", data, 8 + i * 20)
            if cpu not in CPU or off + size > len(data):
                return None
            part = data[off:off + size]
            m = archive(part) if part[:8] == b"!<arch>\n" else macho(part)
            m = m or {"ft": "?"}
            m["a"] = arch(cpu, sub)
            out.append(m)
        return out
    m = macho(data)
    return [m] if m else None


def describe(path, data):
    out, base = {}, path.rsplit("/", 1)[-1]
    out["h"] = hashlib.sha1(data).hexdigest()
    m = slices(data)
    if m:
        out["m"] = m
        prj = sorted({p.decode() for p in PROJECT.findall(data)})
        if prj:
            out["prj"] = prj
        if base.startswith("mach_kernel"):
            kv = sorted({k.decode("latin-1") for k in KERNEL.findall(data)})
            if kv:
                out["kv"] = kv
    elif base in ("Info.plist", "version.plist", "SystemVersion.plist", "Info-macos.plist"):
        out["pl"] = plist_keys(data)
    elif base.endswith(".plist") and re.search(r"/Launch(Daemons|Agents)/", path):
        try:
            d = plistlib.loads(data)
            out["j"] = [d.get("Label"), d.get("Program"), (d.get("ProgramArguments") or [None])[0], bool(d.get("Disabled"))]
        except Exception:
            out["j"] = None
    elif data[:2] == b"#!":
        out["i"] = data[:200].split(b"\n")[0].decode("latin-1")
    return out


def payload(stream):
    """The entries of an odc cpio archive: path, mode, inode, links, content."""
    while True:
        h = stream.read(76)
        if len(h) < 76 or h[:6] != b"070707":
            raise SystemExit("not an odc cpio entry: %r" % h[:20])
        f = [int(h[6 + sum((6, 6, 6, 6, 6, 6, 6, 11, 6, 11)[:i]):][:(6, 6, 6, 6, 6, 6, 6, 11, 6, 11)[i]], 8) for i in range(10)]
        name = stream.read(f[8])[:-1].decode("utf-8", "replace")
        if name == "TRAILER!!!":
            return
        yield name, f[2], (f[0], f[1]), f[5], f[9], stream


def entry(name, mode, size, data):
    path = "/" + name.lstrip("./").strip("/") if name not in (".", "./") else "/"
    if name.startswith("./."):
        path = "/" + name[2:].strip("/")
    kind = stat.S_IFMT(mode)
    if kind == stat.S_IFDIR:
        return {"p": path, "t": "d"}
    if kind == stat.S_IFLNK:
        return {"p": path, "t": "l", "s": size, "lt": data.decode("utf-8", "replace")}
    if kind == stat.S_IFREG:
        return {"p": path, "t": "f", "s": size, **describe(path, data)}
    return {"p": path, "t": "o"}


def write(out, lines):
    with gzip.open(out + ".part", "wt", compresslevel=4) as f:
        n = 0
        for line in lines:
            f.write(json.dumps(line, separators=(",", ":"), default=str) + "\n")
            n += 1
    os.rename(out + ".part", out)
    return n


def read_package(job):
    system, pkg, member, out, temp = job
    label = os.path.basename(out)[:-9]
    d = tempfile.mkdtemp(dir=temp)
    prefix = member + "/" if member else ""
    toc = subprocess.run(["xar", "-tf", pkg], capture_output=True, text=True).stdout.split("\n")
    if prefix + "Payload" not in toc:
        return "%s %s: no payload" % (system, label)
    subprocess.run(["xar", "-xf", pkg, "-C", d, prefix + "Payload", prefix + "Bom",
                    prefix + "PackageInfo"], check=True)
    where = re.search(r'install-location="([^"]*)"', open(os.path.join(d, prefix + "PackageInfo"), errors="replace").read())
    where = "" if where is None else where.group(1).rstrip("/")
    bom = subprocess.run(["lsbom", "-p", "fMsc", os.path.join(d, prefix + "Bom")], capture_output=True, check=True).stdout
    with gzip.open(out[:-9] + ".bom.gz", "wb", compresslevel=4) as f:
        f.write(bom)

    def lines():
        seen = {}
        p = subprocess.Popen(["gzip", "-dc", os.path.join(d, prefix + "Payload")], stdout=subprocess.PIPE, bufsize=1 << 20)
        for name, mode, ino, links, size, stream in payload(p.stdout):
            data = stream.read(size)
            e = entry(name, mode, size, data)
            e["p"] = where + e["p"]
            if e["t"] == "f" and links > 1:      # a hard link: the content stands with one of its names
                if size:
                    seen[ino] = e
                elif ino in seen:
                    e = {**seen[ino], "p": e["p"]}
                e["hl"] = "%o.%o" % ino
            yield e
        p.kill()
        p.wait()
    n = write(out, lines())
    subprocess.run(["rm", "-rf", d])
    return "%s %s: %d entries, %d in the package's own list" % (system, label, n, bom.count(b"\n"))


def read_volume(job):
    system, root, _, out, _ = job

    def lines():
        for top, dirs, files in os.walk(root):
            dirs.sort()
            for name in sorted(dirs + files):
                full = os.path.join(top, name)
                path = full[len(root):]
                st = os.lstat(full)
                if stat.S_ISLNK(st.st_mode):
                    yield {"p": path, "t": "l", "s": st.st_size, "lt": os.readlink(full)}
                elif stat.S_ISDIR(st.st_mode):
                    yield {"p": path, "t": "d"}
                elif stat.S_ISREG(st.st_mode):
                    try:
                        data = open(full, "rb").read()
                    except OSError as err:
                        yield {"p": path, "t": "f", "s": st.st_size, "error": str(err)}
                        continue
                    yield {"p": path, "t": "f", "s": len(data), **describe(path, data)}
    return "%s: %d entries" % (system, write(out, lines()))


def work(job):
    try:
        return (read_volume if job[2] is None else read_package)(job)
    except Exception as err:
        return "FAILED %s %s: %r" % (job[0], os.path.basename(job[3]), err)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default="/Volumes/osport/projects/106power/work/p38/scan")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("system", nargs="*")
    args = ap.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))     # so that the images are detached
    temp = tempfile.mkdtemp(prefix="p38-scan.")
    jobs, mounts, failed = [], [], 0
    try:
        for system in args.system or SYSTEMS:
            image, packages = SYSTEMS[system]
            mount = os.path.join(temp, "mnt-" + system)
            os.mkdir(mount)
            r = subprocess.run(["hdiutil", "attach", "-readonly", "-nobrowse", "-noverify", "-noautofsck", "-shadow",
                                os.path.join(temp, "shadow-" + system), "-mountpoint", mount, image], capture_output=True, text=True)
            if r.returncode:
                print("FAILED %s: %s" % (system, r.stderr.strip()))
                failed = 1
                continue
            mounts.append(mount)
            out = os.path.join(args.out, system)
            os.makedirs(out, exist_ok=True)
            if packages is None:
                found = [(mount, None, "volume")]
            else:
                found = []
                for name in sorted(os.listdir(os.path.join(mount, packages))):
                    if not name.endswith(".pkg"):
                        continue
                    pkg = os.path.join(mount, packages, name)
                    if packages == DVD:
                        found.append((pkg, "", name[:-4]))
                    else:
                        toc = subprocess.run(["xar", "-tf", pkg], capture_output=True, text=True).stdout.split("\n")
                        found += [(pkg, t[:-8], t[:-8].rsplit(".pkg", 1)[0]) for t in toc if t.endswith("/Payload")]
            for pkg, member, label in found:
                target = os.path.join(out, label + ".jsonl.gz")
                if not os.path.exists(target):
                    jobs.append((system, pkg, member, target, temp))
        with multiprocessing.Pool(args.jobs) as pool:
            for line in pool.imap_unordered(work, jobs):
                print(line, flush=True)
                failed |= line.startswith("FAILED")
    finally:
        for mount in mounts:
            for force in ([], [], ["-force"]):       # busy for a moment after the last reader
                if not os.path.ismount(mount):
                    break
                subprocess.run(["hdiutil", "detach", mount] + force, capture_output=True)
                time.sleep(2)
        if any(os.path.ismount(m) for m in mounts):   # never clear a folder an image is still mounted in
            print("still mounted under " + temp)
            failed = 1
        else:
            shutil.rmtree(temp, ignore_errors=True)
    return failed


if __name__ == "__main__":
    sys.exit(main())
