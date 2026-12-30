"""How each project of Mac OS X 10.6.8 is built for PowerPC: one function a part, called by build.py with a Part.

PARTS gives the order. The names are those of the projects; a project with several results has a part for each.
"""
import glob
import os
import re
import shutil
import struct

import build
import xcode

SYSTEM = "/System/Library/Frameworks/System.framework/Versions/B/PrivateHeaders"


def headers_xnu(p):
    """The kernel's headers for programs and, in System.framework, for the system's own libraries, by xnu's makefiles."""
    if not os.path.exists(p.obj + "/done"):
        xnu = build.MAIN + "/work/p6-xnu/tools"
        for d in ("obj", "sym", "dst"):
            os.makedirs(p.obj + "/" + d, exist_ok=True)
        e = {"HOME": build.WORK, "TMPDIR": build.WORK + "/tmp", "LC_ALL": "C", "TZ": "UTC", "MACOSX_DEPLOYMENT_TARGET": "10.6",
             "PATH": xnu + "/usr/bin:/usr/bin:/bin:/usr/sbin:/sbin", "SRCROOT": p.src, "OBJROOT": p.obj + "/obj",
             "SYMROOT": p.obj + "/sym", "DSTROOT": p.obj + "/dst"}
        build.run(["/usr/bin/make"] + open(xnu + "/1504.args").read().split() + ["WERROR=", "MAKEJOBS=--jobs=%d" % p.jobs,
                  "TARGET_CONFIGS=RELEASE PPC DEFAULT", "installhdrs"], p.log, cwd=p.src, env=e)
        build.write(p.obj + "/done", "")
    for d in ("/usr/include", "/System/Library/Frameworks/System.framework"):
        build.run(["/usr/bin/rsync", "-rlc", p.obj + "/dst" + d + "/", p.root + d + "/"], p.log)
    f = p.root + "/System/Library/Frameworks/System.framework"
    for link, to in ((f + "/Versions/Current", "B"), (f + "/PrivateHeaders", "Versions/Current/PrivateHeaders")):
        if not os.path.islink(link):
            shutil.rmtree(link, ignore_errors=True)
            os.symlink(to, link)
    makefiles(p)
    # TargetConfig writes this header of its MacOSX.plist
    build.write(p.root + "/usr/include/TargetConfig.h", "#ifndef __TARGET_CONFIG_H__\n#define __TARGET_CONFIG_H__\n#include <TargetConditionals.h>\n"
                "#define TARGET_HAVE_IPV6 1\n#define TARGET_HAVE_PPP 1\n#define TARGET_HAVE_QUARANTINE 1\n#define TARGET_HAVE_SANDBOX 1\n#endif\n")
    p.say("headers")


def makefiles(p):
    """What CoreOSMakefiles installs, and the script that writes a library's version."""
    c = build.SOURCE + "/CoreOSMakefiles-63"
    for name in ("Commands", "Variables"):
        r = build.subprocess.run([build.WORK + "/bin/unifdef", "-DBSDMAKESTYLE", "-t", "%s/Standard/%s.in" % (c, name)],
                                 stdout=build.subprocess.PIPE, text=True)
        build.write(build.WORK + "/mk/CoreOS/Standard/%s.mk" % name, r.stdout)
    build.install(c + "/bin/version.pl", p.root + "/Developer/Makefiles/bin/version.pl", 0o755)


def headers(p):
    """The private headers the parts of libSystem take from each other."""
    s = build.SOURCE
    local, public = p.root + "/usr/local/include/", p.root + "/usr/include/"
    launchd, info, dyld = "launchd-329.3.3/launchd/src/", "Libinfo-330.10/", "dyld-132.13/include/"
    for source, target in (
            (launchd + "launch.h", public), (launchd + "launch_priv.h", local), (launchd + "launch_internal.h", local),
            (launchd + "vproc.h", public), (launchd + "vproc_priv.h", local), (launchd + "vproc_internal.h", local),
            (launchd + "bootstrap_priv.h", local + "servers/"), (launchd + "bootstrap.h", public + "servers/"), (launchd + "reboot2.h", local),
            ("Libnotify-54.3/notify.h", public), ("Libnotify-54.3/notify_keys.h", public), ("Libnotify-54.3/notify_private.h", local),
            ("keymgr-22/keymgr.h", public), ("removefile-17/removefile.h", public), ("removefile-17/checkint.h", public),
            ("copyfile-66.1/copyfile.h", public),
            (info + "membership.subproj/membership.h", public), (info + "membership.subproj/membershipPriv.h", local),
            (info + "membership.subproj/ntsid.h", public), (info + "lookup.subproj/netdb.h", public),
            (info + "lookup.subproj/netdb_async.h", local), (info + "lookup.subproj/si_data.h", local),
            (info + "lookup.subproj/si_module.h", local), (info + "lookup.subproj/kvbuf.h", local), (info + "lookup.subproj/ils.h", local),
            (info + "lookup.subproj/thread_data.h", local),
            ("libclosure-38/Block.h", public), ("libclosure-38/Block_private.h", local),
            ("configd-293.8/dnsinfo/dnsinfo.h", local), ("configd-293.8/dnsinfo/dnsinfo_private.h", local),
            ("mDNSResponder-258.21/mDNSShared/dns_sd.h", public),
            (dyld + "mach-o/dyld.h", public + "mach-o/"), (dyld + "mach-o/dyld_images.h", public + "mach-o/"),
            (dyld + "mach-o/dyld_priv.h", local + "mach-o/"), (dyld + "mach-o/dyld_gdb.h", local + "mach-o/"),
            (dyld + "dlfcn.h", public)):
        build.install(s + "/" + source, target + os.path.basename(source))
    for h in glob.glob(s + "/cctools-750/include/mach-o/*.h"):
        if not h.endswith("/dyld.h"):
            build.install(h, public + "mach-o/" + os.path.basename(h))
    for h in ("Availability", "AvailabilityInternal", "AvailabilityMacros"):
        build.install("%s/CarbonHeaders-18.1/%s.h" % (s, h), public + h + ".h")
    build.install(build.HERE + "/quarantine/quarantine.h", local + "quarantine.h")
    for h in glob.glob(s + "/CommonCrypto-36064/CommonCrypto/*.h"):
        build.install(h, public + "CommonCrypto/" + os.path.basename(h))
    p.say("private headers")


