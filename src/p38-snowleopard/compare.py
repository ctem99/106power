#!/usr/bin/env python3
"""P38: the parts of Mac OS X 10.6.8 beside Apple's PowerPC builds 10A190 and 10A96, and the way to each part.

Usage: compare.py [--scan DIR] [-o FILE]     reads what scan.py kept and writes the table (parts.tsv)

The goal is the released Mac OS X 10.6.8: the 10.6 DVD (10A432) with the files of Apple's 10.6.8 combo update over it; which of the two
a part comes from stands in the column "from". Leopard 10.5.8 is the 10.5.4 DVD with its combo update over it. The community's 10.6.8
for PowerPC (B1) is there only to show whose PowerPC code it took for each part.

One line per part: every Mach-O file (a bundle's own binary stands under the bundle's name), every bundle without code, every script
that is run, every setting (launchd jobs, /private/etc, the sandbox's profiles, the system's version) and the loaders.
Columns: order, group, machine, kind, part, package, 10.6.8, 10.6.8 slices, from, 10A190, 10A190 slices, 10A96, 10A96 slices, 10.5.8,
  10.5.8 slices, state (of 10A190 against 10.6.8), 10A96 state, community B1, wanting (what separates 10A190 from 10.6.8; for a library
  the names 10.6.8 exports and 10A190 has not, the first three named), way (32-bit PowerPC), way 64 (ppc64), source, note.
group: base (command line and libraries), framework (with plug-ins and services), kernel, application, setting, printer.
machine: both, G5 (Power Mac G5 only), POWER8 (IBM's machine only), older Macs (G3, G4 and QEMU's mac99), Intel (no use on either).
States: same (the same file, code or version), alike (no version to tell; the i386 halves have the same strings and imports),
  newer, older, differs (no version to tell, and not alike), no ppc, missing, dropped (10.6.8 has it no more), PowerPC only (in
  10.5.8 or 10A96 for PowerPC Macs, in no 10.6.8), own (this repository's, for hardware 10.6.8 does not know).
way 64: ppc64 is wanted wherever 10.6.8 has an x86_64 slice, and for every kernel extension, since the kernel is 64-bit; "-" elsewhere.
Ways: see WAYS.
community B1: 10.6.8, 10A190, 10A96, 10.5.8 (the same PowerPC slice), the same with ", edited" (same code or UUID, other bytes), "own,
  source published" (a slice of no Apple system here, of a project whose source Apple published: probably built from it), "own,
  unknown", no ppc, absent.
order: group number and level: a part's level is one above that of the libraries it loads, so that what others rest on comes first.
"""
import argparse
import collections
import csv
import glob
import gzip
import json
import os
import re
import subprocess
import sys
import tarfile

SRC = "/Volumes/osport/resources/os/src/macosx"
DARWIN10 = SRC + "/apple.powerpc.darwin10"
ROOTS = SRC + "/PowerDarwin-roots"
PLATFORM = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../p2-snowleopard/parts.tsv")
WORK = "/Volumes/osport/projects/106power/work/p38"
LAYERS = {"release": ("10A432", "10.6.8-combo"), "10A190": ("10A190",), "10A96": ("10A96",),
          "10.5.8": ("10.5.4", "10.5.8-combo"), "community": ("community-10.6.8-B1",)}
FROM = {"10A432": "10.6 DVD", "10.6.8-combo": "10.6.8 update"}
WAYS = {
    "keep": "10A190's own part serves as it is",
    "release": "the released system's own ppc slice (Apple left PowerPC code in 10.6 for Rosetta)",
    "source": "built from Apple's published source, tag in the column source",
    "10A96": "10A96's part",
    "own": "10A190's part, older than the release's, no source and no released ppc slice: kept, and mended where it fails",
    "10.5.8": "10.5.8's part as the reference: adapted to 10.6, not copied unchanged",
    "copy": "no processor code: the released file itself",
    "anew": "written anew from the interface, or the released Intel program through the translation engine",
    "none": "cannot be made or has no use here: reason in the column note",
    "own part": "made in this repository for a machine 10.6.8 does not know",
    "made": "for the 64-bit kernel: this repository's own ppc64 build, src/p17-kexts and src/p20-xnu",
    "mac": "not in the released system: PowerPC Macs' own hardware, needed only where the system runs on such a Mac or on QEMU's mac99",
    "drop": "not in the released system: left out, unless a part kept needs it",
}
SYSTEM_PLACES = r"/usr/standalone/|/System/Library/CoreServices/(BootX|boot\.efi)$"
GROUPS = {"base": 1, "framework": 2, "kernel": 3, "application": 4, "setting": 5, "printer": 6}
BUNDLE = re.compile(r"[^/]+\.(framework|kext|app|bundle|plugin|prefPane|component|saver|slideSaver|menu|service|action|definition|wdgt|widgetplugin|"
                    r"qlgenerator|mdimporter|driver|qtx|quicktime|ddp|spreporter|brailledriver|brailletable|fs|ppp|dumodule|daplug|csutil|vpn|"
                    r"crplugin|ibplugin|SpeechSynthesizer|SpeechVoice|SpeechRecognizer|wikipediadictionary|dictionary|monitorPanel|"
                    r"colorPicker|qtz|tokend|loginPlugin|bridgesupport|osax|dsplug|webplugin|audiocomp|acfgcomponent|help|"
                    r"DiscRecordingEngine|DiscRecordingPlugin|mailbundle|workflow|hal|authplugin|pkg|xplugin|catalyst|"
                    r"[a-z]+[pP]lug[iI]n)")


