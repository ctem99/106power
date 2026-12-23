#!/usr/bin/env python3
"""P2: the PowerPC parts Mac OS X needs on the fork's mac99,via=pmu, and where each Apple 10.6 build gets them.

Usage:
  parts.py list [--media DIR] [-o FILE]                 writes the table (parts.tsv) to FILE or standard output
  parts.py link [--media DIR] KEXT BUILD [KEXT ...]     what KEXT's ppc slice misses on BUILD
  parts.py vtables [--media DIR] KEXT BUILD [KEXT ...]  whether KEXT's vtables fit those of BUILD
  parts.py unpack DIR                                   the unpacked media, kept in DIR (new or empty) for --media

Media: BaseSystem.pkg and iPodSupport.pkg of the 10.5.4, 10A96 and 10A190 DVDs, and the 10.5.8 combo update. Each image is
  attached read-only at a mount point of its own in a temp folder and detached after. hdiutil refuses a second attach of an
  image ("Resource busy") unless a shadow file is given, so one in the temp folder is; the mount stays read-only and nothing
  is written to it. From the packages' payloads System/Library/Extensions, mach_kernel and usr/standalone are unpacked, into
  one folder per system: 10.5.4, 10.5.8 (the 10.5.4 files with the update's over them), 10A96, 10A190. Without --media the
  folder is a temp folder, removed at the end.
KEXT:  SYSTEM:NAME (a bundle's name or identifier in one of the four systems, e.g. 10.5.4:AppleVIA), NAME (the same as
  10.5.8:NAME), or the path of a .kext bundle (with a "/" in it).
BUILD: 10A96 or 10A190, or 10.5.8.

Architectures come from the fat header, never from lipo, which leaves the ppc slice out on this Mac.

link prints one finding per line and exits 1 when there is one, 0 when there is none, 2 on an error:
  undefined SYMBOL [-> METHOD]   neither the build's ppc kernel nor its kexts nor the kexts named beside KEXT define it. A
         symbol that 10.5.8's kext of the same identifier leaves unresolved on 10.5.8 itself is left out for a KEXT of one
         of the four systems, not for one given by its path. For a pad slot
         (_RESERVED<Class><n>) of a kernel class, METHOD is what the build's kernel has in that slot of the class's vtable.
         The builds' linker, kxld, repoints a vtable entry that is undefined to the parent's method (xnu-1456.1.26
         libkern/kxld/kxld_vtable.c, kxld_vtable_patch, step 6), so a pad slot alone does not stop a load.
  hidden SYMBOL in BUNDLE        defined in the build, but in no library that KEXT's OSBundleLibraries lets it see: with a
         com.apple.kpi.* library only the libraries named, otherwise also theirs in turn, and com.apple.kernel.6.0 when
         none of the kernel's is named (xnu-1456.1.26 libkern/c++/OSKext.cpp, resolveDependencies, lines 5784-5877).
  library IDENTIFIER VERSION: ...  a library of OSBundleLibraries that the build lacks, or whose OSBundleCompatibleVersion to
         CFBundleVersion range leaves VERSION out (OSKext.cpp lines 3428-3429).

vtables compares the vtable of each class of KEXT, and of its metaclass, slot by slot with that of the class it is made from, in
  KEXT itself, a kext beside it, BUILD's kernel or a kext of BUILD. A slot holds the parent's own entry, or a method that KEXT
  defines for the class, with the name and arguments of the parent's (against a pure virtual one nothing can be compared).
  The kernel and the families call a method by its slot, so one in a wrong slot links and is still the wrong one. Exits as
  link does, a last line telling what was compared; its findings:
  vtable CLASS slot N: SYMBOL, PARENT has SYMBOL
  vtable CLASS slot N: SYMBOL, PARENT ends before it     past the parent's slots, and no method of the class
  vtable CLASS: ...              a table that is missing, or shorter than the parent's
  override CLASS::METHOD: ...    10.5.8's kext of the same identifier replaces that method of the parent class, KEXT does not:
         its arguments are no longer the parent's, so that nothing calls it

The table has one line per node, part and build; COLUMNS below names its columns.
"""
import argparse
import collections
import itertools
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

R = "/Volumes/osport/resources"
MEDIA = R + "/os/install/macosx/"
SOURCES = R + "/os/src/macosx/"
# system: (image, [packages on it, a glob-free path from the volume's root], member of the xar with the payload)
DVD_PACKAGES = ["System/Installation/Packages/BaseSystem.pkg", "System/Installation/Packages/iPodSupport.pkg"]
IMAGES = {
    "10.5.4": (MEDIA + "MacOSX-10.5.4/691-6232-A,2Z,Mac OS X Leopard v10.5.4. Install DVD (DVD DL).toast", DVD_PACKAGES,
               "Payload"),
    "combo": (MEDIA + "MacOSX-10.5.8-Combo/MacOSXUpdCombo10.5.8.dmg", ["MacOSXUpdCombo10.5.8.pkg"],
              "MacOSXUpdCombo10.5.8.pkg/Payload"),
    "10A96": (MEDIA + "MacOSX-10.6-10A96/10.6_snowleopard_DP_10A96_clientdvd.iso", DVD_PACKAGES, "Payload"),
    "10A190": (MEDIA + "MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso", DVD_PACKAGES, "Payload"),
}
SYSTEMS = {"10.5.4": ["10.5.4"], "10.5.8": ["10.5.4", "combo"], "10A96": ["10A96"], "10A190": ["10A190"]}
BUILDS = ["10A96", "10A190"]
WANTED = re.compile(r"^\./(System/Library/Extensions(/|$)|mach_kernel$|usr/standalone(/|$))")
EXTENSIONS = "System/Library/Extensions"
BOOTX = "usr/standalone/ppc/bootx.bootinfo"
CPU_PPC = 18
PAD = re.compile(r"^__ZN(\d+)(\w+?)(\d+)_RESERVED\2(\d+)Ev$")

COLUMNS = ["node", "nub", "role", "part", "identifier", "matched by", "10.5.8 version", "10.5.8 file from",
           "10.5.8 OSBundleLibraries", "build", "version in build", "ppc in build", "needed", "way", "how"]