def libsyscall(p):
    """The system calls and Mach's messages; the list of calls is made of the kernel's syscalls.master (BSDmakefile there)."""
    folder, made = p.src + "/libsyscall", p.obj + "/sys"
    shutil.rmtree(made + ".new", ignore_errors=True)
    os.makedirs(made + ".new")
    # the stubs with two underscores stay inside libSystem
    for h in ("ppc/mode_independent_asm.h", "i386/asm_help.h"):
        text = open(p.root + "/usr/include/architecture/" + h).read()
        build.write(p.obj + "/include/architecture/" + h, text.replace(".globl", ".private_extern"))
    build.run(["/usr/bin/perl", folder + "/create-syscalls.pl", p.src + "/bsd/kern/syscalls.master", folder + "/custom", made + ".new"],
              p.log, env=build.environment(MAKEFILEPATH=build.WORK + "/mk", OBJROOT=p.obj))
    build.run(["/usr/bin/rsync", "-rc", "--delete", made + ".new/", made + "/"], p.log)      # a stub as before is not assembled again
    os.makedirs(p.root + "/usr/include/servers", exist_ok=True)
    # in a folder of its own: what mig makes for the headers has the 32-bit programs' messages for vm_allocate and its like
    os.makedirs(p.obj + "/headers", exist_ok=True)
    p.make(folder, ["installhdrs"], MIGDEFINES="-DLIBSYSCALL_INTERFACE=1", MAKEOBJDIR=p.obj + "/headers")
    p.make(folder, ["installhdrs-md"], MAKEOBJDIR=p.obj)
    p.make(folder, ["libsyscall.a"], CFLAGS="-arch " + p.arch)
    build.install(p.obj + "/libsyscall.a", p.archives + "/libsyscall.a")
    build.install(made + "/libsyscall.list", p.archives + "/libsyscall.list")
    p.say("libsyscall.a")


def rune32(p):
    """Offsets of the locale files, which 32-bit programs wrote. Libc runs a 32-bit program for them, which macOS 27 does not:
    they are read from what the compiler makes of its table."""
    if p.arch != "ppc64":
        return
    made = p.src + "/locale/rune32.h"
    build.run(["/bin/cp", p.src + "/locale/FreeBSD/rune.c", p.src + "/locale/rune-fbsd.c"], p.log)
    build.run(["/usr/bin/patch", p.src + "/locale/rune-fbsd.c", p.src + "/locale/FreeBSD/rune.c.patch"], p.log)
    build.write(p.obj + "/rune32.c", '#include <runetype.h>\nint entry[] = {sizeof(_RuneEntry), 0};\n')
    values = {}
    for name, source in (("entry", p.obj + "/rune32.c"), ("off64", p.src + "/locale/rune-fbsd.c")):
        asm = p.obj + "/%s.s" % name
        build.run([build.WORK + "/bin/cc", "-arch", "ppc", "-D_LIBC_NO_FEATURE_VERIFICATION", "-I" + p.src + "/include", "-DRUNEOFF32",
                   "-S", "-o", asm, source], p.log)
        table = re.search(r"^_%s:\n((?:\t\.long\t\d+\n)+)" % name, open(asm).read(), re.M)
        if not table:
            raise build.Failed("no table in " + asm)
        values[name] = re.findall(r"\d+", table.group(1))
    build.write(made, "#define SIZEOF32_RUNEENTRY %s\n#define SIZEOF32_RUNELOCALE %s\nint off32[] = {\n%s};\n"
                % (values["entry"][0], values["off64"][-1], "".join("\t%s,\n" % v for v in values["off64"])))
    os.utime(made)      # newer than the file it is made of