def innermost(path):
    """The innermost bundle a path lies in, and the rest of the path."""
    parts = path.split("/")
    for n in range(len(parts) - 2, 0, -1):
        if BUNDLE.fullmatch(parts[n]):
            return "/".join(parts[:n + 1]), "/".join(parts[n + 1:])
    return None, path


def arches(e):
    seen = []
    for s in e.get("m", ()):
        if s["a"] not in seen:
            seen.append(s["a"])
    key = {"x86_64": 0, "i386": 1, "ppc64": 4}
    return sorted(seen, key=lambda a: (key.get(a, 3 if a.startswith("ppc") and not a.startswith("ppc64") else 5), a))


def slice_of(e, *names):
    for name in names:
        for s in e.get("m", ()):
            if s["a"] == name or name == "ppc" and s["a"].startswith("ppc") and not s["a"].startswith("ppc64") \
                    or name == "ppc64" and s["a"].startswith("ppc64"):
                return s
    return None


class System:
    """One system: its files, laid over one another in the order the media are installed."""

    def __init__(self, scan, name):
        self.name, self.files, self.count = name, {}, collections.Counter()
        self.packages = collections.defaultdict(collections.Counter)
        for medium in LAYERS[name]:
            for f in sorted(glob.glob(os.path.join(scan, medium, "*.jsonl.gz"))):
                package = os.path.basename(f)[:-9]
                for line in gzip.open(f, "rt"):
                    self.count[medium] += 1
                    e = json.loads(line)
                    self.packages[medium, package][e["t"]] += 1
                    if e["t"] == "f":
                        if "m" in e:
                            self.packages[medium, package]["m"] += 1
                        e["medium"], e["pkg"] = medium, package
                        self.files[e["p"]] = e
        self.parts = {}
        self.bundles()

    def bundles(self):
        info = collections.defaultdict(dict)      # a bundle's folder and version folder: its Info.plist and version.plist
        for p, e in self.files.items():
            if "pl" not in e:
                continue
            b, rest = innermost(p)
            if b is None:
                continue
            m = re.match(r"(?:Versions/([^/]+)/)?(?:Contents/|Resources/|Support Files/)?(Info|version|Info-macos)\.plist$", rest)
            if m:
                kind = "version" if m.group(2) == "version" else "info"
                info[b, m.group(1)].setdefault(kind, e["pl"])
                if kind == "info":
                    info[b, m.group(1)].setdefault("at", p)
        main = {}
        for p, e in self.files.items():
            if "m" not in e:
                continue
            b, rest = innermost(p)
            name = p
            if b:
                m = re.match(r"Versions/([^/]+)/([^/]+)$", rest)
                stem = b.rsplit("/", 1)[-1].rsplit(".", 1)[0]
                if b.endswith(".framework") and m and m.group(2) == stem:
                    name = b if re.fullmatch(r"[A-Z]", m.group(1)) else "%s/Versions/%s" % (b, m.group(1))
                    if name in main and re.fullmatch(r"[A-Z]", m.group(1)):
                        name = "%s/Versions/%s" % (b, m.group(1))
                    i = info.get((b, m.group(1)), {})
                else:
                    i = info.get((b, None), {})
                    exe = i.get("info", {}).get("CFBundleExecutable")
                    if not b.endswith(".framework") and (rest in ("Contents/MacOS/%s" % exe, str(exe), "Contents/MacOS/" + stem, stem)
                                                         or b.endswith(".kext") and re.match(r"(Contents/MacOS/)?[^/]+$", rest)):
                        name = b if b not in main else p
                    else:
                        i = {}
                if name != p:
                    main[name] = p
                    e = dict(e, info=i.get("info", {}), ver=i.get("version", {}), bundle=b)
            self.parts[name] = e
        self.main = main
        for (b, version), i in sorted(info.items(), key=str):      # bundles without code
            if "info" in i and version in (None, "A") and b not in self.parts:
                at = self.files[i["at"]]
                self.parts[b] = {"p": b, "t": "b", "info": i["info"], "ver": i.get("version", {}), "bundle": b, "h": None,
                                 "pkg": at["pkg"], "medium": at["medium"]}
        for p, e in self.files.items():
            if p in self.parts or "m" in e:
                continue
            if "j" in e or re.match(r"/private/etc/|/usr/share/sandbox/|/System/Library/Sandbox/|/System/Library/CoreServices/"
                                    r"(SystemVersion|ServerVersion)\.plist$", p):
                self.parts[p] = dict(e, setting=True)
            elif re.match(SYSTEM_PLACES, p) and not p.endswith((".lproj", ".strings", ".rtf")):
                self.parts[p] = dict(e, loader=True)
            elif "i" in e and re.match(r"/(usr/(s?bin|libexec|X11/bin)|s?bin|System/Library/(CoreServices|StartupItems))/", p):
                self.parts[p] = e


def numbers(text):
    return tuple(int(x) for x in re.findall(r"\d+", str(text))[:6])


def tag_of(ver):
    """ProjectName and SourceVersion of a version.plist as a source tag: 5500000 is 550, 4761400 is 476.14."""
    name, v = ver.get("ProjectName"), str(ver.get("SourceVersion", ""))
    if not name or not v.isdigit() or len(v) < 5:
        return None
    n = [int(v[:-4]), int(v[-4:-2]), int(v[-2:])]
    while len(n) > 1 and n[-1] == 0:
        n.pop()
    return name, ".".join(map(str, n))


