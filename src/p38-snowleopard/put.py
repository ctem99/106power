#!/usr/bin/env python3
"""Puts the slices that build.py made into a running Snow Leopard guest of src/p36-leopard/run.sh, beside the slices its files have.

Usage: put.py --folder FOLDER [--arch ppc64] [--from FOLDER] [--no-cache] [PATH ...]
--from: a folder that holds files at their places in the system, each with the slice wanted, in place of build.py's.
PATH: a file's place in the system; without one, every library that is built, and dyld. A file that is not there is added with this one
slice; the others keep their slices byte by byte. Each is written beside the old one and moved into its place, so that running
programs keep what they have open. Then the guest's shared cache is made anew: its 32-bit programs would do without it otherwise,
since the files in it are no longer those it was made of.
--no-cache leaves that for a later call: meanwhile the guest's programs start slower.
Exits 0 when all are in place and the guest gives them back as they were sent, 1 when not, 2 on a usage error.
"""
import argparse
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile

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
    p.add_argument("--from", dest="source", default=None)
    p.add_argument("--no-cache", action="store_true")
    p.add_argument("paths", nargs="*")
    a = p.parse_args()
    out, kept = a.source or build.WORK + "/out/" + a.arch, build.WORK + "/guest"
    shutil.rmtree(kept, ignore_errors=True)
    os.makedirs(kept)
    paths = a.paths or sorted(os.path.join(t, f)[len(out):] for t, _, files in os.walk(out) for f in files if not f.endswith(".o"))
    try:
        # a login costs a busy guest half a minute: one fetches all files, one brings them back and makes the cache
        sent = guest(a.folder, "for f in %s; do echo $f $(python -c 'import os, sys; print os.path.realpath(sys.argv[1])' $f); done > /tmp/slices; "
                     "cd / && tar cf - tmp/slices $(cut -d' ' -f2 /tmp/slices | while read f; do [ ! -e $f ] || echo ${f#/}; done)" % " ".join(paths))
        old, new, sums = tarfile.open(fileobj=io.BytesIO(sent)), io.BytesIO(), {}
        there = {m.name: m for m in old.getmembers()}
        real = dict(line.split() for line in old.extractfile(there["tmp/slices"]).read().decode().split("\n") if line)
        with tarfile.open(fileobj=new, mode="w", format=tarfile.USTAR_FORMAT) as tar:
            for path in paths:
                target, name = real[path], kept + "/" + path.strip("/").replace("/", "_")
                sources = [out + path]
                if target[1:] in there:
                    with open(name + ".was", "wb") as f:
                        f.write(old.extractfile(there[target[1:]]).read())
                    sources.insert(0, name + ".was")
                build.join(sources, name)
                info = tar.gettarinfo(name, target[1:] + ".new")
                info.uid, info.gid, info.uname, info.gname, info.mode = 0, 0, "root", "wheel", 0o755
                with open(name, "rb") as f:
                    tar.addfile(info, f)
                sums[target] = hashlib.md5(open(name, "rb").read()).hexdigest()
        said = guest(a.folder, "cd / && tar xpf - && for f in %s; do mv -f $f.new $f; echo $f $(md5 -q $f); done%s; sync"
                     % (" ".join(sums), "" if a.no_cache else " && update_dyld_shared_cache -force"), new.getvalue(), root=True).decode()
        back = dict(line.split() for line in said.split("\n") if len(line.split()) == 2 and line.startswith("/"))
        for path in paths:
            target = real[path]
            if back.get(target) != sums[target]:
                raise build.Failed(target + " is not in the guest as it was sent")
            print("  %s: %s" % (target, " ".join("%x" % s[0] for s in build.slices(kept + "/" + path.strip("/").replace("/", "_")))))
    except build.Failed as e:
        print("put.py: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