class Failed(Exception):
    pass


# ---- the machine ---------------------------------------------------------------------------------------------------------

# The nodes of the fork's mac99,via=pmu device tree with their children, and for each the class of the nub a driver
# matches on, with its superclasses, and the properties the matching reads. The properties are those `dev <node>
# .properties` prints at the OpenBIOS prompt of the fork's qemu-system-ppc (-M mac99,via=pmu -m 512 -nographic -prom-env
# 'auto-boot?=false' -device usb-tablet, 2026-12-21). pci: vendor and device, class and revision, subsystem, as the
# registers 0x00, 0x08 and 0x2c hold them.
#   nubs  the root: IOPlatformExpertDevice; its children: IOPlatformDevice. The descendants of mac-io: AppleMacIODevice,
#         which AppleMacIO::publishBelow publishes recursively (xnu-1228.15.4 iokit/Drivers/platform/drvAppleMacIO/
#         AppleMacIO.cpp lines 116-152); those with "gpio" in compatible also MacIOGPIODevice, from MacIOGPIO::publishBelow
#         (AppleGPIO-131.0.0 MacIOGPIO.cpp); the children of pci: IOPCIDevice; "pmu" is the nub AppleVIA makes
#         (AppleVIA-151.0.1 AppleVIA.cpp, createNub).
PLATFORM, MACIO, PCIDEV = ["IOPlatformDevice", "IOService"], ["AppleMacIODevice", "IOService"], ["IOPCIDevice", "IOService"]
MACIO_NODE = "/pci@f2000000/mac-io@c"
Node = collections.namedtuple("Node", "path nubs names props pci")
NODES = [
    Node("/", ["IOPlatformExpertDevice", "IOService"],
         ["device-tree", "PowerMac3,1", "MacRISC", "MacRISC2", "Power Macintosh", "bootrom"], {}, None),
    # cpu-device-type is set on the cpu nubs by MacRISC2PE::platformAdjustService (AppleMacRISC2PE-187.0.5 MacRISC2.cpp 758)
    Node("/cpus/PowerPC,G4@0", PLATFORM, ["PowerPC,G4", "cpu"], {"cpu-device-type": "MacRISC2CPU"}, None),
    Node("/nvram@fff04000", PLATFORM, ["nvram", "nvram,flash"], {}, None),
    Node("/uni-n@f8000000", PLATFORM, ["uni-n", "uni-north", "memory-controller"], {}, None),
    Node("/pci@f2000000", PLATFORM, ["pci", "uni-north", "AAPL,UniNorth"], {}, None),
    Node(MACIO_NODE, PCIDEV, ["mac-io", "Keylargo", "AAPL,Keylargo"], {}, (0x0022106B, 0xFF000000, 0x11001AF4)),
    Node(MACIO_NODE + "/gpio@50", MACIO, ["gpio", "mac-io-gpio"], {}, None),
    Node(MACIO_NODE + "/gpio@50/extint-gpio1@9", ["MacIOGPIODevice"] + MACIO, ["extint-gpio1", "keywest-gpio1", "gpio"], {},
         None),
    Node(MACIO_NODE + "/gpio@50/programmer-switch", MACIO, ["programmer-switch"], {}, None),
    Node(MACIO_NODE + "/via-pmu@16000", MACIO, ["via-pmu", "pmu"], {}, None),
    Node(MACIO_NODE + "/via-pmu@16000 (pmu)", ["AppleVIADevice", "IOService"], ["pmu"], {}, None),
    Node(MACIO_NODE + "/via-pmu@16000/rtc", MACIO, ["rtc", "rtc,via-pmu"], {}, None),
    Node(MACIO_NODE + "/via-pmu@16000/power-mgt", MACIO, ["power-mgt", "via-pmu-99"], {}, None),
    Node(MACIO_NODE + "/escc@13000/ch-a@13020, ch-b@13000", MACIO, ["ch-a", "ch-b", "serial", "chrp,es2", "chrp,es3"], {},
         None),
    Node(MACIO_NODE + "/escc-legacy@12000/ch-a@12002, ch-b@12000", MACIO,
         ["ch-a", "ch-b", "serial", "chrp,es4", "chrp,es5"], {}, None),
    Node(MACIO_NODE + "/ata-3@20000, ata-3@21000", MACIO, ["ata-3", "ata", "keylargo-ata"], {}, None),
    Node(MACIO_NODE + "/interrupt-controller@40000", MACIO, ["interrupt-controller", "open-pic", "chrp,open-pic"], {}, None),
    Node(MACIO_NODE + "/davbus@14000", MACIO, ["davbus", "soundbus"], {}, None),
    Node("/pci@f2000000/usb@d", PCIDEV, ["usb", "pci106b,3f", "pciclass,0c0310"], {}, (0x003F106B, 0x0C031000, 0x11001AF4)),
    Node("/pci@f2000000/QEMU,VGA@e", PCIDEV, ["QEMU,VGA", "display", "VGA", "QEMU VGA"], {},
         (0x11111234, 0x03000002, 0x11001AF4)),
    Node("/pci@f2000000/ethernet@f", PCIDEV, ["ethernet", "network", "gmac"], {}, (0x0021106B, 0x02000001, 0x00000000)),
]

# Drivers whose personality matches a node but which decline it: (IOClass, node) and where that is seen.
DECLINES = {
    ("AppleMacRiscAGP", "/uni-n@f8000000"): "start declines the memory controller (AppleMacRiscPCI.cpp 106-108)",
    ("AppleMacRiscPCI", "/uni-n@f8000000"): "start declines the memory controller (AppleMacRiscPCI.cpp 106-108)",
    ("AppleMediaBayATANub", MACIO_NODE + "/ata-3@20000, ata-3@21000"):
        "probe wants a media-bay above the node (AppleMediaBayATANub.cpp 146-148)",
    ("AppleThermal", MACIO_NODE + "/via-pmu@16000/power-mgt"):
        "start wants the property thermal-info (AppleThermal.cpp 309-315)",
    ("AppleBurgundyAudio", MACIO_NODE + "/davbus@14000"): "probe wants another sound model (AppleBurgundyAudio.cpp 264-277)",
}