def libc(p):
    """Libc with its forms of names for older systems and for cancellation; libc-partial.a lacks only the system calls."""
    # its rule takes out what is for Libc alone; into a folder of its own, since that rule goes through every header there is
    p.make(p.src, ["installhdrs"], DSTROOT=p.obj + "/dst")
    build.run(["/usr/bin/rsync", "-rlc", "--chmod=u+w", p.obj + "/dst/", p.root + "/"], p.log)
    rune32(p)
    p.make(p.src, ["autopatch"])
    changed, system = p.obj + "/Frameworks/System.framework", "/System/Library/Frameworks/System.framework/Versions/B"
    if not os.path.exists(changed + "/PrivateHeaders/pthread_machdep.h"):
        shutil.rmtree(p.obj + "/Frameworks", ignore_errors=True)
        build.run([p.src + "/patchHeaders", p.root + system + "/PrivateHeaders", changed + "/Versions/B"], p.log, cwd=p.src)
        os.symlink("Versions/B/PrivateHeaders", changed + "/PrivateHeaders")
    p.make(p.src, ["libc.a"], OBJSUFFIX="So")
    for name in ("libc.a", "libc-dyld.a"):
        build.install(p.obj + "/" + name, p.archives + "/" + name.replace("libc.a", "libc-partial.a"))
    p.say("libc-partial.a, libc-dyld.a")


def static(p):
    """Libc and the system calls for programs without dyld, as dyld itself is one: without locks and without cancellation. -static leaves
    code that only runs where it is linked, below 2 GB; dyld's 64-bit address wants -fPIC beside it."""
    if not os.path.lexists(p.obj + "/Frameworks"):
        os.symlink(os.path.dirname(p.obj) + "/libc/Frameworks", p.obj + "/Frameworks")
    p.make(p.src, ["libc_static.a"], OBJROOT=p.obj, OBJSUFFIX="o", RC_NONARCH_CFLAGS="-fPIC", MAKEOBJDIR=p.obj,
           **{"CFLAGS-atexit-fbsd.c": "-include dlfcn.h"})      # the file declares a dl_info that it uses in the shared form alone
    build.install(p.obj + "/libc_static.a", p.archives + "/libc_static.a")
    p.say("libc_static.a")


def static_syscalls(p):
    shared = p.obj.replace("syscall_static", "libsyscall")
    p.make(p.src + "/libsyscall", ["libsyscall_static.a"], CFLAGS="-arch %s -fPIC -D_FORTIFY_SOURCE=0" % p.arch, OBJROOT=shared, MAKEOBJDIR=shared, SYMROOT=shared + "/sym")
    build.install(shared + "/libsyscall_static.a", p.archives + "/libsyscall_static.a")
    p.say("libsyscall_static.a")


def xcode_archive(name, archive, folder="", extra=(), leave=(), headers=True, given=None):
    """A static library of an Xcode project."""
    def recipe(p):
        t = p.target(name, given, folder)
        if headers:
            p.headers(t, str(t.settings.get("PUBLIC_HEADERS_FOLDER_PATH", "")) or "/usr/include",
                      str(t.settings.get("PRIVATE_HEADERS_FOLDER_PATH", "")) or "/usr/local/include")
        p.archive(archive, p.built(t, ["-I" + p.root + SYSTEM] + list(extra), leave))
    return recipe


def keymgr(p):
    build.write(p.obj + "/made/version.c", 'const char __keymgr_version[] = "@(#) keymgr-22";\n')
    objects = p.built(p.target("keymgr"), leave=["version.c$"]) + p.compile([p.obj + "/made/version.c"])
    p.archive("libkeymgr.a", objects)


def version(p, name):
    """The file with a library's version that Apple's builds add to it."""
    path = p.obj + "/made/%s_version.c" % name
    build.write(path, 'const char __%s_version[] = "@(#) %s";\n' % (name, p.project))
    return path


def libm(p):
    """The mathematics, and libmathCommon, which holds what 32-bit and 64-bit long doubles have in common."""
    if p.arch != "ppc64":
        raise build.Failed("only ppc64 is written down so far")
    t = p.target("Libm.a")
    sources = [(path, own) for path, own, _ in t.sources if "/PowerPC/" in path or path.endswith("version_info.c")]
    p.archive("libm.a", p.compile(sources, p.flags(t) + ["-I" + p.src + "/Source/PowerPC", "-I" + p.src + "/Source"]))
    t = p.target("libmathCommon.o")
    sources = [(path, own) for path, own, _ in t.sources if "/PowerPC/" in path]
    objects = p.compile(sources, p.flags(t) + ["-I" + p.src + "/Source/PowerPC", "-I" + p.src + "/Source"], "common")
    p.link("/usr/lib/system/libmathCommon.A.dylib", ["-dylib", "-macosx_version_min", "10.6", "-compatibility_version", "1", "-current_version", "315",
           "-install_name", "/usr/lib/system/libmathCommon.A.dylib", "-umbrella", "System",
           "-exported_symbols_list", p.src + "/Exports/libmathCommonPowerPC.exp"] + objects)
    p.into_root("/usr/lib/system/libmathCommon.A.dylib")


