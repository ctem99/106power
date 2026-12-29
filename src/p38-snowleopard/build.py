#!/usr/bin/env python3
"""Builds Mac OS X 10.6.8's libraries and programs for PowerPC from Apple's published source, on this Mac.

Usage: build.py [--arch ppc64] [--jobs N] [--fresh] [--keep-going] [PART ...]
       build.py --list

PART: a name of PARTS in recipes.py; without one, all of them in their order. A part reads what earlier ones have put into the
  root, so it is built after those it names. What has not changed is not compiled again: an object is made anew when its
  command, its source or a header it read has changed; --fresh removes the part's objects first.
--jobs: compilers at once (default 3). --keep-going: go on after a file that fails, to see all of them.
In work/p38/build64/ of the main checkout (P38_BUILD=<folder> for another one):
  tools/      Apple's gcc 4.2.1, its assembler, bsdmake, mig's compiler and the rest from the 10A190 DVD, all with an x86_64 slice,
              which macOS runs through Rosetta; bin/ what makefiles call by name
  root/       what is compiled and linked against: 10A190's 10.6 SDK, over it the headers of 10.6.8's projects, and in
              usr/local/lib/system the parts libSystem is put together from
  src/<project>/, obj/<part>/     the source with patches/<project>/*.patch, and what is made of it; obj/<part>/log.txt
  out/<arch>/ the finished files at their places in the system, one processor's slice each
Source: R/os/src/macosx/apple.powerpc.darwin10/src/releases/10.6.8, unchanged releases of Apple's, with patches/ of this folder; 10.6
beside it for libauto, which Apple published for 10.6 only.
Exits 0 when all is built, 1 when a part fails, 2 on a usage error.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import xcode  # noqa: E402

R = "/Volumes/osport/resources"
SOURCE = R + "/os/src/macosx/apple.powerpc.darwin10/src/releases/10.6.8"
DVD = R + "/os/install/macosx/MacOSX-10.6-10A190/10.6_snowleopard_10a190_clientdvd.iso"
MAIN = os.path.dirname(subprocess.run(["git", "-C", HERE, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                      capture_output=True, text=True, check=True).stdout.strip())
WORK = os.environ.get("P38_BUILD") or MAIN + "/work/p38/build64"
GCC = "powerpc-apple-darwin10-gcc-4.2.1"


class Failed(Exception):
    pass


def run(command, log=None, **kw):
    kw.setdefault("env", environment())
    r = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if log and os.path.isdir(os.path.dirname(log)):
        with open(log, "ab") as f:
            f.write(("$ " + " ".join(command) + "\n").encode() + r.stdout)
    if r.returncode:
        raise Failed("%s: status %d%s\n%s" % (os.path.basename(command[0]), r.returncode, ", " + log if log else "",
                                             r.stdout.decode(errors="replace")[-3000:]))
    return r.stdout.decode(errors="replace")


def environment(**more):
    e = {"HOME": WORK, "TMPDIR": WORK + "/tmp", "LC_ALL": "C", "TZ": "UTC", "MACOSX_DEPLOYMENT_TARGET": "10.6",
         "PATH": ":".join([WORK + "/bin", WORK + "/tools/usr/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"])}
    e.update(more)
    return e


def write(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.exists(path) and open(path, errors="replace").read() == text and os.stat(path).st_mode & 0o777 == mode:
        return
    if os.path.lexists(path):
        os.remove(path)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


def install(source, target, mode=0o644):
    """Copies a file where its content differs, so that what reads it is not made anew for nothing."""
    if os.path.isfile(target) and not os.path.islink(target) and open(source, "rb").read() == open(target, "rb").read():
        return
    os.makedirs(os.path.dirname(target), exist_ok=True)
    if os.path.lexists(target):
        os.remove(target)
    shutil.copyfile(source, target)
    os.chmod(target, mode)


def prepare():
    """The tools, the names makefiles call them by, and the root as the SDK has it."""
    for d in ("tmp", "bin", "src", "obj", "out"):
        os.makedirs(WORK + "/" + d, exist_ok=True)
    tools = WORK + "/tools"
    if not os.path.exists(tools + "/usr/bin/" + GCC):
        from_dvd(tools)
    xnu = MAIN + "/work/p6-xnu/tools"
    if not os.path.exists(xnu + "/1504/usr/bin/mig"):
        run([HERE + "/../p6-xnu/tools.sh"], env=dict(os.environ))
    # -arch names a processor to Apple's outer driver only; this one is PowerPC's own and takes -m64 and -m32
    compiler = """#!/bin/bash