# Nodes no personality matches, served by the driver of the node above: the driver, and strings of its binary that show it.
READ_BY = {
    MACIO_NODE + "/via-pmu@16000/rtc": ("com.apple.driver.ApplePMU", ["IORTC", "IOPMURTCController"]),
    MACIO_NODE + "/via-pmu@16000/power-mgt": ("com.apple.driver.ApplePMU", ["mac-io/via-pmu/power-mgt"]),
}

# The drivers above the nodes, on the nubs the drivers of the table publish: node, IOProviderClass and IOClass of the
# personality, which parts.py looks up in 10.5.8's kexts.
ABOVE = [
    (MACIO_NODE + "/ata-3@20000 (disk)", "IOATADevice", "AppleATADiskDriver"),
    (MACIO_NODE + "/ata-3@21000/cdrom@0", "IOATADevice", "IOATAPIProtocolTransport"),
    (MACIO_NODE + "/ata-3@21000/cdrom@0", "IOSCSIProtocolServices", "IOSCSIPeripheralDeviceNub"),
    (MACIO_NODE + "/ata-3@21000/cdrom@0", "IOSCSIPeripheralDeviceNub", "IOSCSIPeripheralDeviceType05"),
    ("/pci@f2000000/usb@d (root hub)", "IOUSBDevice", "AppleUSBHub"),
    ("/pci@f2000000/usb@d (usb-tablet)", "IOUSBDevice", "IOUSBCompositeDriver"),
    ("/pci@f2000000/usb@d (usb-tablet)", "IOUSBInterface", "IOUSBHIDDriver"),
]

# Not needed for the desktop: these nodes, and the parts only they use.
NOT_NEEDED = {
    MACIO_NODE + "/davbus@14000": "audio",
    MACIO_NODE + "/escc@13000/ch-a@13020, ch-b@13000": "SCC serial",
    MACIO_NODE + "/escc-legacy@12000/ch-a@12002, ch-b@12000": "SCC serial",
}

# Apple's project for a part, where it is not named as the part is. The tag is the one release.json of distribution-macOS'
# tag mac-os-x-1058 gives the project.
PROJECTS = {
    "com.apple.driver.IOPlatformFunction": "AppleMacRISC2PE",
    "com.apple.iokit.IOKeyLargo": "AppleKeyLargo",
    "com.apple.driver.MacIOGPIO": "AppleGPIO",
    "com.apple.driver.Apple02Audio": "AppleOnboardAudio",
    "com.apple.driver.Apple02DBDMAAudio": "AppleOnboardAudio",
    "com.apple.driver.AppleScreamerAudio": "AppleOnboardAudio",
}
RELEASE = ("distribution-macOS", "mac-os-x-1058")


# ---- the media -----------------------------------------------------------------------------------------------------------

def run(cmd, what, **kw):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)
    if r.returncode != 0:
        raise Failed("%s: exit %d: %s" % (what, r.returncode, r.stderr.decode("utf-8", "replace").strip()))
    return r.stdout


def unpack(target):
    os.makedirs(target, exist_ok=True)
    if os.listdir(target):
        raise Failed("%s is not empty" % target)
    tmp = tempfile.mkdtemp(prefix="p2-parts-media.")
    try:
        for medium, (image, packages, member) in IMAGES.items():
            mount = os.path.join(tmp, "mnt-" + medium)
            os.mkdir(mount)
            payloads = []
            run(["hdiutil", "attach", "-readonly", "-nobrowse", "-noverify", "-noautofsck", "-shadow",
                 os.path.join(tmp, "shadow-" + medium), "-mountpoint", mount, image], "attach " + image)
            try:
                for n, package in enumerate(packages):
                    out = os.path.join(tmp, "%s-%d" % (medium, n))
                    os.mkdir(out)
                    run(["xar", "-xf", os.path.join(mount, package), "-C", out, member], "xar " + package)
                    payloads.append(os.path.join(out, member))
            finally:
                run(["hdiutil", "detach", mount], "detach " + mount)
            for payload in payloads:
                names = [n for n in run(["bsdtar", "-tf", payload], "bsdtar -t").decode().split("\n") if WANTED.match(n)]
                if not names:
                    raise Failed("%s holds none of the parts" % payload)
                tops = sorted({"/".join(n.split("/")[:3 if n.startswith("./usr") else 4]) for n in names
                               if n.count("/") >= (3 if n.startswith("./Sys") else 1)})
                include = [a for t in tops for a in ("--include", t)]
                for system, media in SYSTEMS.items():
                    if medium in media:
                        os.makedirs(os.path.join(target, system), exist_ok=True)
                        run(["bsdtar", "-xf", payload, "-C", os.path.join(target, system)] + include, "bsdtar -x")
                        # some of the folders are read-only; left so, they could not be removed
                        run(["chmod", "-R", "u+rwX", os.path.join(target, system)], "chmod")
                os.unlink(payload)
        with open(os.path.join(target, "unpacked"), "w") as f:
            f.write("".join("%s\t%s\n" % (m, IMAGES[m][0]) for m in IMAGES))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


# ---- Mach-O --------------------------------------------------------------------------------------------------------------

def read(path):
    with open(path, "rb") as f:
        return f.read()


def ppc_slice(data):
    """The ppc slice of a thin or fat Mach-O; None when it has none."""
    if data[:4] == b"\xca\xfe\xba\xbe":
        for n in range(struct.unpack(">I", data[4:8])[0]):
            cpu, _, offset, size, _ = struct.unpack(">5I", data[8 + 20 * n:28 + 20 * n])
            if cpu == CPU_PPC:
                return data[offset:offset + size]
    elif data[:4] == b"\xfe\xed\xfa\xce" and struct.unpack(">I", data[4:8])[0] == CPU_PPC:
        return data
    return None