def libinfo(p):
    ds = build.SOURCE + "/DirectoryService-621.12/Server/"
    made = p.mig(ds + "DSlibinfoMIG.defs") + p.mig(ds + "DSlibinfoMIGAsyncReply.defs", ("Server",)) + p.mig(ds + "DSmemberdMIG.defs")
    common = ["-Os", "-D__DARWIN_NON_CANCELABLE=1", "-I" + p.obj + "/made", "-I" + p.root + SYSTEM] + \
        ["-I%s/%s.subproj" % (p.src, d) for d in ("gen", "dns", "lookup", "membership", "rpc", "nis", "netinfo")] + ["-I" + ds]
    objects = p.compile(made + [version(p, "Libinfo")], ["-D__MigTypeCheck=1"] + common)
    for folder, more in (("dns", []), ("gen", ["-DINET6=1"]), ("lookup", ["-D__MigTypeCheck=1", "-DCONFIG_MAC", "-DDS_AVAILABLE", "-DSYNTH_ROOTFS"]),
                         ("membership", ["-D__MigTypeCheck=1", "-DDS_AVAILABLE"]), ("netinfo", []), ("nis", []), ("rpc", []), ("util", ["-DINET6=1"])):
        text = open("%s/%s.subproj/Makefile" % (p.src, folder)).read().replace("\\\n", " ")
        files = [f for line in re.findall(r"^CFILES\s*\+?=(.*)$", text, re.M) for f in line.split() if re.match(r"\w+\.c$", f)]
        # the answer to a question asked for libresolv is taken in older_names/libinfo_async.c, not thrown away
        files = [(f, ["-DlibinfoDSmig_do_Response_async=no_answer_wanted", "-DLI_DSLookupGetProcedureNumber=own_procedure_number"] if f == "ds_module.c" else []) for f in files]
        objects += p.compile([("%s.subproj/%s" % (folder, f), own) for f, own in files], ["-I%s/%s.subproj" % (p.src, folder)] + common + more)
    p.archive("libinfo.a", objects + p.compile([build.HERE + "/older_names/libinfo_async.c"], common))


def few(archive, sources, flags=()):
    """A static library of a few files."""
    def recipe(p):
        name = os.path.splitext(archive)[0][3:]
        p.archive(archive, p.compile(list(sources) + [version(p, name)], ["-Os"] + list(flags) + ["-I" + p.src, "-I" + p.root + SYSTEM]))
    return recipe


def dnsinfo(p):
    t = p.target("DNSConfiguration", {"ARCHS": p.arch})
    sources = [(s, own) for s, own, _ in t.sources if s.endswith(".c")] + [(s, []) for s in p.mig("dnsinfo/shared_dns_info.defs", flags=["-DLIBDNSINFO"])]
    p.archive("libdnsinfo.a", p.compile(sources, p.flags(t) + ["-I" + p.src + "/dnsinfo", "-I" + p.root + SYSTEM]))


def libstdcxx(p):
    """The C++ library by its own configure and makefiles, for another machine than the one that builds."""
    source, made = p.src + "/libstdcxx/libstdc++-v3", p.obj + "/make"
    host = {"ppc64": "powerpc64", "ppc": "powerpc"}[p.arch] + "-apple-darwin10"
    tool = build.WORK + "/bin/"
    e = build.environment(CC="%scc -arch %s" % (tool, p.arch), CXX="%sc++ -arch %s -nostdinc++ -shared-libgcc" % (tool, p.arch), LD=tool + "ld",
                          AR=tool + "ar", RANLIB=tool + "ranlib", NM=tool + "nm", AS="%scc -arch %s -c" % (tool, p.arch), STRIP=tool + "strip",
                          CFLAGS="-g -Os", CXXFLAGS="-g -Os", CONFIG_SHELL="/bin/bash", SHELL="/bin/bash", MACHTYPE="i686-apple-darwin10")
    if not os.path.exists(made + "/Makefile"):
        os.makedirs(made, exist_ok=True)
        build.run(["/bin/bash", source + "/configure", "--prefix=/usr", "--build=i686-apple-darwin10", "--host=" + host, "--target=" + host,
                   "--disable-multilib", "--with-gxx-include-dir=/usr/include/c++/4.2.1", "--enable-shared", "--enable-static"], p.log, cwd=made, env=e)
    # not the examples of testsuite/: they need a program of the target to run
    build.run(["/usr/bin/make", "-j%d" % p.jobs, "SHELL=/bin/bash", "SUBDIRS=include libmath libsupc++ src po"], p.log, cwd=made, env=e)
    # the header folder the compiler looks into for this processor
    where = p.root + "/usr/include/c++/4.2.1/powerpc-apple-darwin10" + ("/ppc64" if p.arch == "ppc64" else "") + "/bits"
    if os.path.islink(os.path.dirname(where)):      # the SDK's own points at a 10.5 folder that is not there
        os.remove(os.path.dirname(where))
    os.makedirs(where, exist_ok=True)
    for h in glob.glob(made + "/include/%s/bits/*.h" % host):
        build.install(os.path.realpath(h), where + "/" + os.path.basename(h))
    build.install(made + "/src/.libs/libstdc++.a", p.archives + "/libstdc++-static.a")
    p.link("/usr/lib/libstdc++.6.0.9.dylib", ["-dylib", "-macosx_version_min", "10.6", "-install_name", "/usr/lib/libstdc++.6.dylib",
           "-compatibility_version", "7", "-current_version", "7.9"] + sorted(glob.glob(made + "/src/*.o") + glob.glob(made + "/libsupc++/*.o")
           + glob.glob(made + "/libmath/*.o"))
           # __eprintf, of old assertions, stands in this library too: 10.5's OpenGL takes it from here
           + [os.path.dirname(p.obj) + "/runtime/_eprintf.o", p.libgcc() + "/libgcc.a", "-lSystem.B"])
    p.into_root("/usr/lib/libstdc++.6.0.9.dylib")