def version(e):
    """What a part says of itself: (text shown, numbers compared, source project, its version)."""
    if e is None:
        return "", None, None, None
    info = e.get("info") or next((s["pl"] for s in e.get("m", ()) if "pl" in s), {})
    short, full = str(info.get("CFBundleShortVersionString", "")), str(info.get("CFBundleVersion", ""))
    tag = tag_of(e.get("ver") or {})
    if not tag and e.get("prj"):
        base = e["p"].rsplit("/", 1)[-1].lower()
        p = [x for x in e["prj"] if x.rsplit("-", 1)[0].lower() == base] or e["prj"]
        tag = tuple(p[0].rsplit("-", 1)) if len(p) == 1 else None      # a library made of several projects names them all
    lib = next((s["v"] for s in e.get("m", ()) if "v" in s), None)
    if e.get("kv"):
        k = re.search(r"Version ([\d.]+\w*).*?(xnu-[\d.]+)", e["kv"][-1])
        return "%s (%s)" % k.groups(), numbers(k.group(2)), "xnu", k.group(2)[4:]
    if full or short:
        text = short if short == full or not full else "%s (%s)" % (short, full) if short else full
        return text, numbers(full or short) or None, tag and tag[0], tag and tag[1]
    if lib and lib != "0.0.0":
        return lib, numbers(lib), tag and tag[0], tag and tag[1]
    if tag:
        return "", None, tag[0], tag[1]
    return "", None, None, None


def exported(s):
    """A slice's exported names, Objective-C classes written the same way in both runtimes."""
    out = set()
    for x in s.get("x", ()):
        if x.startswith(".objc_class_name_"):
            out.add("class " + x[17:])
        elif x.startswith("_OBJC_CLASS_$_"):
            out.add("class " + x[14:])
        elif not x.startswith(("_OBJC_", ".objc_", "dyld_stub_", "__mh_", "_NXArg", "___progname", "_catch_exception_raise")) \
                and "$LDBL" not in x and "$fp$" not in x and "$ld$" not in x:
            out.add(x)
    return out


def compare(a, r):
    """The state of part a (of a build) against r (of the release)."""
    if a is None:
        return "missing"
    if r is None:
        return "dropped"
    if a.get("h") and a["h"] == r.get("h"):
        return "same"
    if "m" in r and "m" not in a:
        return "missing"
    if "m" not in r:
        va, vr = version(a), version(r)
        if r["t"] == "b" and va[1] and vr[1]:
            return "same" if va[1] == vr[1] else "newer" if va[1] > vr[1] else "older"
        return "differs"
    if not slice_of(a, "ppc"):
        return "no ppc"
    for name in ("i386", "ppc", "x86_64"):
        x, y = slice_of(a, name), slice_of(r, name)
        if x and y and x.get("tx") == y.get("tx") and x.get("cs") == y.get("cs") and x.get("ts"):
            return "same"
    va, vr = version(a), version(r)
    if va[2] and vr[2] and va[2].lower() == vr[2].lower() and numbers(va[3]) != numbers(vr[3]):
        return "newer" if numbers(va[3]) > numbers(vr[3]) else "older"
    if va[1] and vr[1] and va[1] != vr[1]:
        return "newer" if va[1] > vr[1] else "older"
    x, y = slice_of(a, "i386"), slice_of(r, "i386")
    if x and y and x.get("cs") == y.get("cs") and x.get("u") == y.get("u"):
        return "alike" if not (va[1] and vr[1]) else "same"
    if x and y and y["ft"] in ("dylib", "bundle") and exported(y) - exported(x):
        return "older"                           # the version alone does not tell: the release's has names this one has not
    if va[1] and vr[1] or va[2] and vr[2] and va[2].lower() == vr[2].lower():
        return "same"
    return "differs"


def kind_of(name, e):
    if name.startswith("/mach_kernel"):
        return "kernel"
    ext = name.rsplit("/", 1)[-1].rsplit(".", 1)[-1] if "bundle" in e else ""
    if e.get("loader") or re.match(SYSTEM_PLACES, name) and "m" in e:
        return "loader"
    if e.get("setting"):
        return "launchd job" if "j" in e else "setting"
    if "m" not in e and "bundle" not in e:
        return "script"
    if ext in ("kext", "framework"):
        return {"kext": "kernel extension", "framework": "framework"}[ext]
    if re.search(r"\.framework/Versions/[^/]+$", name) and "bundle" in e:
        return "framework"
    if ext == "app":
        return "application"
    if "bundle" in e:
        return "plug-in"
    ft = e["m"][0]["ft"]
    return {"execute": "program", "dylib": "library", "stub": "library", "dylinker": "library", "bundle": "module",
            "archive": "static library", "object": "object", "kext": "kernel extension"}.get(ft, "other")


def group_of(name, kind):
    if re.match(r"/(Library/Printers|System/Library/Printers|Library/Image Capture|Library/Caches)|/usr/libexec/cups/", name):
        return "printer"
    if kind in ("kernel", "kernel extension", "loader") or ".kext/" in name or name.startswith(("/System/Library/Extensions/", "/usr/standalone")):
        return "kernel"
    if kind in ("launchd job", "setting"):
        return "setting"
    if re.match(r"/(Applications|Library/Widgets|Library/Screen|System/Library/(PreferencePanes|Screen Savers|Automator|Services)|Developer)", name) \
            or re.match(r"/System/Library/CoreServices/.*\.(app|menu)(/|$)", name) or name.startswith("/Library/Application Support"):
        return "application"
    if re.match(r"/(usr|bin|sbin|System/Library/(Perl|Filesystems|StartupItems|SystemConfiguration|Tcl|OpenSSL|KerberosPlugins)|Library/(Perl|Python|Ruby|Tcl))/", name) \
            or re.match(r"/System/Library/(Frameworks/(Python|Ruby|Tcl|Tk)|DirectoryServices|Security|LocationBundles)", name):
        return "base"
    return "framework"


