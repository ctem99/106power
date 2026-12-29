"""How each project of Mac OS X 10.6.8 is built for PowerPC: one function a part, called by build.py with a Part.

PARTS gives the order. The names are those of the projects; a project with several results has a part for each.
"""
import glob
import os
import re
import shutil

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
    p.make(folder, ["installhdrs"], MIGDEFINES="-DLIBSYSCALL_INTERFACE=1", MAKEOBJDIR=p.obj)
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
    p.make(p.src, ["copyhdrs"])
    rune32(p)
    p.make(p.src, ["autopatch"])
    changed, system = p.obj + "/Frameworks/System.framework", "/System/Library/Frameworks/System.framework/Versions/B"
    if not os.path.exists(changed + "/PrivateHeaders/pthread_machdep.h"):
        shutil.rmtree(p.obj + "/Frameworks", ignore_errors=True)
        build.run([p.src + "/patchHeaders", p.root + system + "/PrivateHeaders", changed + "/Versions/B"], p.log, cwd=p.src)
        os.symlink("Versions/B/PrivateHeaders", changed + "/PrivateHeaders")
    p.make(p.src, ["libc.a"])
    for name in ("libc.a", "libc-dyld.a"):
        build.install(p.obj + "/" + name, p.archives + "/" + name.replace("libc.a", "libc-partial.a"))
    p.say("libc-partial.a, libc-dyld.a")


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


PARTS = {
    "xnu": ("xnu-1504.15.3", headers_xnu),
    "headers": ("libclosure-38", headers),
    "libsyscall": ("xnu-1504.15.3", libsyscall),
    "libc": ("Libc-594.9.5", libc),
    "libnotify": ("Libnotify-54.3", xcode_archive("libnotify", "libnotify.a")),
    "liblaunch": ("launchd-329.3.3", xcode_archive("liblaunch", "liblaunch.a", headers=False)),
    "keymgr": ("keymgr-22", keymgr),
    "commoncrypto": ("CommonCrypto-36064", xcode_archive("commonCrypto", "libcommonCrypto.a", leave=["AESedp/Intel", "sha1edpLittle"], headers=False)),
    "libdispatch": ("libdispatch-84.5.5", xcode_archive("libdispatch", "libdispatch.a")),
}
