#!/usr/bin/env python3
"""Compares the names each library of build.py gives with those of Apple's: 10.6.8's x86_64 slice and 10.5.8's ppc64 slice.

Usage: names.py [--arch ppc64] [PATH ...]     PATH: a library's place in the system; without one, every library that is built
Reads work/p38/scan (scan.py made it) and work/p38/build64/out. For each library: the names both have and it lacks, those one
has; "why" gives the reason of names.txt, whose lines are a pattern and a reason. Exits 1 while a name lacks without a reason.
"""
import argparse
import fnmatch
import glob
import gzip
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import build  # noqa: E402
import scan  # noqa: E402

SCAN = build.MAIN + "/work/p38/scan/"


def system(*names):
    files, links = {}, {}
    for name in names:
        for path in sorted(glob.glob(SCAN + name + "/*.jsonl.gz")):
            for line in gzip.open(path, "rt"):
                e = json.loads(line)
                if "m" in e:
                    files[e["p"]] = e["m"]
                elif e["t"] == "l":
                    links[e["p"]] = e.get("lt") or ""
    return files, links


def exported(which, path, arch):
    files, links = which
    for _ in range(20):
        parts = path.split("/")
        for i in range(2, len(parts) + 1):
            q = "/".join(parts[:i])
            if q in links:
                to = links[q]
                to = to if to.startswith("/") else os.path.normpath(os.path.join(os.path.dirname(q), to))
                path = "/".join([to] + parts[i:])
                break
        else:
            break
    for m in files.get(path, []):
        if m["a"] == arch or m["a"].startswith(arch + "7"):
            return set(m.get("x", []))
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--arch", default="ppc64")
    p.add_argument("--all", action="store_true", help="print names that have a reason too")
    p.add_argument("paths", nargs="*")
    a = p.parse_args()
    reasons = []
    for line in open(HERE + "/names.txt"):
        if line.strip() and not line.startswith("#"):
            pattern, reason = line.rstrip("\n").split("\t", 1)
            reasons.append((pattern, reason))
    out = build.WORK + "/out/" + a.arch
    paths = a.paths or sorted(os.path.join(t, f)[len(out):] for t, _, files in os.walk(out) for f in files
                              if f.endswith(".dylib") or ".framework/" in os.path.join(t, f))
    newer, older, bad = system("10A432", "10.6.8-combo"), system("10.5.4", "10.5.8-combo"), 0
    for path in paths:
        own = scan.describe(path, open(out + path, "rb").read())["m"][0]
        mine = set(own.get("x", []))
        for other in own.get("r", []):      # what it hands on from another library counts as its own
            if os.path.exists(out + other):
                mine |= set(scan.describe(other, open(out + other, "rb").read())["m"][0].get("x", []))
        x, q, ppc = exported(newer, path, "x86_64"), exported(older, path, "ppc64"), exported(newer, path, "ppc")
        lacks = (x or set()) | (q or set())
        lacks -= mine
        why, open_ = {}, []
        for n in sorted(lacks):
            r = next((r for pattern, r in reasons if fnmatch.fnmatchcase(n, pattern)), None)
            if not r and ppc is not None and n not in ppc:
                r = "10.6.8's ppc slice does not give it either" + ("; 10.5.8 does" if n in (q or ()) else "")
            if r:
                why.setdefault(r, []).append(n)
            else:
                open_.append(n)
        bad += len(open_)
        both = (x or set()) & (q or set())
        print("%s: %d names; 10.6.8 x86_64 %s, 10.5.8 ppc64 %s; lacks %d, %d of them without a reason"
              % (path, len(mine), len(x) if x is not None else "-", len(q) if q is not None else "-", len(lacks), len(open_)))
        for title, chosen in (("both have", [n for n in open_ if n in both]), ("10.6.8 has", [n for n in open_ if n not in (q or set())]),
                              ("10.5.8 has", [n for n in open_ if n not in (x or set())])):
            if chosen:
                print("  %s (%d): %s" % (title, len(chosen), " ".join(chosen)))
        for r, chosen in why.items():
            print("  %d: %s%s" % (len(chosen), r, ": " + " ".join(chosen) if a.all or len(chosen) <= 6 else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