# what drives or serves only parts of an Intel Mac, by the name of the part
INTEL = re.compile(r"ACPI|AppleAPIC|SMBIOS|AppleEFI|AppleHPET|AppleLPC|AppleSMC|SMCMotion|AppleIntel|Intel82574|Intel8254X|AppleUpstream|AppleMCCS|"
                   r"Boot ?Camp|AppleHDA|AppleMCE|AppleTyMCE|AppleGraphicsPower|AppleGraphicsControl|AppleBacklightExpert|AppleMikey|AppleSMBus|IOSMBus|NVSMU|"
                   r"AppleMCP|nvenet|Thunderbolt|AppleSDXC|SDCard|AppleMobile|AppleMultitouchDriver|TrackpadHandwriting|"
                   r"ApplePlatformEnabler|Dont Steal Mac OS X|WWAN|Rosetta|/oah/|PCIELane|cvmsComp_|ExpansionSlot|Expansion Slot")
# closed drivers of cards, by whose maker or for which card
CARDS = [(re.compile(r"/(ATI\w*|ATY\w*|GeForce\w*|NVDA\w*|AMD\w*)\.kext"), "closed driver of an Intel Mac's graphics card; the driver in src/p4-r7430 takes its place"),
         (re.compile(r"/(ATTO\w*|Accusys\w*|HighPoint\w*|CalDigit\w*|Promise\w*|ArcMSR|ACard\w*|JMicron\w*|mcxalr|SoftRAID|AppleRAIDCard)\.kext"),
          "closed driver of a storage card's maker"),
         (re.compile(r"/(AirPort\w*|AppleAirPort\w*)\.kext"), "closed driver of a wireless card")]
# kernel extensions this repository builds for the 64-bit PowerPC kernel
MADE = set("""AppleUSBHub AppleUSBOHCI autofs BootCache cd9660 cddafs IOCDStorageFamily IODVDStorageFamily IOGraphicsFamily IOHIDFamily IONDRVSupport
IONetworkingFamily IOPCIFamily IOSCSIArchitectureModelFamily IOSCSIBlockCommandsDevice IOSCSIMultimediaCommandsDevice
IOSCSIReducedBlockCommandsDevice SCSITaskUserClient IOStorageFamily IOUSBCompositeDriver IOUSBFamily IOUSBHIDDriver IOUSBUserClient msdosfs ntfs
smbfs webdav_fs System BSDKernel IOKit Libkern Mach Private Unsupported IOHDIXController""".split())


def source_maps():
    """Apple's source of 10.6 to 10.6.8 (project: tag), the newest first, and the project that makes each path of 10.5.8."""
    tags = {}
    for name in ["10.6"] + ["10.6.%d" % n for n in range(1, 9)]:
        for p in json.load(open("%s/source-releases/%s.json" % (DARWIN10, name)))["projects"]:
            tags[p["project"].lower()] = (p["tag"], name)
    cache = os.path.join(WORK, "roots-map.tsv")
    if not os.path.exists(cache):
        found = collections.defaultdict(set)
        for r in csv.DictReader(open(ROOTS + "/roots.tsv"), delimiter="\t"):
            if ".root." in r["asset"]:
                for i in tarfile.open(ROOTS + "-releases/roots-9L30/" + r["asset"]):
                    if not i.isdir():
                        found["/" + i.name.lstrip("./")].add(r["project"])
        with open(cache + ".part", "w") as f:
            f.writelines("%s\t%s\n" % (p, ",".join(sorted(v))) for p, v in sorted(found.items()))
        os.rename(cache + ".part", cache)
    paths = dict(line.rstrip("\n").split("\t") for line in open(cache))
    kexts = {p["project"].lower(): [p["tag"]] for p in json.load(open(DARWIN10 + "/source-releases/10.5.8.json"))["projects"]}
    for d in sorted(os.listdir(SRC)):
        if os.path.isdir(os.path.join(SRC, d, ".git")) and d != "apple.powerpc.darwin10":
            t = subprocess.run(["git", "-C", os.path.join(SRC, d), "tag"], capture_output=True, text=True).stdout.split()
            t = sorted((x for x in t if x.lower().startswith(d.lower() + "-")), key=lambda x: numbers(x[len(d):]))
            if t:
                kexts.setdefault(d.lower(), t)
    cache = os.path.join(WORK, "source-files.tsv")
    if not os.path.exists(cache):
        top, lines = DARWIN10 + "/src/releases/10.6.8", []
        for tag in sorted(os.listdir(top)):
            names = set()
            for at, dirs, found in os.walk(os.path.join(top, tag)):
                names.update(dirs + found)
                for x in found:                          # the original archives some projects are built from
                    if re.search(r"\.(tar(\.\w+)?|tgz|tbz2?)$", x):
                        try:
                            names.update(i.rsplit("/", 1)[-1] for i in tarfile.open(os.path.join(at, x)).getnames())
                        except (tarfile.TarError, OSError, EOFError):
                            pass
            lines += ["%s\t%s\n" % (x, tag) for x in sorted(names) if re.search(r"\.([1-8]|c|m|mm|cp|cpp|cc|in|tproj)$", x) and "\n" not in x]
        with open(cache + ".part", "w", errors="surrogateescape") as f:
            f.writelines(lines)
        os.rename(cache + ".part", cache)
    files = collections.defaultdict(set)
    for line in open(cache, errors="surrogateescape"):
        x, tag = line.rstrip("\n").split("\t")
        files[x.rsplit(".", 1)[0]].add((tag, x.rsplit(".", 1)[1]))
    tags["sqlite"] = ("SQLite, public source", "")          # in none of Apple's lists
    tags["gutenprint"] = ("Gutenprint, public source", "")
    tags["textedit"] = ("TextEdit, example of the 10.6 DVD's Xcode (DevSamples.pkg)", "")
    return tags, paths, kexts, files