args=() skip= sdk="-isysroot %(work)s/root"      # a makefile leaves the root out for assembler files
for a; do
  case $skip in
    arch) skip=; case $a in ppc64) args+=(-m64) ;; ppc*) args+=(-m32) ;; *) echo "cc: no $a" >&2; exit 1 ;; esac; continue ;;
    drop) skip=; continue ;;
  esac
  case $a in
    -arch) skip=arch ;;
    -Xarch_ppc64) [ "%(xarch)s" = ppc64 ] || skip=drop ;;
    -Xarch_*) skip=drop ;;
    -isysroot) sdk= args+=("$a") ;;
    *) args+=("$a") ;;
  esac
done
# the assembler refuses position-independent calls in a file for static programs: such a file is compiled as a shared one that takes
# itself for static; one in assembly stays a shared one, since its static form has addresses below 2 GB
case " ${args[*]} " in
  *" -static "*" assembler-with-cpp "* | *" -static "*" -fPIC "* | *" -fPIC "*" -static "*)
    for i in "${!args[@]}"; do [ "${args[i]}" != -static ] || unset "args[i]"; done
    [[ " ${args[*]} " == *" assembler-with-cpp "* ]] || args+=(-U__DYNAMIC__ -D__STATIC__) ;;
esac
exec %(tools)s/usr/bin/%(name)s -B%(work)s/bin/ $sdk "${args[@]}"
"""
    for name, real in (("cc", GCC), ("gcc", GCC), ("gcc-4.2", GCC), ("c++", GCC.replace("gcc", "g++")), ("g++", GCC.replace("gcc", "g++")),
                       ("g++-4.2", GCC.replace("gcc", "g++"))):
        write(WORK + "/bin/" + name, compiler % {"xarch": "ppc64", "tools": tools, "name": real, "work": WORK}, 0o755)
    write(WORK + "/bin/ld", "#!/bin/bash\nexec arch -x86_64 %s/work/p2-kextbuild/ld64/ld64 \"$@\"\n" % MAIN, 0o755)
    write(WORK + "/bin/mig", "#!/bin/bash\nexport MIGCC=%s/bin/cc SDKROOT=\nexec %s/1504/usr/bin/mig \"$@\"\n" % (WORK, xnu), 0o755)
    write(WORK + "/bin/xcrun", """#!/bin/bash
find=
while :; do
  case $1 in -sdk) shift 2 ;; -find) find=1; shift ;; -verbose | -log) shift ;; *) break ;; esac
done
tool=$1; shift
if [ -n "$find" ]; then command -v "$tool"; else exec "$tool" "$@"; fi
""", 0o755)
    # probes need the linker to write a table for the guest's DTrace, which only Apple's own linker with the target's libdtrace does:
    # a provider's header gives each probe as nothing, so the libraries made here have no probes of their own
    write(WORK + "/bin/dtrace", "#!" + sys.executable + """
import re, sys
out, source = sys.argv[sys.argv.index("-o") + 1], sys.argv[sys.argv.index("-s") + 1]
text = re.sub(r"/\\*.*?\\*/", "", open(source).read(), flags=re.S)
with open(out, "w") as f:
    for provider, body in re.findall(r"provider\\s+(\\w+)\\s*\\{(.*?)\\};", text, re.S):
        for probe, arguments in re.findall(r"probe\\s+(\\w+)\\s*\\((.*?)\\)", body, re.S):
            name = (provider + "_" + probe.replace("__", "_")).upper()
            count = len(arguments.split(",")) if arguments.strip() else 0
            f.write("#define %s(%s) do { } while (0)\\n#define %s_ENABLED() (0)\\n" % (name, ", ".join("a%d" % i for i in range(count)), name))