class Object:
    """The external symbols of a ppc Mach-O: defined (common ones too), undefined, and the vtables of a kernel or a kext."""

    def __init__(self, m):
        self.defined, self.undefined = set(), set()
        self.address, self.at, self.segments, self.m = {}, collections.defaultdict(list), [], m
        self.target = {}        # what the relocations of a kext's data words name: address -> [symbols]
        relocations, symbols, kext = [], [], struct.unpack(">I", m[12:16])[0] == 1
        ncmds, offset = struct.unpack(">I", m[16:20])[0], 28
        for _ in range(ncmds):
            cmd, size = struct.unpack(">II", m[offset:offset + 8])
            if cmd == 1:        # LC_SEGMENT
                va, _, fileoff, filesize = struct.unpack(">4I", m[offset + 24:offset + 40])
                self.segments.append((va, fileoff, filesize))
                for s in range(offset + 56, offset + 56 + 68 * struct.unpack(">I", m[offset + 48:offset + 52])[0], 68):
                    base, _, _, _, first, count = struct.unpack(">6I", m[s + 32:s + 56])
                    relocations += [(base, first + 8 * i) for i in range(count)]
            elif cmd == 2:      # LC_SYMTAB
                symoff, nsyms, stroff, _ = struct.unpack(">4I", m[offset + 8:offset + 24])
                for i in range(nsyms):
                    strx, typ, _, _, value = struct.unpack(">IBBhI", m[symoff + 12 * i:symoff + 12 * i + 12])
                    name = m[stroff + strx:m.index(b"\0", stroff + strx)].decode("latin-1")
                    symbols.append(name)
                    if typ & 0xE0 or not typ & 1:       # a stab, or not external
                        if kext and typ & 0xEE == 0x0E:
                            self.at[value].append(name)
                        continue
                    if typ & 0x0E == 0 and value == 0:
                        self.undefined.add(name)
                    else:
                        self.defined.add(name)
                        if typ & 0x0E == 0x0E:
                            self.address[name] = value
                            self.at[value].append(name)
            offset += size
        for base, r in relocations:     # a word's own relocation is PPC_RELOC_VANILLA, 0, with a length of 2 (4 bytes)
            where, what = struct.unpack(">II", m[r:r + 8])
            if where >> 31:             # scattered: the target's address is in the second word
                if where >> 24 & 0xF == 0 and where >> 28 & 3 == 2:
                    self.target[base + (where & 0xFFFFFF)] = self.at.get(what, [])
            elif what & 0xF == 0 and what >> 5 & 3 == 2:
                self.target[base + where] = [symbols[what >> 8]] if what >> 4 & 1 else self.at.get(self.word(base + where), [])

    def word(self, va):
        for start, fileoff, size in self.segments:
            if start <= va < start + size:
                return struct.unpack(">I", self.m[fileoff + va - start:fileoff + va - start + 4])[0]
        return 0

    def names(self, va):
        """The symbols of what the word at va points to; None when it points to nothing named."""
        if self.target:
            return self.target.get(va)
        return self.at.get(self.word(va)) if self.word(va) else None

    def vtable(self, cls):
        """The names at each entry of the class's vtable, after the two words before its first method; [] without one."""
        start, out = self.address.get("__ZTV" + mangled(cls)), []
        while start is not None:
            names = self.names(start + 8 + 4 * len(out))
            if not names:
                break
            out.append(sorted(names))
        return out

    def classes(self):
        """The I/O Kit classes defined here with the class each is made from: superClass points to that one's gMetaClass."""
        out = {}
        for symbol, va in self.address.items():
            m = re.match(r"^__ZN(\d+)(\w+)10superClassE$", symbol)
            if m and int(m[1]) == len(m[2]):
                parent = [re.match(r"^__ZN\d+(\w+)10gMetaClassE$", n) for n in self.names(va) or []]
                out[m[2]] = parent[0][1] if parent and parent[0] else None
        return out


def mangled(cls):
    """A class's name as g++ writes it in a symbol; its metaclass is named NAME::MetaClass."""
    outer, inner = cls.partition("::")[::2]
    return "N%d%s%d%sE" % (len(outer), outer, len(inner), inner) if inner else "%d%s" % (len(cls), cls)


# ---- kexts ---------------------------------------------------------------------------------------------------------------

def version(text):
    """A kext version as a comparable number, as VERS_parse_string reads it (xnu-1228.15.4 libsa/vers_rsrc.c); None if bad."""
    m = re.match(r"^(\d{1,4})(?:\.(\d{1,2}))?(?:\.(\d{1,2}))?(?:(d|a|b|fc?)(\d{1,3}))?$", str(text).strip())
    if not m:
        return None
    major, minor, revision, stage, level = m.groups()
    stage = {"d": 1, "a": 3, "b": 5, "f": 7, "fc": 7, None: 9}[stage]
    if int(level or 0) > 255 or (stage == 7 and int(level) == 0):
        return None
    return (((int(major) * 100 + int(minor or 0)) * 100 + int(revision or 0)) * 10 + stage) * 1000 + int(level or 0)


class Kext:
    def __init__(self, path, label):
        self.path, self.label = path, label
        inner = os.path.join(path, "Contents")
        self.base = inner if os.path.isdir(inner) else path
        with open(os.path.join(self.base, "Info.plist"), "rb") as f:
            self.info = plistlib.load(f)
        self.identifier = self.info.get("CFBundleIdentifier")
        self.version = self.info.get("CFBundleVersion")
        self.libraries = dict(self.info.get("OSBundleLibraries") or {})
        self.libraries.update(self.info.get("OSBundleLibraries_ppc") or {})
        self.system = "/System.kext/" in label
        self._object = False

    def executable(self):
        name = self.info.get("CFBundleExecutable")
        if not name:
            return None
        for path in (os.path.join(self.base, "MacOS", name), os.path.join(self.base, name)):
            if os.path.isfile(path):
                return path
        return None

    def object(self):
        """The ppc slice's symbols, or None without a ppc slice."""
        if self._object is False:
            path = self.executable()
            m = ppc_slice(read(path)) if path else None
            self._object = Object(m) if m else None
        return self._object

    def exports(self):
        """What a kext linked against this one sees. System.kext's plug-ins list the kernel's symbols as undefined ones."""
        o = self.object()
        if o is None:
            return set()
        return o.defined | o.undefined if self.system else o.defined

    def personalities(self):
        return (self.info.get("IOKitPersonalities") or {}).items()