# names under which Apple's builds and its source lists know the same project, and projects of paths that 10.5.8 had not
ALIAS = {"bsm": "openbsm", "corefoundation": "cf", "libsystem": "libsystem", "webkit": "webkit", "javascriptcore": "javascriptcore", "iokit": "iokituser",
         "applestoragedrivers": None, "diskarbitration": "diskarbitration", "security": "security", "cups_dists": "cups"}
PATHS = [(r"/usr/bin/(expect|tclsh|wish)|/System/Library/(Frameworks/(Tcl|Tk)\.framework|Tcl/)|/usr/lib/lib(tcl|tk|expect)", "tcl"),
         (r"/usr/lib/libsvn|/usr/bin/svn|.*/svn/ext/", "subversion"), (r"/usr/lib/libbsm", "openbsm"), (r"/usr/lib/system/libkxld", "xnu"),
         (r"/usr/lib/libgutenprint|/usr/bin/(escputil|cups-calibrate)", "gutenprint"), (r"/usr/lib/libcurl", "curl"),
         (r"/usr/bin/php|/usr/lib/php/", "apache_mod_php"), (r"/usr/bin/memcached", "memcached"), (r"/usr/lib/libsqlite3|/usr/bin/sqlite3", "sqlite"),
         (r"/System/Library/Filesystems/hfs\.fs/", "hfs"), (r"/usr/libexec/SmartCardServices/", "smartcardservices"),
         (r"/usr/(s?bin|lib|libexec)/.*cups|/usr/s?bin/(lp|lpr|lpq|lprm|lpc|lpstat|lpadmin|lpinfo|lpmove|lpoptions|lppasswd|accept|reject|cancel|ppd\w+|ipptool)$|/usr/lib/libcups", "cups"),
         (r"/System/Library/Frameworks/Ruby|/usr/lib/ruby", "ruby"), (r"/System/Library/Frameworks/Python\.framework|/usr/lib/libpython", "python"),
         (r"/System/Library/Frameworks/Python\.framework/.*/Extras/", "python_modules"),
         (r"/System/Library/Perl/Extras|/Library/Perl", "cpaninternal"), (r"/System/Library/Perl", "perl"), (r"/usr/libexec/apache2/", "apache"),
         (r"/usr/X11/lib/", "x11libs"), (r"/usr/X11/bin/", "x11apps"), (r"/usr/lib/clang|/usr/bin/clang", "clang"),
         (r"/usr/lib/samba|/usr/bin/(smb|net$|rpcclient|testparm|nmblookup)", "samba"),
         (r"/System/Library/Frameworks/Security\.framework/Versions/A/Security$", "security"), (r"/usr/lib/libobjc", "objc4"),
         (r"/usr/lib/libSystem|/usr/lib/libsystem", "libsystem"), (r"/usr/lib/dyld", "dyld"), (r"/mach_kernel", "xnu"),
         (r"/usr/lib/lib(crypto|ssl)\.0\.9\.8", "openssl098"), (r"/usr/lib/lib(crypto|ssl)\.0\.9\.7", "openssl097")]


def source(name, e, tags, paths, kexts, files):
    file = e["p"]
    project = version(e)[2]
    for candidate in (next((p for r, p in PATHS if re.match(r, file)), None), project, paths.get(file, "").split(",")[0]):
        if not candidate:
            continue
        c = candidate.lower()
        c = ALIAS.get(c, c)
        if c in tags:
            return "%s" % tags[c][0]
    for candidate in (project, name.rsplit("/", 1)[-1].rsplit(".", 1)[0]):
        if candidate and kexts.get(candidate.lower()):
            return kexts[candidate.lower()][-1] + " (before 10.6)"
    if re.match(r"/(usr/(s?bin|libexec)|s?bin)/", name):      # a program whose manual page or main file is in one project alone
        hits = files.get(name.rsplit("/", 1)[-1], ())
        pages = {t for t, x in hits if x in "12345678" or x == "tproj"} or {t for t, x in hits}
        if len(pages) == 1:
            return pages.pop()
    return ""