def cxx_flags(p):
    return ["-I" + p.root + SYSTEM, "-I" + p.root + "/usr/local/include"]


def libauto(p):
    """The garbage collector's memory, which the Objective-C runtime links."""
    for h in ("auto_zone.h", "auto_weak.h", "auto_gdb_interface.h"):
        build.install(p.src + "/" + h, p.root + "/usr/local/include/" + h)
    t = p.target("autodylib")
    os.makedirs(p.obj + "/made", exist_ok=True)
    build.run([build.WORK + "/bin/dtrace", "-o", p.obj + "/made/auto_dtrace.h", "-h", "-s", p.src + "/auto_dtrace.d"], p.log)
    flags = cxx_flags(p) + ["-I" + p.src, "-I" + p.src + "/auto_tester"]
    objects = p.built(t, flags) + p.compile([build.HERE + "/older_names/libauto.cpp"], p.flags(t) + flags)
    names = p.obj + "/auto_exports"
    build.write(names, open(p.src + "/auto_exports").read() + "\n_auto_zone_set_layout_type\n_auto_zone_write_barrier_range\n")
    p.link("/usr/lib/libauto.dylib", ["-dylib", "-macosx_version_min", "10.6", "-install_name", "/usr/lib/libauto.dylib", "-compatibility_version", "1",
           "-current_version", "1", "-exported_symbols_list", names] + objects + ["-lstdc++.6", p.libgcc() + "/libgcc.a", "-lSystem.B"])
    p.into_root("/usr/lib/libauto.dylib")


def objc4(p):
    t = p.target("objc")
    p.headers(t, "/usr/include/objc", "/usr/local/include/objc")
    flags = [f for f in p.flags(t) if "**" not in f] + cxx_flags(p) + ["-I" + p.src + "/runtime", "-I" + p.obj + "/made"]
    os.makedirs(p.obj + "/made", exist_ok=True)
    build.run([build.WORK + "/bin/dtrace", "-o", p.obj + "/made/objc-probes.h", "-h", "-s", p.src + "/runtime/objc-probes.d"], p.log)
    sources = [(s, own) for s, own, _ in t.sources if not s.endswith(".d")]
    if not any(s.endswith("objc-msg-ppc64.s") for s, _ in sources):
        sources.append((p.src + "/runtime/Messengers.subproj/objc-msg-ppc64.s", []))
    p.link("/usr/lib/libobjc.A.dylib", ["-dylib", "-macosx_version_min", "10.6", "-install_name", "/usr/lib/libobjc.A.dylib", "-compatibility_version", "1",
           "-current_version", "227", "-unexported_symbols_list", p.src + "/unexported_symbols"]
           + p.compile(sources + [build.HERE + "/older_names/objc4.m"], flags)
           + ["-lauto", "-lstdc++.6", p.libgcc() + "/libgcc.a", "-lSystem.B"])
    p.into_root("/usr/lib/libobjc.A.dylib")


def libgcc(p):
    """libgcc_s for programs of 10.5, which take the compiler's runtime from it: it hands on libSystem's. In 10.6.8 its name is a link to
    libSystem; builds before it have a library there, which gets this slice."""
    build.write(p.obj + "/empty.s", "\t.text\n")
    p.link("/usr/lib/libgcc_s.1.dylib", ["-dylib", "-macosx_version_min", "10.6", "-install_name", "/usr/lib/libgcc_s.1.dylib", "-compatibility_version", "1",
           "-current_version", "1"] + p.compile([p.obj + "/empty.s"]) + ["-reexport_library", p.out + "/usr/lib/libSystem.B.dylib"])