""", 0o755)
    # the order of members in an archive does not matter to today's linkers; each file is named to tsort beside itself
    write(WORK + "/bin/lorder", "#!/bin/bash\nfor f; do echo \"$f $f\"; done\n", 0o755)
    # nobody is root here; the disk's owner and group are given where the files go onto it
    write(WORK + "/bin/install", """#!/bin/bash
args=() skip=
for a; do
  [ -z "$skip" ] || { skip=; continue; }
  case $a in -o | -g) skip=1 ;; 444) args+=(644) ;; *) args+=("$a") ;; esac      # makefiles edit installed headers
done
exec /usr/bin/install "${args[@]}"
""", 0o755)
    write(WORK + "/bin/unifdef", "#!/bin/bash\nexec %s/usr/bin/unifdef \"$@\"\n" % xnu, 0o755)
    for name in ("lex", "yacc", "m4", "gm4", "flex", "tsort"):
        if os.path.exists(xnu + "/usr/bin/" + name):
            write(WORK + "/bin/" + name, "#!/bin/bash\nexec %s/usr/bin/%s \"$@\"\n" % (xnu, name), 0o755)
    # ar starts a ranlib of its own from /usr/bin, macOS 27's, which knows no PowerPC; libtool makes archive and list in one
    write(WORK + "/bin/ar", """#!/bin/bash
case $1 in
  cq | cru | rc | cr | rcs) a=$2; shift 2; exec %s/bin/libtool -static -o "$a" "$@" ;;