def levels(system):
    """Each part's level: one more than the highest level of what it loads; libraries that load one another share one."""
    by_file = {e["p"]: n for n, e in system.parts.items() if "m" in e}
    links = {}
    alias = {}
    for n, e in system.parts.items():
        for s in e.get("m", ()):
            if "id" in s:
                alias[s["id"]] = n
    for n, e in system.parts.items():
        s = slice_of(e, "i386", "x86_64", "ppc")
        if s:
            links[n] = {alias.get(x) or by_file.get(x) for x in s.get("l", ())} - {None, n}
    index, low, stack, on, comp, count = {}, {}, [], set(), {}, 0
    sys.setrecursionlimit(20000)

    def visit(v):
        index[v] = low[v] = len(index)
        stack.append(v)
        on.add(v)
        for w in links.get(v, ()):
            if w not in index:
                visit(w)
                low[v] = min(low[v], low[w])
            elif w in on:
                low[v] = min(low[v], index[w])
        if low[v] == index[v]:
            members = []
            while True:
                w = stack.pop()
                on.discard(w)
                members.append(w)
                if w == v:
                    break
            below = [level[x] for m in members for x in links.get(m, ()) if x not in members]
            for m in members:
                level[m] = 1 + max(below, default=0)
    level = {}
    for v in sorted(links):
        if v not in index:
            visit(v)
    users = collections.Counter(x for v in links.values() for x in v)
    return level, users


LABEL = {"release": "10.6.8"}
COLUMNS = ("order", "group", "machine", "kind", "part", "package", "10.6.8", "10.6.8 slices", "from", "10A190", "10A190 slices", "10A96",
           "10A96 slices", "10.5.8", "10.5.8 slices", "state", "10A96 state", "community B1", "wanting", "way", "way 64", "source", "note")
OWN = {
    "src/p6-firmware": "the firmware layer that starts Mac OS X's kernel under OPAL and petitboot, in the place of BootX",
    "src/p35-startup": "the startup from an ordinary disk by petitboot",
    "src/p17-kexts/AppleMacRISC4PE": "the platform expert as built for this machine; the G5 takes Apple's own way through the same source",
    "src/p17-kexts/PowerNVPCI": "PCI host bridge", "src/p17-kexts/PowerNVXICS": "interrupt controller",
    "src/p17-kexts/PowerNVClock": "real-time clock", "src/p17-kexts/PowerNVPower": "power off and restart",
    "src/p17-kexts/PowerNVNVRAM": "NVRAM", "src/p17-kexts/PowerNVSensors": "sensors and service indicators",
    "src/p17-kexts/PowerNVAHCI": "SATA controller", "src/p17-kexts/PowerNVATAPI": "CD and DVD drives on it",
    "src/p17-kexts/PowerNVE1000e": "network card", "src/p4-r7430": "graphics driver of the Radeon R7 430"}
PARTIAL = {"cf": "the published source leaves parts out (its folder holds BuildCFLite)"}
KNOWN = {
    "/usr/sbin/cupsd": "both builds: launchd starts it in vain every 10 s ('Bad CPU type in executable'), nothing prints",
    "/System/Library/CoreServices/Finder.app": "10A190's opens; it logs 'invalid pixel format', 'invalid context'",
    "/System/Library/Extensions/ApplePMU.kext": "10.5.8's adapted by src/p2-snowleopard/applepmu.py",
}


def has(e, name):
    return bool(e and slice_of(e, name))


def origin(e, name, systems, src):
    """Where the community build's PowerPC code of a part comes from: the system with the same slice."""
    if e is None:
        return "absent"
    s = slice_of(e, "ppc")
    if "m" not in e:
        return ""
    if s is None:
        return "no ppc"
    others = [(system, slice_of(systems[system].parts.get(name) or {}, "ppc")) for system in ("release", "10A190", "10A96", "10.5.8")]
    for system, o in others:
        if o and o["sh"] == s["sh"]:
            return LABEL.get(system, system)
    for system, o in others:
        if o and (o.get("uu") and o.get("uu") == s.get("uu") or o.get("ts") and o.get("tx") == s.get("tx")):
            return LABEL.get(system, system) + ", edited"
    return "own, source published" if src else "own, unknown"


def ident(e):
    return (e.get("info") or {}).get("CFBundleIdentifier") if e else None


def place(name):
    """A path without the version numbers in it."""
    return re.sub(r"\d+(\.\d+)+", "#", name)


def moved(name, r, build, release):
    """A part of the release that a build has in another place, where the release has nothing or something else: a bundle by its
    identifier, a file by its path but for version numbers."""
    mine = ident(r)
    found = build.by_ident.get(mine, ()) if mine else build.by_place.get(place(name), ())
    for n in found:
        e, there = build.parts[n], release.parts.get(n)
        if ("m" in r) == ("m" in e) and (there is None or mine and ident(there) != mine):
            return n
    return None


def wanting(st, r, a, need64, kernel):
    out = []
    if st == "missing":
        out.append("the whole part")
    elif st == "no ppc":
        out.append("ppc slice")
    elif st in ("older", "differs") and "m" in r:
        x, y = slice_of(r, "i386") or slice_of(r, "ppc") or slice_of(r, "x86_64"), slice_of(a, "ppc")
        if y and x and x["ft"] in ("dylib", "stub"):
            new, old = exported(x), exported(y)
            gone = sorted(new - old)
            out.append("%d of %d names" % (len(gone), len(new)) + (": " + ", ".join(gone[:3]) if gone else ""))
        elif st == "older":
            out.append("newer version")
        else:
            out.append("differs, code %d for %d bytes" % ((slice_of(a, "i386") or {}).get("ts", 0), (slice_of(r, "i386") or {}).get("ts", 0)))
    elif st in ("older", "differs"):
        out.append("the released file")
    if (need64 or kernel) and "m" in r and not has(a, "ppc64"):
        out.append("ppc64 slice")
    return "; ".join(out)