def dyld(p):
    """The dynamic linker. It has its own copy of what it needs of Libc, at an address of its own above every program."""
    # the release's project has no ppc64 any more; dyld-97.1's had these for it
    t = p.target("dyld", {"BASE_ADDRESS_ppc64": "0x7fff5fc00000", "PER_ARCH_CFLAGS_ppc64": "-msoft-float"})
    base = str(t.settings["BASE_ADDRESS_" + p.arch])
    flags = [f for f in p.flags(t) if f != "-DDYLD_VERSION="] + ["-DDYLD_VERSION=132.13", "-I" + p.root + SYSTEM, "-I" + p.root + "/usr/local/include"]
    objects = p.compile([(s, own) for s, own, _ in t.sources], flags + ["-I" + p.src + "/src", "-I" + build.HERE + "/dyld"])
    build.write(p.obj + "/version.c", 'const char dyldVersionString[] = "@(#)PROGRAM:dyld  PROJECT:dyld-132.13\\n";\n'
                "const double dyldVersionNumber = 132.13;\n")
    objects += p.compile([p.obj + "/version.c", build.HERE + "/dyld/single.c"], ["-Os", "-fno-builtin"])
    libraries = ["%s/%s.a" % (p.archives, n) for n in ("libc-dyld", "libc_static", "libsyscall_static")]
    calls, aliases = plain_calls(p, "libc_static.a"), []
    for name in ("_lseek _getpid _fstatfs$INODE64 _open$NOCANCEL _read$NOCANCEL _close$NOCANCEL _open _close _stat$INODE64 _syscall _pread _fstat$INODE64 "
                 "_issetugid _geteuid _read __exit _munmap _madvise _write _socket _connect$NOCANCEL _write$NOCANCEL _getuid _getgid _getattrlist "
                 "_lstat$INODE64 _statfs$INODE64 _readlink").split():
        aliases += ["-u", calls[name], "-alias", calls[name], name]
    p.link("/usr/lib/dyld", aliases + ["-dylinker", "-dylinker_install_name", "/usr/lib/dyld", "-e", "__dyld_start", "-seg1addr", base, "-macosx_version_min", "10.6",
           "-exported_symbols_list", p.src + "/src/dyld.exp"] + objects + [p.archives + "/libstdc++-static.a"] + libraries
           + [p.libgcc() + "/libgcc_eh.a", p.libgcc() + "/libgcc.a"])


def dyldapis(p):
    t = p.target("libdyld")
    objects = p.built(t, ["-I" + p.root + SYSTEM, "-I" + p.root + "/usr/local/include"], ["version.c$"])
    p.archive("libdyldapis.a", objects + p.compile([version(p, "dyld")]))


def members(path):
    """(name, content) of each file in an archive."""
    data, at, found = open(path, "rb").read(), 8, []
    while at + 60 <= len(data):
        name, size = data[at:at + 16].decode().strip(), int(data[at + 48:at + 58])
        body = data[at + 60:at + 60 + size]
        if name.startswith("#1/"):
            n = int(name[3:])
            name, body = body[:n].rstrip(b"\0").decode(), body[n:]
        if not name.startswith("__.SYMDEF"):
            found.append((name.rstrip("/"), body))
        at += 60 + size + (size & 1)
    return found


def symbols(p, path):
    """The names an archive or a library defines for others."""
    r = build.subprocess.run([build.WORK + "/bin/nm", "-arch", p.arch, "-g", path], capture_output=True, text=True, env=build.environment())
    return {w[2] for w in (line.split() for line in r.stdout.split("\n")) if len(w) == 3 and w[1] in "TDSCA"}


def runtime(p):
    """The compiler's own runtime with unwinding, which libSystem gives to programs from 10.6 on. The compiler has it as a library that
    keeps its names to itself; here the names of libgcc_s stand open (runtime.exp)."""
    wanted = set(open(build.HERE + "/libgcc/runtime.exp").read().split())
    files = {}      # name of the file: content, names it defines, names it takes
    for archive in ("libgcc.a", "libgcc_eh.a"):
        for name, body in members(p.libgcc() + "/" + archive):
            body, given, taken = bytearray(body), set(), set()
            word = lambda at: struct.unpack(">I", body[at:at + 4])[0]
            wide = word(0) == 0xFEEDFACF
            at, size = 32 if wide else 28, 16 if wide else 12
            for _ in range(word(16)):
                if word(at) == 2:
                    table, count, strings = word(at + 8), word(at + 12), word(at + 16)
                    for i in range(count):
                        n = table + i * size
                        text = strings + word(n)
                        symbol = body[text:body.index(b"\0", text)].decode()
                        if body[n + 4] & 0xE0 or not body[n + 4] & 1:
                            continue
                        (given if body[n + 4] & 0x0E else taken).add(symbol)
                        if body[n + 4] & 0x0E and symbol in wanted:
                            body[n + 4] &= ~0x10      # no longer private
                at += word(at + 4)
            files[name] = (body, given, taken)
    fallback, own = "__Unwind_fallback_frame_state_for", []
    if p.arch == "ppc64":       # libgcc/fallback.c says why
        files = {n: f for n, f in files.items() if fallback not in f[1]}
        own = p.compile([build.HERE + "/libgcc/fallback.c"], ["-Wall", "-Werror", "-std=gnu99"], into="own")
    given = set().union(*(g for _, g, _ in files.values()))
    if wanted - given:
        raise build.Failed("not in the compiler's runtime: " + " ".join(sorted(wanted - given)))
    needed, chosen = set(wanted) | {"saveFP", "restFP", "saveVEC", "restVEC"}, []
    while True:
        more = [n for n, (_, g, _) in files.items() if n not in chosen and g & needed]
        if not more:
            break
        chosen += more
        for n in more:
            needed |= files[n][2]
    for n in chosen:
        with open(p.obj + "/" + n, "wb") as f:
            f.write(files[n][0])
    p.archive("libcompiler_rt.a", [p.obj + "/" + n for n in chosen] + own)