esac
exec arch -x86_64 %s/usr/bin/ar "$@"
""" % (WORK, tools), 0o755)
    write(WORK + "/bin/ranlib", "#!/bin/bash\nexit 0\n", 0o755)
    for name in ("libtool", "nm", "strip"):
        if os.path.exists(tools + "/usr/bin/" + name):
            write(WORK + "/bin/" + name, "#!/bin/bash\nexec arch -x86_64 %s/usr/bin/%s \"$@\"\n" % (tools, name), 0o755)
    root = WORK + "/root"
    if not os.path.exists(root + "/.sdk"):
        sdk = MAIN + "/work/p2-kextbuild/sdk/10A190"
        if not os.path.isdir(sdk):
            run([HERE + "/../p2-kextbuild/toolchain.sh"], env=dict(os.environ))
        shutil.rmtree(root, ignore_errors=True)
        run(["/bin/cp", "-c", "-R", sdk, root])
        run(["/bin/chmod", "-R", "u+w", root])
        write(root + "/.sdk", "10A190's MacOSX10.6.sdk\n")


def from_dvd(tools):
    import tempfile
    packages = "Optional Installs.localized/Xcode Tools/Packages/"
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:      # the osport volume refuses mount points
        mount = tmp + "/dvd"
        os.mkdir(mount)
        run(["/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-noverify", "-noautofsck", "-shadow", tmp + "/shadow",
             "-mountpoint", mount, DVD])
        try:
            for package, what in (("gcc4.2", ["--exclude", "./usr/share/*"]),
                                  ("DeveloperToolsCLI", sum((["--include", "./usr/" + p] for p in
                                   ("bin/*", "share/mk/*", "libexec/gcc/*", "lib/*", "share/bison*")), []))):
                run(["/usr/bin/xar", "-xf", mount + "/" + packages + package + ".pkg", "-C", tmp, "Payload"])
                os.makedirs(tools, exist_ok=True)
                run(["/usr/bin/bsdtar", "-xf", tmp + "/Payload", "-C", tools] + what)
                run(["/bin/chmod", "-R", "u+rwX", tools])
        finally:
            run(["/usr/bin/hdiutil", "detach", mount])


class Part:
    """What a recipe works with: one project, one processor."""

    def __init__(self, name, project, arch, jobs, keep):
        self.name, self.project, self.arch, self.jobs, self.keep = name, project, arch, jobs, keep
        self.root, self.out = WORK + "/root", WORK + "/out/" + arch
        self.obj = "%s/obj/%s/%s" % (WORK, arch, name)
        self.log = self.obj + "/log.txt"
        self.archives = self.root + "/usr/local/lib/system"
        self.src = "%s/src/%s" % (WORK, project)

    def source(self):
        """The release with the patches of this folder; anew only when one of them has changed."""
        patches = HERE + "/patches/" + self.project
        listed = sorted(f for f in os.listdir(patches) if f.endswith(".patch")) if os.path.isdir(patches) else []
        sums = "".join("%s  %s\n" % (hashlib.sha256(open(patches + "/" + f, "rb").read()).hexdigest(), f) for f in listed)
        mark = self.src + "/.patched"
        if os.path.exists(mark) and open(mark).read() == sums:
            return
        new = self.src + ".new"
        shutil.rmtree(new, ignore_errors=True)
        release = next(d for d in (SOURCE, os.path.dirname(SOURCE) + "/10.6") if os.path.isdir(d + "/" + self.project))
        run(["/bin/cp", "-c", "-R", release + "/" + self.project, new])
        run(["/bin/chmod", "-R", "u+w", new])
        for f in listed:
            run(["/usr/bin/patch", "-s", "-N", "-E", "-p1", "-F0", "-d", new, "-i", patches + "/" + f])
        write(new + "/.patched", sums)
        # a file that is as before keeps its time
        run(["/usr/bin/rsync", "-rlpc", "--delete", new + "/", self.src + "/"])
        shutil.rmtree(new)

    def say(self, text):
        print("  %s: %s" % (self.name, text), flush=True)

    # -- compiling

    def compile(self, sources, flags=(), into="", tolerant=False):
        """Compiles each source, a path or (path, flags of its own); returns the objects in their order."""
        base = [WORK + "/bin/cc", "-arch", self.arch, "-isysroot", self.root, "-pipe", "-fno-common"]
        jobs = []
        for s in sources:
            path, own = (s, []) if isinstance(s, str) else (s[0], list(s[1]))
            path = path if path.startswith("/") else self.src + "/" + path
            name = re.sub(r"[^\w.+-]", "_", os.path.relpath(path, self.src).replace("../", ""))
            name = name.replace(re.sub(r"[^\w.+-]", "_", WORK.lstrip("/")), "")
            o = "%s/%s%s.o" % (self.obj, into and into + "/", os.path.splitext(name)[0] + os.path.splitext(name)[1].replace(".", "_"))
            command = list(base)
            if path.endswith((".cpp", ".cc", ".cxx", ".mm", ".C")):
                command[0] = WORK + "/bin/c++"
            if path.endswith((".s", ".S")):
                command += ["-x", "assembler-with-cpp", "-force_cpusubtype_ALL"] + \
                    [f for f in list(flags) + own if not re.match(r"-(std|f(?!orce|dollars)|O|include)", f)]
            else:
                command += list(flags) + own
            jobs.append((o, path, command + ["-MD", "-MF", o + ".d", "-c", path, "-o", o]))
        os.makedirs(self.obj + ("/" + into if into else ""), exist_ok=True)
        todo = [j for j in jobs if self.stale(*j)]
        bad = []

        def one(job):
            o, path, command = job
            if os.path.exists(o):
                os.remove(o)
            r = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=environment(), cwd=self.src)
            if r.returncode == 0:
                write(o + ".cmd", " ".join(command))
            return job, r.returncode, r.stdout.decode(errors="replace")
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool, open(self.log, "a") as log:
            for job, status, said in pool.map(one, todo):
                log.write("$ " + " ".join(job[2]) + "\n" + said)
                if status:
                    bad.append((job[1], said))
                    if not self.keep and not tolerant:
                        pool.shutdown(cancel_futures=True)
                        break
        if bad:
            lines = []
            for path, said in bad:
                first = [x for x in said.split("\n") if re.search(r"error|Error|undefined|:\d+:", x)][:4]
                lines.append(os.path.relpath(path, self.src) + "\n      " + "\n      ".join(first or [said[-300:]]))
            raise Failed("%d of %d files do not compile (%s)\n    %s" % (len(bad), len(jobs), self.log, "\n    ".join(lines[:25])))
        if todo:
            self.say("%d files compiled%s" % (len(todo), " (%s)" % into if into else ""))
        return [j[0] for j in jobs]

    def stale(self, o, path, command):
        if not os.path.exists(o) or not os.path.exists(o + ".cmd") or open(o + ".cmd").read() != " ".join(command):
            return True
        made = os.path.getmtime(o)
        try:
            text = open(o + ".d").read().split(":", 1)[1].replace("\\\n", " ")
            return any(os.path.getmtime(p.replace("\\ ", " ")) > made for p in re.split(r"(?<!\\)\s+", text.strip()) if p)
        except (OSError, IndexError):
            return True

    def archive(self, name, objects, where=None):
        path = (where or self.archives) + "/" + name
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if os.path.exists(path):
            os.remove(path)
        listed = self.obj + "/" + name + ".list"
        write(listed, "\n".join(objects) + "\n")
        run([WORK + "/bin/libtool", "-static", "-o", path, "-filelist", listed], self.log)
        self.say("%s, %d objects" % (name, len(objects)))
        return path

    # -- linking

    def link(self, path, arguments, unstripped=True):
        """Links; path is the file's place in the system. With unstripped the file with its symbols stays in the objects' folder."""
        o = self.obj + "/" + os.path.basename(path)
        first = self.out + "/usr/lib/dylib1.10.5.o"
        if "-dylib" in arguments and first not in arguments and os.path.exists(first):
            arguments = [first] + list(arguments)
        run([WORK + "/bin/ld", "-arch", self.arch, "-syslibroot", self.root, "-no_function_starts",
             "-no_version_load_command"] + list(arguments) + ["-o", o], self.log)
        target = self.out + path
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if os.path.lexists(target):
            os.remove(target)
        shutil.copyfile(o, target)
        run([WORK + "/bin/strip", "-S", target], self.log)
        os.chmod(target, 0o755)
        self.say(path)
        return target

    def into_root(self, path):
        """A finished library joins the SDK's own one, so that later parts link against its slice of this processor."""
        stub, slice_ = self.root + path, self.out + path
        real = os.path.realpath(stub) if os.path.exists(stub) else stub
        os.makedirs(os.path.dirname(real), exist_ok=True)
        if os.path.exists(real):
            join([real, slice_], self.obj + "/fat")
            os.replace(self.obj + "/fat", real)
        else:
            shutil.copyfile(slice_, real)

    def libgcc(self):
        return WORK + "/tools/usr/lib/gcc/powerpc-apple-darwin10/4.2.1" + ("/ppc64" if self.arch == "ppc64" else "")

    # -- Xcode's targets and makefiles

    def target(self, name, given=None, folder="", configuration="Release"):
        settings = {"SDKROOT": self.root, "BUILT_PRODUCTS_DIR": self.obj, "DERIVED_FILE_DIR": self.obj + "/made",
                    "SYMROOT": self.obj, "OBJROOT": self.obj, "DSTROOT": self.out}
        settings.update(given or {})
        return xcode.target(self.src + ("/" + folder if folder else ""), name, configuration, self.arch, settings)

    def flags(self, t):
        """The compiler's options that a target's settings stand for."""
        s, f = t.settings, []
        yes = lambda k, d="NO": str(s.get(k, d)) == "YES"
        for d in xcode.words(s.get("HEADER_SEARCH_PATHS")) + xcode.words(s.get("USER_HEADER_SEARCH_PATHS")):
            d = self.root + d if d.startswith("/System/") or d.startswith("/usr/") else d
            f.append("-I" + (d if d.startswith("/") else t.settings["SRCROOT"] + "/" + d))
        f.append("-I" + self.obj + "/made")
        f += sum((["-F" + d] for d in xcode.words(s.get("FRAMEWORK_SEARCH_PATHS")) if d), [])
        if s.get("GCC_C_LANGUAGE_STANDARD"):
            f.append("-std=" + str(s["GCC_C_LANGUAGE_STANDARD"]))
        level = str(s.get("GCC_OPTIMIZATION_LEVEL", "s"))
        f.append("-O" + level)
        f += ["-D" + d for d in xcode.words(s.get("GCC_PREPROCESSOR_DEFINITIONS")) if d]
        f += ["-fvisibility=hidden"] if yes("GCC_SYMBOLS_PRIVATE_EXTERN") else []
        f += ["-fno-exceptions"] if s.get("GCC_ENABLE_CPP_EXCEPTIONS") == "NO" else []
        f += ["-mlong-branch"] if yes("GCC_GENERATE_LONG_BRANCH") else []
        f += [] if yes("GCC_STRICT_ALIASING") else ["-fno-strict-aliasing"]
        f += ["-fpascal-strings"] if yes("GCC_ENABLE_PASCAL_STRINGS", "YES") else []
        if s.get("GCC_PREFIX_HEADER"):
            p = str(s["GCC_PREFIX_HEADER"])
            f += ["-include", p if p.startswith("/") else t.settings["SRCROOT"] + "/" + p]
        other = xcode.words(s.get("OTHER_CFLAGS")) + xcode.words(s.get("OTHER_CFLAGS_normal")) + xcode.words(s.get("PER_ARCH_CFLAGS_" + self.arch))
        return f + [w.replace("-I/System/", "-I" + self.root + "/System/").replace("-I/usr/", "-I" + self.root + "/usr/") for w in other]

    def headers(self, t, public="/usr/include", private="/usr/local/include"):
        for path, kind in t.headers:
            if kind != "Project" and os.path.exists(path):
                install(path, self.root + (public if kind == "Public" else private) + "/" + os.path.basename(path))

    def mig(self, path, sides=("User",), flags=()):
        """Runs mig; returns the C files of the sides asked for. Their folder is on every target's list of header folders."""
        name = os.path.splitext(os.path.basename(path))[0]
        made = self.obj + "/made"
        os.makedirs(made, exist_ok=True)
        path = path if path.startswith("/") else self.src + "/" + path
        out = [made + "/" + name + e for e in ("User.c", "Server.c", ".h", "Server.h")]
        if not all(map(os.path.exists, out)) or min(map(os.path.getmtime, out)) < os.path.getmtime(path):
            run([WORK + "/bin/mig", "-arch", self.arch, "-isysroot", self.root, "-I" + self.root + "/System/Library/Frameworks/System.framework/PrivateHeaders"]
                + list(flags) + ["-user", out[0], "-server", out[1], "-header", out[2], "-sheader", out[3], path], self.log, cwd=made)
        return [made + "/" + name + side + ".c" for side in sides]

    def built(self, t, extra=(), leave=(), only=None):
        """Compiles a target's sources; .defs files go through mig first."""
        sources = []
        for path, own, sides in t.sources:
            if any(re.search(x, path) for x in leave) or (only and not re.search(only, path)):
                continue
            if path.endswith(".defs"):
                sides = [{"Client": "User", "Server": "Server"}[x] for x in sides if x in ("Client", "Server")] or ["User"]
                sources += [(p, own) for p in self.mig(path, sides)]
            elif path.endswith((".c", ".s", ".S", ".cpp", ".cc", ".m", ".mm", ".cxx")):
                sources.append((path, own))
        return self.compile(sources, self.flags(t) + list(extra))

    def make(self, folder, goals, **variables):
        """bsdmake in a project's folder. The names Apple's makefiles want come from the environment: what stands on its command
        line a makefile cannot add to."""
        given = {"SDKROOT": self.root, "SRCROOT": self.src, "OBJROOT": self.obj, "SYMROOT": self.obj + "/sym", "DSTROOT": self.root,
                 "MACHINE_ARCH": self.arch, "CCARCH": self.arch, "RC_ARCHS": self.arch, "RC_TARGET_CONFIG": "MacOSX",
                 "MAKEOBJDIR": self.obj, "RC_NONARCH_CFLAGS": "", "CC": WORK + "/bin/cc", "MIG": WORK + "/bin/mig"}
        given.update(variables)
        os.makedirs(given["OBJROOT"], exist_ok=True)
        os.makedirs(given["SYMROOT"], exist_ok=True)
        e = environment(**{k: v for k, v in given.items()})
        run([WORK + "/tools/usr/bin/bsdmake", "-m", WORK + "/mk", "-m", WORK + "/tools/usr/share/mk", "-j", str(self.jobs)]
            + (["-k"] if self.keep else []) + ["-f", "Makefile"] + list(goals), self.obj + "/make.txt", cwd=folder, env=e)
        said = open(self.obj + "/make.txt", errors="replace").read()
        with open(self.log, "a") as f:
            f.write(said)
        os.remove(self.obj + "/make.txt")
        if "*** Error code" in said:      # with -k bsdmake ends with 0 all the same
            raise Failed("bsdmake %s (%s)\n    %s" % (" ".join(goals), self.log, "\n    ".join(
                [x for x in said.split("\n") if re.search(r"error|rror:|undefined|No such", x)][:40])))