def same_code(a, r):
    x, y = slice_of(a, "ppc") if a else None, slice_of(r, "ppc") if r else None
    return bool(x and y and (x["sh"] == y["sh"] or x.get("ts") and x.get("tx") == y.get("tx") and x.get("cs") == y.get("cs")))


def choose(name, group, st, r, a, b, l, src, need64):
    """(way for 32-bit PowerPC, way for ppc64, note)"""
    base = name.rsplit("/", 1)[-1]
    own_source = src and "before 10.6" not in src
    kernel = group == "kernel"
    if r is None:
        return ("mac", "source" if src else "anew", "") if kernel and machine(name, group, r, a, l) in ("G5", "older Macs") else ("drop", "-", "")
    if kind_of(name, r) == "loader":
        return "none", "-", "starts Intel Macs"
    if "m" not in r:
        return ("keep" if st == "same" else "copy"), "-", ""
    intel = INTEL.search(name[len("/System/Library/Extensions/"):] if kernel else name if "/oah/" in name else base)
    card = next((why for rx, why in CARDS if rx.search(name)), None) if kernel else None
    why = "serves only the hardware or the programs of Intel Macs" if intel else card or ""
    made = kernel and (name == "/mach_kernel" or base.rsplit(".", 1)[0] in MADE or "/IOHDIXController.kext/" in name)
    if has(a, "ppc") and (same_code(a, r) or st in ("same", "alike", "newer") and not has(r, "ppc")):
        way = "keep"
    elif has(r, "ppc"):
        way = "release"
    elif own_source and not intel:
        way = "source"
    elif has(a, "ppc"):
        way = "own"
    elif why:
        way = "none"
    elif has(b, "ppc"):
        way = "10A96"
    elif src:
        way = "source"
    elif has(l, "ppc"):
        way = "10.5.8"
    else:
        way = "anew"
    if kernel and "m" in r:
        way64 = "made" if made else "none" if why else "source" if src else "anew"
    elif not need64:
        way64 = "-"
    elif why:
        way64 = "none"
    else:
        way64 = "source" if own_source else "10.5.8" if has(l, "ppc64") else "anew"
    return way, way64, why if "none" in (way, way64) else ""


# the machine a kernel extension of PowerPC Macs is for, by the devices its personalities match and by its name; what a G5 and
# older Macs both have counts as the G5's
G5 = re.compile(r"PowerMac(7|8|9|11|12)[,_]|RackMac3|MacRISC4|\bu[34]\b|\bU[34]\b|k2|K2|shasta|Shasta|\bsmu|SMU|fcu|FCU|970|AppleHT|AppleOnboardAudio|"
                r"IOPlatformPluginFamily\.kext/.*(PowerMac(7|8|9|11|12)|RackMac3|SMU_)|AppleGW|IOI2CPulsar|AppleSPU|AppleVSP|AppleKauaiATA|AppleMPIC|"
                r"AppleMacRiscPCI|IOPlatformFunction|AppleKeyLargo|IOKeyLargo|AppleGPIO|MacIOGPIO|IOI2C(Family|Controller|Device|Drive|Maxim|LM|AD|CPU|HW|Slew)|"
                r"AppleVIA|ApplePMU|AppleGMACEthernet|AppleRS232|AppleSCCSerial|AppleFan|IONDRV|GeForcePPC|NVDANV40HalPPC|NVDAResmanPPC|GeForceFX|"
                r"NVDANV[123]0Hal|ATIRNDRV|ATIRadeon(9700|X1000)|bootx|BootX|"
                r"GeForce(7xxx|GA|VA)\w*PPC|AOAHALPlugin|AppleCore99NVRAM|AppleFlashNVRAM|LSIUltra320|MegaRAID|ATTOExpressPCIPlus|InternalUSBModem")
MAC = re.compile(r"ATIRNDRV|AppleGW|AppleI2C|AppleLMU|IOI2C|AppleHWClock|PMUMotion|AppleAD741x|AppleLM[78]x|AppleMaxim|AppleSMU|"
                 r"IOPlatformPluginFamily\.kext/.*(PBG4|PowerMac|RackMac|SMU_)|NVDANV[123]0Hal|GeForceFX|bootx|BootX")


def machine(name, group, r, a, l):
    """both, or the one machine a part belongs to."""
    if group != "kernel":
        return "both"
    e = r or a or l
    if r is not None and "m" in r and not has(r, "ppc") and not has(a, "ppc") and INTEL.search(name[len("/System/Library/Extensions/"):]):
        return "Intel"
    if r is not None and not (e.get("loader") or kind_of(name, e) == "loader"):
        return "both"
    if r is not None:
        return "Intel"
    codes = [set(arches(x)) for x in (a, l) if x and "m" in x]
    ppc = codes and all(c and all(y.startswith("ppc") for y in c) for c in codes)
    if not ppc and not MAC.search(name):
        return "both"
    names = " ".join((e.get("info") or {}).get("match", ()))
    if G5.search(name) or G5.search(names):
        return "G5"
    return "older Macs"