class System:
    def __init__(self, media, name):
        self.name, self.root = name, os.path.join(media, name)
        self.kexts = {}
        top = os.path.join(self.root, EXTENSIONS)
        if not os.path.isdir(top):
            raise Failed("no %s in %s" % (EXTENSIONS, self.root))
        for folder, dirs, files in os.walk(top):
            dirs.sort()
            if folder.endswith(".kext"):
                if not (os.path.isfile(folder + "/Contents/Info.plist") or os.path.isfile(folder + "/Info.plist")):
                    continue
                k = Kext(folder, os.path.relpath(folder, top))
                k.system = k.label.startswith("System.kext/")
                old = self.kexts.get(k.identifier)
                if k.identifier and (old is None or (version(k.version) or 0) > (version(old.version) or 0)):
                    self.kexts[k.identifier] = k
        m = ppc_slice(read(os.path.join(self.root, "mach_kernel")))
        if m is None:
            raise Failed("no ppc slice in %s's mach_kernel" % name)
        self.kernel = Object(m)
        text = re.search(rb"Darwin Kernel Version ([^:]+):[^\0]*?root:([^\0]+)", m)
        if not text:
            raise Failed("no version string in %s's mach_kernel" % name)
        self.kernel_version = "%s (%s)" % (text[1].decode(), text[2].decode())
        self.kernel_text = m

    def kext(self, name):
        found = [k for i, k in self.kexts.items() if name == i or name == os.path.basename(k.path)[:-5]]
        if len(found) != 1:
            raise Failed("%d kexts named %s in %s" % (len(found), name, self.name))
        return found[0]

    def kernel_personalities(self):
        """The personalities built into the kernel (gIOKernelConfigTables)."""
        m = re.search(rb"\(\s*\{\s*'IOClass'\s*=[^\0]*", self.kernel_text)
        if not m:
            raise Failed("no gIOKernelConfigTables in %s's mach_kernel" % self.name)
        out = []
        for block in re.findall(r"\{([^}]*)\}", m[0].decode("latin-1")):
            p = dict(re.findall(r"'(\w+)'\s*=\s*'?([^';]+?)'?\s*;", block))
            if "IOProbeScore" in p:
                p["IOProbeScore"] = int(p["IOProbeScore"].split(":")[0])
            out.append((p["IOClass"], p))
        return out

    def bootx(self):
        path = os.path.join(self.root, BOOTX)
        return path if os.path.isfile(path) else None


class Media:
    def __init__(self, folder):
        if not os.path.isfile(os.path.join(folder, "unpacked")):
            raise Failed("%s is no folder of parts.py unpack" % folder)
        self.folder, self.systems = folder, {}

    def __getitem__(self, name):
        if name not in self.systems:
            self.systems[name] = System(self.folder, name)
        return self.systems[name]

    def kext(self, text):
        if "/" in text:
            path = os.path.abspath(text)
            if not os.path.isdir(path):
                raise Failed("no bundle %s" % path)
            return Kext(path, os.path.basename(path))
        system, colon, name = text.rpartition(":")
        if colon and system not in SYSTEMS:
            raise Failed("no system %s" % system)
        return self[system or "10.5.8"].kext(name)


# ---- link ----------------------------------------------------------------------------------------------------------------

def unresolved(kext, system, beside=()):
    have = {k.identifier: k for k in beside}
    wanted = set(kext.object().undefined) - system.kernel.defined - kext.object().defined
    for k in list(system.kexts.values()) + list(have.values()):
        if wanted:
            wanted -= k.exports()
    return wanted


def visible(kext, kexts):
    """The identifiers of the libraries whose symbols the link of kext sees (this file's head, "hidden")."""
    names = set(kext.libraries)
    if not any(n == "com.apple.kernel" or n.startswith(("com.apple.kernel.", "com.apple.kpi.")) for n in names):
        names.add("com.apple.kernel.6.0")
    if "com.apple.kernel" in names or any(n.startswith("com.apple.kpi.") for n in names):
        for n in list(names):       # a library without code passes its own on
            if n in kexts and kexts[n].object() is None:
                names |= set(kexts[n].libraries)
        return names
    seen, todo = set(), sorted(names)
    while todo:
        n = todo.pop()
        if n not in seen:
            seen.add(n)
            if n in kexts:
                todo += sorted(kexts[n].libraries)
    return seen


def replacement(symbol, old, new):
    """What the kernel `new` has in the vtable slot that is the pad `symbol` in the kernel `old`; None when not a pad there."""
    m = PAD.match(symbol)
    if not m or int(m[1]) != len(m[2]):
        return None
    before, after = old.kernel.vtable(m[2]), new.kernel.vtable(m[2])
    for n, names in enumerate(before):
        if symbol in names and n < len(after):
            return [x for x in after[n] if x.startswith("__Z")][0]
    return None


def link(media, kext, build, beside=()):
    """The findings for kext on build: tuples ("undefined", symbol, method or None), ("hidden", symbol, bundle),
    ("library", identifier, version, reason)."""
    system, base = media[build], media["10.5.8"]
    if kext.object() is None:
        raise Failed("%s has no ppc slice" % kext.label)
    kexts = dict(system.kexts)
    kexts.update({k.identifier: k for k in beside})
    twin = base.kexts.get(kext.identifier)
    shipped = os.path.abspath(kext.path).startswith(os.path.abspath(media.folder) + os.sep)
    known = unresolved(twin, base) if shipped and twin and twin.object() else set()
    missing = unresolved(kext, system, beside) - known
    out = [("undefined", s, replacement(s, base, system)) for s in sorted(missing)]
    seen = set()
    names = visible(kext, kexts)
    for n in names:
        if n in kexts:
            seen |= kexts[n].exports()
        if n == "com.apple.kernel":
            seen |= system.kernel.defined
    if build != "10.5.8":       # the rule is that of the 10.6 linker
        for s in sorted(kext.object().undefined - kext.object().defined - seen - missing - known):
            where = sorted(i for i, k in kexts.items() if s in k.exports()) or ["mach_kernel"]
            out.append(("hidden", s, where[0]))
    for n, want in sorted(kext.libraries.items()):
        reason = None
        if n not in kexts:
            reason = None if n == "com.apple.kernel" else "not in the build"
        else:
            low, high = kexts[n].info.get("OSBundleCompatibleVersion"), kexts[n].version
            if low is None:
                reason = "the build's %s names no OSBundleCompatibleVersion" % high
            elif None in (version(want), version(low), version(high)):
                reason = "a version that cannot be read (%s, %s)" % (low, high)
            elif not version(low) <= version(want) <= version(high):
                reason = "the build has %s to %s" % (low, high)
        if reason:
            out.append(("library", n, want, reason))
    return out