CPU = {"ppc64": 0x01000012, "ppc": 18}


def slices(path):
    """[cputype, cpusubtype, log2 of the alignment, content] of each processor's slice; a thin file has one."""
    data = open(path, "rb").read()
    magic, count = struct.unpack(">II", data[:8])
    if magic == 0xCAFEBABE:
        found = []
        for i in range(count):
            cpu, sub, at, size, align = struct.unpack(">5I", data[8 + 20 * i:28 + 20 * i])
            found.append([cpu, sub, align, data[at:at + size]])
        return found
    order = ">" if magic in (0xFEEDFACE, 0xFEEDFACF) else "<"
    return [list(struct.unpack(order + "II", data[4:12])) + [12, data]]


def join(paths, to):
    """One file of all slices, those of a later file in the place of an earlier one's for the same processor. macOS 27's own
    lipo leaves PowerPC slices out without a word."""
    found = {}
    for p in paths:
        new = slices(p)
        found = {k: v for k, v in found.items() if v[0] not in [s[0] for s in new]}
        found.update({(s[0], s[1]): s for s in new})
    head, body, at = b"", b"", 4096
    for cpu, sub, align, data in found.values():
        at = (at + (1 << align) - 1) & -(1 << align)
        body += b"\0" * (at - 4096 - len(body)) + data
        head += struct.pack(">5I", cpu, sub, at, len(data), align)
        at += len(data)
    with open(to, "wb") as f:
        f.write((struct.pack(">II", 0xCAFEBABE, len(found)) + head).ljust(4096, b"\0") + body)