def table(systems):
    tags, paths, kexts, files = source_maps()
    R, A, B, L, C = (systems[n] for n in ("release", "10A190", "10A96", "10.5.8", "community"))
    for x in systems.values():
        x.by_place, x.by_ident = collections.defaultdict(list), collections.defaultdict(list)
        for n, e in x.parts.items():
            x.by_place[place(n)].append(n)
            if ident(e):
                x.by_ident[ident(e)].append(n)
    level, users = levels(R)
    rows, taken = [], set()
    for name in sorted(set(R.parts) | set(A.parts)):
        r, a, b, l = (x.parts.get(name) for x in (R, A, B, L))
        note = [KNOWN[name]] if name in KNOWN else []
        if r is not None:
            at = []
            for x, e in ((A, a), (B, b), (L, l)):
                if e is None or ident(e) and ident(r) and ident(e) != ident(r):
                    n = moved(name, r, x, R)
                    if n and (x, n) not in taken:
                        taken.add((x, n))
                        e = x.parts[n]
                        at.append("%s has it as %s" % (x.name, n))
                    elif e is not None:
                        at.append("%s has another program there, %s for %s" % (x.name, ident(e), ident(r)))
                        if name.endswith(".app"):
                            e = None
                at.append(e)
            a, b, l = [x for x in at if not isinstance(x, str)]
            note += [x for x in at if isinstance(x, str)]
        e = r or a
        kind, group = kind_of(name, e), group_of(name, kind_of(name, e))
        st, stb = compare(a, r), compare(b, r) if b or r else ""
        need64 = has(r, "x86_64")
        src = source(name, r or a, tags, paths, kexts, files) if "m" in e or kind == "script" else ""
        way, way64, why = choose(name, group, st, r, a, b, l, src, need64)
        if why:
            note.append(why)
        if way == "source" or way64 == "source":
            if src.rsplit("-", 1)[0].lower() in PARTIAL:
                note.append(PARTIAL[src.rsplit("-", 1)[0].lower()])
        rows.append({
            "order": "%d.%02d" % (GROUPS[group], level.get(name, 0)), "group": group, "machine": machine(name, group, r, a, l), "kind": kind, "part": name,
            "package": e["pkg"], "10.6.8": version(r)[0], "10.6.8 slices": " ".join(arches(r)) if r else "absent",
            "from": FROM.get(r["medium"], "") if r else "", "10A190": version(a)[0], "10A190 slices": " ".join(arches(a)) if a else "absent",
            "10A96": version(b)[0], "10A96 slices": " ".join(arches(b)) if b else "absent", "10.5.8": version(l)[0],
            "10.5.8 slices": " ".join(arches(l)) if l else "absent", "state": st, "10A96 state": stb if b or r else "",
            "community B1": origin(C.parts.get(name), name, systems, src) if "m" in e else "", "wanting": wanting(st, r, a, need64, group == "kernel") if r else "",
            "way": way, "way 64": way64, "source": src, "note": "; ".join(note)})
    platform = {x.split("\t")[3].rsplit("/", 1)[-1] for x in open(PLATFORM)}
    for name in sorted(set(L.parts) | set(B.parts)):       # what PowerPC Macs need and 10.6.8 has not
        l, b = L.parts.get(name), B.parts.get(name)
        e = l or b
        kind = kind_of(name, e)
        if group_of(name, kind) != "kernel" or name in R.parts or name in A.parts or (L, name) in taken or (B, name) in taken:
            continue
        if kind != "loader" and (not has(e, "ppc") or has(e, "i386") and not MAC.search(name)):
            continue
        src = "BootX-81" if "ootx" in name.lower() else source(name, e, tags, paths, kexts, files)
        m = machine(name, "kernel", None, None, e) if kind != "loader" else "G5" if "ootx" in name.lower() else "Intel"
        note = []
        if name.rsplit("/", 1)[-1] in platform or "ootx" in name.lower():
            note.append("made or adapted for QEMU's mac99: src/p2-snowleopard")
        rows.append(dict.fromkeys(COLUMNS, "") | {
            "order": "3.00", "group": "kernel", "machine": m, "kind": kind, "part": name, "package": e["pkg"], "10.6.8 slices": "absent",
            "10A190 slices": "absent", "10A96": version(b)[0], "10A96 slices": " ".join(arches(b)) if b else "absent",
            "10.5.8": version(l)[0], "10.5.8 slices": " ".join(arches(l)) if l else "absent", "state": "PowerPC only",
            "community B1": origin(C.parts.get(name), name, systems, src), "way": "mac" if m != "Intel" else "drop",
            "way 64": "-" if m == "Intel" or kind == "loader" else "source" if src else "anew", "source": src, "note": "; ".join(note)})
    for name, what in OWN.items():
        rows.append(dict.fromkeys(COLUMNS, "") | {
            "order": "3.00", "group": "kernel", "machine": "POWER8", "kind": "loader" if "p17" not in name and "p4" not in name else "kernel extension",
            "part": name, "10.6.8 slices": "absent", "10A190 slices": "absent", "10A96 slices": "absent", "10.5.8 slices": "absent", "state": "own",
            "community B1": "absent", "way": "own part", "way 64": "made", "note": what})
    gone = {n for x, n in taken if x is A}
    rows = [x for x in rows if not (x["state"] == "dropped" and x["part"] in gone)]
    rows.sort(key=lambda x: (x["order"], x["part"]))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scan", default=WORK + "/scan")
    ap.add_argument("-o", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "parts.tsv"))
    args = ap.parse_args()
    systems = {n: System(args.scan, n) for n in LAYERS}
    rows = table(systems)
    with open(args.o, "w", newline="") as f:
        w = csv.DictWriter(f, COLUMNS, delimiter="\t", lineterminator="\n", quoting=csv.QUOTE_NONE, quotechar=None, escapechar="\\")
        w.writeheader()
        w.writerows(rows)
    return systems, rows


if __name__ == "__main__":
    main()