def finding(f):
    if f[0] == "undefined":
        return "undefined %s%s" % (f[1], " -> %s" % f[2] if f[2] else "")
    if f[0] == "hidden":
        return "hidden %s in %s" % f[1:]
    return "library %s %s: %s" % f[1:]


# ---- vtables --------------------------------------------------------------------------------------------------------------

PURE = "___cxa_pure_virtual"


def methods(symbols):
    """symbol -> (class, method with its arguments), by c++filt: the same method is written differently for each class."""
    symbols = sorted(symbols)
    text = subprocess.run(["c++filt"], input="\n".join(symbols), stdout=subprocess.PIPE, check=True, text=True).stdout
    out = {}
    for symbol, name in zip(symbols, text.splitlines()):
        cls, _, rest = name.partition("(")[0].rpartition("::")
        rest += name[len(name.partition("(")[0]):]
        if rest.startswith("~"):        # the destructor that also frees, or the one that does not
            rest = "~ " + re.search(r"(D\d)Ev$", symbol)[1]
        out[symbol] = (cls, rest)
    return out


def tables(kext, system, beside=()):
    """Of each class of kext and its metaclass: name -> (parent, the vtable, the parent's vtable in system, [] when none)."""
    def above(cls):
        for o in itertools.chain([kext.object()], (k.object() for k in beside), [system.kernel],
                                 (k.object() for k in system.kexts.values())):
            if o and cls and "__ZTV" + mangled(cls) in o.address:
                return o.vtable(cls)
        return []

    out = {}
    for cls, parent in sorted(kext.object().classes().items()):
        for c, p in ((cls, parent), (cls + "::MetaClass", "OSMetaClass")):
            out[c] = (p, kext.object().vtable(c), above(p))
    return out


def overrides(kext, found, names):
    """The methods of kext's own that stand in a slot of the parent class: {(class, method)}."""
    return {names[n] for c, (_, own, above) in found.items() for slot in own[:len(above)] for n in slot
            if n in names and names[n][0] == c and n not in kext.object().undefined}


def vtables(media, kext, build, beside=()):
    """The findings, as lines, and the numbers of classes with a metaclass, and of slots compared."""
    if kext.object() is None:
        raise Failed("%s has no ppc slice" % kext.label)
    found, twin = tables(kext, media[build], beside), media["10.5.8"].kexts.get(kext.identifier)
    old = tables(twin, media["10.5.8"]) if twin and twin.object() else {}
    names = methods({n for t in (found, old) for _, own, above in t.values() for slot in own + above for n in slot
                     if n.startswith("__Z")})
    out, slots = [], 0
    if not found:
        out.append("vtable: no class in the kext")
    for c, (parent, own, above) in found.items():
        if not own or not above:
            out.append("vtable %s: none for %s" % (c, "it" if not own else parent or "its parent class"))
            continue
        if len(own) < len(above):
            out.append("vtable %s: %d slots, %s has %d" % (c, len(own), parent, len(above)))
        for i, mine in enumerate(own[len(above):], len(above)):     # methods the class adds: its own ones only
            if PURE not in mine and not any(n in names and names[n][0] == c for n in mine):
                out.append("vtable %s slot %d: %s, %s ends before it" % (c, i, mine[0], parent))
        for i, (mine, theirs) in enumerate(zip(own, above)):
            slots += 1
            if set(mine) & set(theirs):
                continue
            replaced = {names[n][1] for n in mine if n in names and names[n][0] == c and n not in kext.object().undefined}
            if not replaced or PURE not in theirs and not replaced & {names[n][1] for n in theirs if n in names}:
                out.append("vtable %s slot %d: %s, %s has %s" % (c, i, mine[0], parent, theirs[0]))
    for c, m in sorted(overrides(twin, old, names) - overrides(kext, found, names) if old else ()):
        out.append("override %s::%s: in 10.5.8's kext, not here" % (c, m))
    return out, len(found) // 2, slots


# ---- matching ------------------------------------------------------------------------------------------------------------

def listed(value):
    return value if isinstance(value, list) else [value]


def pci_match(keys, default, registers):
    """IOPCIBridge::matchKeys (IOPCIFamily-110 IOPCIBridge.cpp lines 1975-2002)."""
    for value, _, mask in re.findall(r"(\w+)\s*(&\s*(\w+))?", keys):
        mask = int(mask, 16) if mask else default
        if any(int(value, 16) & mask == r & mask for r in registers):
            return True
    return False


