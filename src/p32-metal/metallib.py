#!/usr/bin/env python3
"""Lists a Metal shader library (metallib): functions, stages, function constants, AIR and language version.

  metallib.py list <library>...            one summary line a library
  metallib.py table <library>              one line a function, tab-separated
  metallib.py air <library> <file>         the AIR slice of a library that also holds GPU code, to a file

The format follows the notes of metal2vulkan's crates/metal2vulkan-air/src/container/mtlb.rs (eea7bd5a): a header of 0x58
bytes, a function list of tagged entries, metadata records of the same kind. A library for several GPUs is a universal file;
its slice of CPU type 0x01000017 holds the AIR."""
import collections, hashlib, struct, sys

STAGES = 'vertex fragment kernel exported visible extern intersection mesh object'.split()


def air_slice(d):
    if d[:4] not in (b'\xcb\xfe\xba\xbe', b'\xca\xfe\xba\xbe'):
        return d
    for i in range(struct.unpack('>I', d[4:8])[0]):
        cpu, sub, off, size, _ = struct.unpack_from('>5I', d, 8 + 20 * i)
        if cpu == 0x01000017:
            return d[off:off + size]
    return b''


def tags(d, o):
    while d[o:o + 4] != b'ENDT':
        n = struct.unpack_from('<H', d, o + 4)[0]
        yield d[o:o + 4].decode(), d[o + 6:o + 6 + n]
        o += 6 + n


def functions(d):
    fo, _, po, _, _, _, bo, _ = struct.unpack_from('<8Q', d, 0x18)
    count, o = struct.unpack_from('<I', d, fo)[0], fo + 4
    for _ in range(count):
        t = dict(tags(d, o + 4))
        p, _, b = struct.unpack('<3Q', t['OFFT'])
        size = struct.unpack('<Q', t['MDSZ'])[0]
        v = struct.unpack('<4H', t['VERS'])
        md = dict(tags(d, po + p + 4))
        cs, c = [], md.get('CNST', b'\0\0')
        i = 2
        for _ in range(struct.unpack_from('<H', c)[0]):
            e = c.index(b'\0', i)
            cs.append((c[i:e].decode(), c[e + 1], struct.unpack_from('<H', c, e + 2)[0]))
            i = e + 5
        k = t['TYPE'][0]
        yield (t['NAME'].rstrip(b'\0').decode(), STAGES[k] if k < len(STAGES) else str(k), '%d.%d' % v[:2], '%d.%d' % v[2:],
               t['HASH'].hex(), size, cs, bo + b)
        o += struct.unpack_from('<I', d, o)[0]


def main():
    if sys.argv[1] == 'air':
        open(sys.argv[3], 'wb').write(air_slice(open(sys.argv[2], 'rb').read()))
        return
    if sys.argv[1] == 'table':
        for n, s, a, l, h, z, c, _ in functions(air_slice(open(sys.argv[2], 'rb').read())):
            print(n, s, a, l, z, h[:16], ' '.join('%s:%d@%d' % x for x in c), sep='\t')
        return
    for p in sys.argv[2:]:
        d = air_slice(open(p, 'rb').read())
        if d[:4] != b'MTLB':
            print(p, 'no AIR slice')
            continue
        f = list(functions(d))
        st = collections.Counter(x[1] for x in f)
        withc = [x for x in f if x[6]]
        print('%s: format %d.%d, AIR bytes %d, sha256 %s; %d functions, %d different modules: %s; AIR %s, Metal language %s; '
              '%d functions take constants, %d constant names' % (
                  p, *struct.unpack_from('<2H', d, 6), len(d), hashlib.sha256(d).hexdigest()[:16], len(f), len({x[4] for x in f}),
                  ', '.join('%d %s' % (n, s) for s, n in sorted(st.items())),
                  '/'.join(sorted({x[2] for x in f})), '/'.join(sorted({x[3] for x in f})), len(withc),
                  len({c for x in f for c in x[6]})))


main()