def csu(p):
    """What the linker puts first into a program, a library and a bundle. PowerPC binds its calls through the helper in dyld_glue.s in every
    version; Csu's makefile leaves it out for 10.6, where Intel's programs have another way."""
    whole = ["-arch", p.arch, "-r", "-keep_private_externs"]
    for name, sources, flags in (
            ("crt1.10.6.o", ("start.s", "crt.c", "dyld_glue.s"), ["-DCRT", "-DADD_PROGRAM_VARS"]),
            ("crt1.10.5.o", ("start.s", "crt.c", "dyld_glue.s"), ["-DCRT", "-mmacosx-version-min=10.5"]),
            ("crt1.o", ("start.s", "crt.c", "dyld_glue.s"), ["-DCRT", "-DOLD_LIBSYSTEM_SUPPORT", "-mmacosx-version-min=10.4", "-mdynamic-no-pic"]),
            ("dylib1.10.5.o", ("dyld_glue.s",), ["-DCFM_GLUE", "-mmacosx-version-min=10.5"]),
            ("dylib1.o", ("dyld_glue.s", "icplusplus.c"), ["-DCFM_GLUE", "-mmacosx-version-min=10.4"]),
            ("bundle1.o", ("dyld_glue.s",), ["-mmacosx-version-min=10.4"])):
        objects = p.compile(sources, ["-Os"] + flags, name)
        build.run([build.WORK + "/bin/ld"] + whole + ["-o", p.obj + "/" + name + ".new"] + objects, p.log)
        target = p.root + "/usr/lib/" + name
        if os.path.exists(target):
            build.join([target, p.obj + "/" + name + ".new"], p.obj + "/fat")
            os.replace(p.obj + "/fat", target)
        else:
            build.install(p.obj + "/" + name + ".new", target)
        os.makedirs(p.out + "/usr/lib", exist_ok=True)
        os.replace(p.obj + "/" + name + ".new", p.out + "/usr/lib/" + name)
    p.say("crt1.o, dylib1.o, bundle1.o")


def plain_calls(p, libc_archive):
    """A call that Libc does not wrap has its plain name beside the one with two underscores: {plain name: the other}."""
    stubs = {}
    for line in open(p.archives + "/libsyscall.list"):
        name = line.split()[0]
        if not name.startswith("#"):
            stubs[name[2:]] = name
    libc = build.SOURCE + "/Libc-594.9.5"
    for path in (libc + "/sys/libc.syscall", "%s/Platforms/MacOSX/%s/libc.syscall.%s" % (libc, p.arch, p.arch)):
        for line in open(path) if os.path.exists(path) else ():
            words = line.split()
            if words and not words[0].startswith("#"):
                if len(words) > 1:
                    stubs[words[0]] = words[1]
                else:
                    stubs.pop(words[0], None)
    wrapped = symbols(p, p.archives + "/" + libc_archive)
    return {k: v for k, v in stubs.items() if k not in wrapped}