def matched_by(p, node):
    """How a personality matches the node, as text; None when it does not. Only one that names the device counts."""
    if p.get("IOProviderClass") not in node.nubs:
        return None
    how = []
    if "IONameMatch" in p:
        # name, compatible, device_type or model, whole or up to a "*" at the end (xnu-1228.15.4 iokit/Kernel/
        # IODeviceTreeSupport.cpp lines 770-812, 825-828)
        hits = [str(n) for n in listed(p["IONameMatch"])
                if n in node.names or (n.endswith("*") and any(x.startswith(n[:-1]) for x in node.names))]
        if not hits:
            return None
        how.append("IONameMatch " + ", ".join(hits))
    for key, default, registers in (("IOPCIMatch", 0xFFFFFFFF, (0, 2)), ("IOPCIPrimaryMatch", 0xFFFFFFFF, (0,)),
                                    ("IOPCISecondaryMatch", 0xFFFFFFFF, (2,)), ("IOPCIClassMatch", 0xFFFFFF00, (1,))):
        if key in p:
            if node.pci is None or not pci_match(p[key], default, [node.pci[r] for r in registers]):
                return None
            how.append("%s %s" % (key, p[key]))
    if "IOPropertyMatch" in p:
        if not any(all(node.props.get(k) == v for k, v in d.items()) for d in listed(p["IOPropertyMatch"])):
            return None
        how.append("IOPropertyMatch " + ", ".join("%s=%s" % kv for d in listed(p["IOPropertyMatch"]) for kv in d.items()))
    return "; ".join(how) or None


def code_of(p, kext, system):
    """The kext a personality's class is in: the one its CFBundleIdentifier names, which need not be the one it stands in."""
    named = p.get("CFBundleIdentifier")
    return system.kexts.get(named) if named else kext


def drivers(node, system):
    """The drivers of a node: (Kext or None for the kernel, text). In each match category the highest IOProbeScore wins."""
    found = collections.defaultdict(list)
    candidates = [(None, c, p) for c, p in system.kernel_personalities()]
    for k in sorted(system.kexts.values(), key=lambda k: k.label):
        candidates += [(k, n, p) for n, p in k.personalities()]
    for kext, _, p in candidates:
        how = matched_by(p, node)
        if how is None:
            continue
        if kext:
            kext = code_of(p, kext, system)
            if kext is None or kext.object() is None:
                continue
        cls = p["IOClass"]
        found[p.get("IOMatchCategory", "IODefaultMatchCategory")].append(
            (DECLINES.get((cls, node.path)) is not None, -int(p.get("IOProbeScore", 0)), cls, how, kext))
    out = []
    for category in sorted(found):
        ranked = sorted(found[category], key=lambda x: x[:4])
        declined, score, cls, how, kext = ranked[0]
        if declined:
            continue
        ties = {(x[4].identifier if x[4] else None) for x in ranked if x[0] is False and x[1] == score}
        if len(ties) > 1:
            raise Failed("%s: drivers of equal score: %s" % (node.path, sorted(map(str, ties))))
        text = "%s: %s" % (cls, how)
        others = ["%s, %s" % (x[2], DECLINES[(x[2], node.path)] if x[0] else "IOProbeScore %d under %d" % (-x[1], -score))
                  for x in ranked[1:] if x[4] is not kext or x[0]]
        out.append((kext, text + ("; not " + "; not ".join(others) if others else "")))
    return out


# ---- the table -----------------------------------------------------------------------------------------------------------

Part = collections.namedtuple("Part", "node nub role kext how")


def parts(system):
    """The parts of 10.5.8: the drivers of each node, those above them, then the libraries they load."""
    out = []
    for node in NODES:
        found = drivers(node, system)
        if node.path in READ_BY:
            identifier, strings = READ_BY[node.path]
            kext = system.kexts[identifier]
            for s in strings:
                if s.encode() not in kext.object().m:
                    raise Failed("%s does not hold %s" % (identifier, s))
            if found:
                raise Failed("%s is matched by %s" % (node.path, found[0][1]))
            found = [(kext, "no personality; the PMU's driver serves it (its strings %s)" % ", ".join(strings))]
        if not found:
            raise Failed("no driver for %s" % node.path)
        out += [Part(node.path, node.nubs[0], "driver", kext, how) for kext, how in found]
    for path, provider, cls in ABOVE:
        found = [code_of(p, k, system) for k in system.kexts.values() for _, p in k.personalities()
                 if p.get("IOProviderClass") == provider and p.get("IOClass") == cls]
        found = {k.identifier: k for k in found if k and k.object() is not None}
        if len(found) != 1:
            raise Failed("%d kexts match %s with %s" % (len(found), provider, cls))
        out.append(Part(path, provider, "driver", list(found.values())[0], "%s on %s" % (cls, provider)))
    users, todo = collections.defaultdict(set), [p.kext for p in out if p.kext]
    seen = {k.identifier for k in todo}
    while todo:
        k = todo.pop(0)
        for n in sorted(k.libraries):
            if n.startswith(("com.apple.kernel", "com.apple.kpi.")):
                continue
            if n not in system.kexts:
                raise Failed("%s of %s is not in %s" % (n, k.label, system.name))
            users[n].add(k.identifier)
            if n not in seen:
                seen.add(n)
                todo.append(system.kexts[n])
    drivers_too = {p.kext.identifier for p in out if p.kext}
    for n in sorted(set(users) - drivers_too):
        out.append(Part("(library)", "", "library", system.kexts[n],
                        "OSBundleLibraries of " + ", ".join(sorted(u.rsplit(".", 1)[1] for u in users[n]))))
    return out, users


def needed_parts(table, users):
    """{identifier: ""} for a needed part, the reason for one that is not. A part is needed when a needed one uses it."""
    why = {}
    for p in table:
        if p.kext and p.role == "driver":
            reason = NOT_NEEDED.get(p.node, "")
            if why.get(p.kext.identifier) != "":
                why[p.kext.identifier] = reason
    changed = True
    while changed:
        changed = False
        for n, by in users.items():
            for u in by:
                if u in why and why.get(n) != "" and why.get(n) != why[u]:
                    why[n] = why[u]
                    changed = True
    return why


def releases():
    project, tag = RELEASE
    text = run(["git", "-C", SOURCES + project, "show", tag + ":release.json"], "release.json")
    return {p["project"]: p["tag"] for p in json.loads(text)["projects"]}


def source(kext, tags):
    """(project, tag) of Apple's source that names the kext's identifier; None when 10.5.8's list has none."""
    project = PROJECTS.get(kext.identifier, os.path.basename(kext.path)[:-5])
    if project not in tags:
        return None
    tag, repository = tags[project], SOURCES + project
    if not os.path.isdir(repository):
        raise Failed("%s of 10.5.8's list is not in %s" % (tag, SOURCES))
    run(["git", "-C", repository, "rev-parse", "--verify", "refs/tags/" + tag], "%s in %s" % (tag, repository))
    run(["git", "-C", repository, "grep", "-q", "-F", kext.identifier, tag], "%s in %s" % (kext.identifier, tag))
    return project, tag