def main():
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("parts", nargs="*")
    p.add_argument("--arch", default="ppc64", choices=("ppc64", "ppc"))
    p.add_argument("--jobs", type=int, default=3)
    p.add_argument("--fresh", action="store_true")
    p.add_argument("--keep-going", action="store_true")
    p.add_argument("--list", action="store_true")
    p.add_argument("-h", "--help", action="store_true")
    a = p.parse_args()
    if a.help:
        print(__doc__)
        return 0
    import recipes
    if a.list:
        for name, (project, _) in recipes.PARTS.items():
            print("%-14s %s" % (name, project))
        return 0
    wrong = [x for x in a.parts if x not in recipes.PARTS]
    if wrong or a.jobs < 1:
        print("build.py: no part %s; build.py --list names them" % ", ".join(wrong), file=sys.stderr)
        return 2
    os.makedirs(WORK, exist_ok=True)
    prepare()
    for name in a.parts or recipes.PARTS:
        project, recipe = recipes.PARTS[name]
        part = Part(name, project, a.arch, a.jobs, a.keep_going)
        if a.fresh:
            shutil.rmtree(part.obj, ignore_errors=True)
        os.makedirs(part.obj, exist_ok=True)
        open(part.log, "w").close()
        try:
            part.source()
            recipe(part)
        except Failed as e:
            print("build.py: %s: %s" % (name, e), file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
