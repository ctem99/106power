#!/usr/bin/env python3
"""Puts the slices that build.py made into a running Snow Leopard guest of src/p36-leopard/run.sh, beside the slices its files have.

Usage: put.py --folder FOLDER [--arch ppc64] [PATH ...]
PATH: a file's place in the system; without one, every library that is built, and dyld. A file that is not there is added with this one
slice; the others keep their slices byte by byte. Each is written beside the old one and moved into its place, so that running
programs keep what they have open. Then the guest's shared cache is made anew: its 32-bit programs would do without it otherwise,
since the files in it are no longer those it was made of.
Exits 0 when all are in place and the guest gives them back as they were sent, 1 when not, 2 on a usage error.
"""
import argparse
import hashlib
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import build  # noqa: E402

RUN = HERE + "/../p36-leopard/run.sh"


def guest(folder, command, data=b"", root=False):
    if root:
        data = open(build.MAIN + "/work/p2-guests/ssh/password", "rb").read().rstrip(b"\n") + b"\n" + data
        command = "sudo -k; sudo -S -p '' sh -c '%s'" % command.replace("'", "'\\''")
    r = subprocess.run([RUN, "ssh", "--folder", folder, command], input=data, capture_output=True)
    if r.returncode:
        raise build.Failed("%s: status %d: %s" % (command[:80], r.returncode, r.stderr.decode(errors="replace")[-400:]))
    return r.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--folder", required=True)
    p.add_argument("--arch", default="ppc64", choices=sorted(build.CPU))
    p.add_argument("paths", nargs="*")
    a = p.parse_args()
    out, kept = build.WORK + "/out/" + a.arch, build.WORK + "/guest"
    os.makedirs(kept, exist_ok=True)
    paths = a.paths or sorted(os.path.join(t, f)[len(out):] for t, _, files in os.walk(out) for f in files if not f.endswith(".o"))
    try:
        for path in paths:
            name = kept + "/" + path.strip("/").replace("/", "_")
            real = guest(a.folder, "f=%s; if [ -e $f ]; then python -c \"import os; print os.path.realpath('$f')\"; fi" % path).decode().strip()
            sources = [out + path]
            if real:
                with open(name + ".was", "wb") as f:
                    f.write(guest(a.folder, "cat " + real))
                sources.insert(0, name + ".was")
            build.join(sources, name)
            data = open(name, "rb").read()
            target = real or path
            guest(a.folder, "cat > /tmp/slice.new", data)
            guest(a.folder, "mkdir -p %s && cp /tmp/slice.new %s.new && chown root:wheel %s.new && chmod 755 %s.new && mv -f %s.new %s; rm -f /tmp/slice.new"
                  % (os.path.dirname(target), target, target, target, target, target), root=True)
            sent = hashlib.md5(data).hexdigest()
            if sent not in guest(a.folder, "md5 -q " + target).decode():
                raise build.Failed(target + " is not in the guest as it was sent")
            print("  %s: %s" % (target, " ".join("%x" % s[0] for s in build.slices(name))), flush=True)
        guest(a.folder, "update_dyld_shared_cache -force; sync", root=True)
        print("  the shared cache is made anew")
    except build.Failed as e:
        print("put.py: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