def range_text(kext, build, beside):
    """OSBundleLibraries set to what the build has, for an adapted Info.plist."""
    kexts = dict(build.kexts)
    kexts.update({k.identifier: k for k in beside})
    return ", ".join("%s %s -> %s" % (n, v, kexts[n].version) for n, v in sorted(kext.libraries.items()) if n in kexts)


def way(media, kext, build, beside, tags):
    """(way, how) for a kext the build has no ppc code of."""
    findings = link(media, kext, build, [k for k in beside if k.identifier != kext.identifier])
    text = "; ".join(finding(f) for f in findings) or "nothing"
    found = source(kext, tags)
    if found:
        return "source", "tag %s of %s; 10.5.8's binary against the build: %s" % (found[1], SOURCES + found[0], text)
    stuck = [f for f in findings if not (f[0] == "undefined" and f[2]) and f[0] != "library"]
    if stuck:
        return "none", "no source in 10.5.8's list; the binary keeps: " + "; ".join(finding(f) for f in stuck)
    renames = ["%s to %s" % (f[1], f[2]) for f in findings if f[0] == "undefined"]
    versions = [finding(f) for f in findings if f[0] == "library"]
    return "binary", ("no source in 10.5.8's list; from 10.5.8's binary, symbols renamed: %s; its OSBundleLibraries %s; set to "
                      "the build's: %s" % ("; ".join(renames) or "none",
                                           "unmet: " + "; ".join(versions) if versions else "met as they are",
                                           range_text(kext, media[build], beside)))


def rows(media):
    leopard, tags = media["10.5.8"], releases()
    table, users = parts(leopard)
    why = needed_parts(table, users)
    first = media["10.5.4"]
    absent = {b: [p.kext for p in table if p.kext and (p.kext.identifier not in media[b].kexts
                                                       or media[b].kexts[p.kext.identifier].object() is None)] for b in BUILDS}

    def digest(path):
        return "sha256 " + run(["shasum", "-a", "256", path], "shasum").decode()[:12]

    out = []
    for b in BUILDS:
        own = media[b].bootx()
        if own:
            how = ("own", "the build's " + BOOTX)
        else:
            tag = tags["BootX"]
            run(["git", "-C", SOURCES + "BootX", "rev-parse", "--verify", "refs/tags/" + tag], tag)
            how = ("source", "tag %s of %sBootX" % (tag, SOURCES))
        out.append(["/", "", "boot loader", BOOTX, "", "Open Firmware's boot-file", digest(leopard.bootx()), "10.5.4", "", b,
                    digest(own) if own else "absent", "yes" if own else "absent", "yes"] + list(how))
    for p in table:
        for b in BUILDS:
            if p.kext is None:
                out.append([p.node, p.nub, p.role, "mach_kernel", "", p.how, leopard.kernel_version, "10.5.8 combo", "", b,
                            media[b].kernel_version, "yes", "yes", "own", "the build's ppc kernel, with the same personality"])
                if p.how not in [h for k, h in drivers([n for n in NODES if n.path == p.node][0], media[b]) if k is None]:
                    raise Failed("%s's kernel does not serve %s" % (b, p.node))
                continue
            k = p.kext
            old, own = first.kexts.get(k.identifier), media[b].kexts.get(k.identifier)
            same = old is not None and old.version == k.version and old.executable() and k.executable() and \
                read(old.executable()) == read(k.executable())
            if own is not None and own.object() is not None:
                findings = link(media, own, b)
                how = ("own", "the build's part" + "".join("; " + finding(f) for f in findings))
            else:
                how = way(media, k, b, absent[b], tags)
            reason = why[k.identifier]
            out.append([p.node, p.nub, p.role, k.label, k.identifier, p.how, k.version, "10.5.4" if same else "10.5.8 combo",
                        ", ".join("%s %s" % x for x in sorted(k.libraries.items())), b, own.version if own else "absent",
                        ("yes" if own.object() else "no") if own else "absent", "no: " + reason if reason else "yes"]
                       + list(how))
    return out


# ---- the command ---------------------------------------------------------------------------------------------------------

def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = a.add_subparsers(dest="command", required=True)
    s = sub.add_parser("list")
    s.add_argument("--media")
    s.add_argument("-o", dest="out")
    for name in ("link", "vtables"):
        s = sub.add_parser(name)
        s.add_argument("--media")
        s.add_argument("kext")
        s.add_argument("build", choices=BUILDS + ["10.5.8"])
        s.add_argument("beside", nargs="*")
    s = sub.add_parser("unpack")
    s.add_argument("folder")
    args = a.parse_args()
    if args.command == "unpack":
        unpack(args.folder)
        return 0
    tmp = None
    try:
        folder = args.media
        if folder is None:
            tmp = tempfile.mkdtemp(prefix="p2-parts.")
            folder = os.path.join(tmp, "media")
            unpack(folder)
        media = Media(folder)
        if args.command == "link":
            findings = link(media, media.kext(args.kext), args.build, [media.kext(k) for k in args.beside])
            for f in findings:
                print(finding(f))
            return 1 if findings else 0
        if args.command == "vtables":
            findings, classes, slots = vtables(media, media.kext(args.kext), args.build, [media.kext(k) for k in args.beside])
            for f in findings + ["%d classes, %d slots compared" % (classes, slots)]:
                print(f)
            return 1 if findings else 0
        text = "".join("\t".join(r) + "\n" for r in [COLUMNS] + rows(media))
        if args.out:
            with open(args.out, "w") as f:
                f.write(text)
        else:
            sys.stdout.write(text)
        return 0
    finally:
        if tmp:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (Failed, OSError, plistlib.InvalidFileException, struct.error, KeyError) as e:
        print("parts.py: %s: %s" % (type(e).__name__, e), file=sys.stderr)
        sys.exit(2)