def libsystem(p):
    """All parts in one library."""
    build.write(p.obj + "/aliases", "".join("%s %s\n" % (v, k) for k, v in sorted(plain_calls(p, "libc-partial.a").items())))
    text = ""      # the versions that Apple's builds write into each part
    for name, project in (("__System", "Libsystem-125.2.11"), ("commonCrypto", "CommonCrypto-36064"), ("dnsinfo", "configd-293.8"),
                          ("libnotify", "Libnotify-54.3"), ("__quarantine", "quarantine"), ("__sandbox", "sandbox")):
        n = re.search(r"-(\d+(?:\.\d+)?)", project)
        text += 'const unsigned char %sVersionString[] = "@(#)PROGRAM:%s  PROJECT:%s\\n";\nconst double %sVersionNumber = %s;\n' \
            % (name, name.strip("_"), project, name, n.group(1) if n else "1")
    for name, project in (("__Libsystem_version", "Libsystem-125.2.11"), ("__Libunc_version", "UserNotification-22"), ("__libdyld_version", "dyld-132.13"),
                          ("libmacho_version", "cctools-750"), ("__libclosure_version", "libclosure-38"), ("__Libcompiler_rt_version", "gcc-5621")):
        text += 'const char %s[] = "@(#) %s";\n' % (name, project)
    build.write(p.obj + "/made/System_vers.c", text)
    parts = ["libc-partial", "libsyscall"] + ("libcommonCrypto libdyldapis libinfo libdns_sd libm libmacho libnotify libkeymgr liblaunch libcopyfile "
                                              "libremovefile libunc libsandbox libquarantine libclosure libcache libdispatch libdnsinfo libcompiler_rt").split()
    p.link("/usr/lib/libSystem.B.dylib", ["-dylib", "-all_load", "-macosx_version_min", "10.6", "-install_name", "/usr/lib/libSystem.B.dylib",
           "-compatibility_version", "1", "-current_version", "125.2.11", "-alias_list", p.obj + "/aliases", p.out + "/usr/lib/dylib1.10.5.o"] + p.compile([p.obj + "/made/System_vers.c"])
           + ["%s/%s.a" % (p.archives, n) for n in parts] + ["-reexport_library", p.out + "/usr/lib/system/libmathCommon.A.dylib"])
    p.into_root("/usr/lib/libSystem.B.dylib")


PARTS = {
    "xnu": ("xnu-1504.15.3", headers_xnu),
    "headers": ("libclosure-38", headers),
    "libsyscall": ("xnu-1504.15.3", libsyscall),
    "libc": ("Libc-594.9.5", libc),
    "libdispatch": ("libdispatch-84.5.5", xcode_archive("libdispatch", "libdispatch.a")),
    "libnotify": ("Libnotify-54.3", xcode_archive("libnotify", "libnotify.a")),
    "liblaunch": ("launchd-329.3.3", xcode_archive("liblaunch", "liblaunch.a", extra=["-I%s/src/launchd-329.3.3/launchd/src" % build.WORK], headers=False)),
    "keymgr": ("keymgr-22", keymgr),
    "commoncrypto": ("CommonCrypto-36064", xcode_archive("commonCrypto", "libcommonCrypto.a", leave=["AESedp/Intel", "sha1edpLittle"], headers=False)),
    "libclosure": ("libclosure-38", few("libclosure.a", ["runtime.c", "data.c"])),
    "quarantine": ("libclosure-38", few("libquarantine.a", [build.HERE + "/quarantine/quarantine.c"], ["-Wall", "-Werror", "-std=gnu99"])),
    "copyfile": ("copyfile-66.1", few("libcopyfile.a", ["copyfile.c"], ["-D__DARWIN_NOW_CANCELABLE=1"])),
    "removefile": ("removefile-17", few("libremovefile.a", ["removefile.c", "removefile_random.c", "removefile_sunlink.c",
                                        "removefile_rename_unlink.c", "removefile_tree_walker.c"], ["-D__DARWIN_NON_CANCELABLE=1"])),
    "unc": ("UserNotification-22", few("libunc.a", ["Libunc/UNCUserNotification.c"])),
    "macho": ("cctools-750", few("libmacho.a", ["libmacho/%s.c" % n for n in ("arch getsecbyname getsegbyname get_end swap hppa_swap i386_swap "
              "m68k_swap sparc_swap ppc_swap i860_swap m88k_swap").split()], ["-I%s/include" % (build.SOURCE + "/cctools-750"), "-D__DYNAMIC__"])),
    "dns_sd": ("mDNSResponder-258.21", xcode_archive("libdns_sd", "libdns_sd.a", "mDNSMacOSX",
               ["-I%s/src/mDNSResponder-258.21/%s" % (build.WORK, d) for d in ("mDNSMacOSX", "mDNSShared")], headers=False)),
    "dnsinfo": ("configd-293.8", dnsinfo),
    "libinfo": ("Libinfo-330.10", libinfo),
    "dyldapis": ("dyld-132.13", dyldapis),
    "libm": ("Libm-315", libm),
    "libcache": ("libclosure-38", few("libcache.a", [build.HERE + "/libcache/cache.c"], ["-Wall", "-Werror", "-std=gnu99"])),
    "sandbox": ("libclosure-38", few("libsandbox.a", [build.HERE + "/sandbox/sandbox.c"], ["-Wall", "-Werror", "-std=gnu99"])),
    "runtime": ("libgcc-13", runtime),
    "csu": ("Csu-79", csu),
    "libsystem": ("Libsystem-125.2.11", libsystem),
    "libgcc": ("libgcc-13", libgcc),
    "libstdcxx": ("libstdcxx-39", libstdcxx),
    "libauto": ("libauto-141", libauto),
    "objc4": ("objc4-437.3", objc4),
    "syscall_static": ("xnu-1504.15.3", static_syscalls),
    "libc_static": ("Libc-594.9.5", static),
    "dyld": ("dyld-132.13", dyld),
}
