#!/usr/bin/env python3
"""Joins what metal2vulkan's corpus tools found with the libraries the functions came from.

  sweep.py sets <corpus> <file>                       every function of the harvested libraries, plain or under each planned set
                                                      of function-constant values, for corpus-pipeline --specializations, which
                                                      takes a function once a run: the k-th sets go to <file>.<k>
  sweep.py report <corpus> <lib folder> <profile> [<pipeline output>]
                                                      per library: translated, refused by cause, made into pipelines

<corpus> is the root corpus-harvest and corpus-triage wrote (its .index.sqlite); <lib folder> holds the harvested *.metallib."""
import collections, glob, hashlib, json, os, sqlite3, sys


def rows(corpus):
    return sqlite3.connect(corpus + '/.index.sqlite')


def main():
    db = rows(sys.argv[2])
    if sys.argv[1] == 'sets':
        files = {}
        for (h,) in db.execute("select distinct air_sha256 from source_library_memberships where lib_sha256 not like 'owned%'"):
            plan = db.execute('select plan from specialization_plan where air_sha256=?', (h,)).fetchone()
            sets = json.loads(plan[0]).get('specializations', []) if plan else []
            for k, s in enumerate(sets or [{'kinds': [], 'constants': {}}]):
                if k not in files:
                    files[k] = open('%s.%02d' % (sys.argv[3], k), 'w')
                files[k].write(json.dumps({'row': h, 'set': s}) + '\n')
        return
    lib = {hashlib.sha256(open(p, 'rb').read()).hexdigest(): os.path.basename(p)[:-9] for p in glob.glob(sys.argv[3] + '/*.metallib')}
    fn = {h: (lib[l], s, e) for h, l, s, e in db.execute(
        'select air_sha256, lib_sha256, stage, entry from source_library_memberships join sources using(air_sha256)') if l in lib}
    plain, spec = {}, collections.defaultdict(list)
    for h, oc, k, d in db.execute('select air_sha256, outcome, outcome_key, detail from new_engine_translation_audit where profile=?', sys.argv[4:5]):
        if h in fn:
            plain[h] = (oc, k, d)
    for h, oc, k, d in db.execute('select air_sha256, outcome, outcome_key, detail from specialization_audit where profile=?', sys.argv[4:5]):
        if h in fn:
            spec[h].append((oc, k, d))
    made = collections.defaultdict(collections.Counter)
    if len(sys.argv) > 5:
        for l in open(sys.argv[5], errors='replace'):
            f = l.rstrip('\n').split('\t')
            if len(f) > 4 and f[0].split('/')[0] in fn:
                made[f[0].split('/')[0]][f[3]] += 1
    for name in sorted({v[0] for v in fn.values()}):
        of = [h for h in fn if fn[h][0] == name]
        ok = [h for h in of if (plain[h][0] == 'translated' or spec[h]) and all(x[0] == 'translated' for x in spec[h])
              and (plain[h][0] == 'translated' or plain[h][0] == 'needs_input')]
        sets = sum(len(spec[h]) or 1 for h in of)
        good = sum(sum(x[0] == 'translated' for x in spec[h]) if spec[h] else plain[h][0] == 'translated' for h in of)
        print('%s: %d functions, %d translate under every set tried; %d function/constant sets, %d translate' % (
            name, len(of), len(ok), sets, good))
        why = collections.defaultdict(set)
        for h in set(of) - set(ok):
            for oc, k, d in [plain[h]] * (plain[h][0] != 'translated') + [x for x in spec[h] if x[0] != 'translated']:
                why[oc + ' ' + k].add(fn[h][2])
        for k, v in sorted(why.items(), key=lambda t: -len(t[1])):
            print('    %d %s: %s' % (len(v), k, ' '.join(sorted(v)[:6]) + (' ...' if len(v) > 6 else '')))
        if made:
            c = collections.Counter()
            for h in of:
                c.update(made[h])
            print('    pipelines on the driver:', dict(c), '; functions with none made:', sum('OK' not in made[h] for h in of))


main()
