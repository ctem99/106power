#!/usr/bin/env python3
"""Reads one image out of a dyld shared cache (macOS 26, 27; arm64e and x86_64) and disassembles its functions.

  dsc.py <cache> <image path suffix> segments
  dsc.py <cache> <image path suffix> dis <symbol | 0xaddress> [<instructions>]
  dsc.py <cache> <image path suffix> find <hex bytes, .. for any byte>      hits in __TEXT, with the function before each
  dsc.py <cache> <image path suffix> dump <file>                            every function, to a file

<cache> is the first file, e.g. .../dyld_shared_cache_x86_64; its numbered parts are found beside it. Offsets are printed as
__TEXT +0x..., which is also the offset from the image's mach header. Needs capstone. Layout: dyld-1378
include/mach-o/dyld_cache_format.h."""
import bisect, glob, mmap, re, struct, sys
import capstone


class Cache:
    def __init__(self, path):
        self.maps = []
        self.files = {}
        for f in sorted(p for p in glob.glob(path + '*') if re.fullmatch(re.escape(path) + r'(\.\d+(\.\w+)?|\.symbols)?', p)):
            h = open(f, 'rb')
            m = mmap.mmap(h.fileno(), 0, access=mmap.ACCESS_READ)
            self.files[f] = m
            if f.endswith('.symbols'):
                continue
            off, n = struct.unpack_from('<2I', m, 16)
            for i in range(n):
                a, s, o = struct.unpack_from('<3Q', m, off + 32 * i)
                self.maps.append((a, s, o, m))
        self.maps.sort(key=lambda t: t[0])
        self.starts = [t[0] for t in self.maps]
        self.main = m = self.files[path]
        self.base = self.maps[0][0]
        off, n = struct.unpack_from('<2I', m, 0x1c0)
        self.images = []
        for i in range(n):
            a = struct.unpack_from('<Q', m, off + 32 * i)[0]
            p = struct.unpack_from('<I', m, off + 32 * i + 24)[0]
            self.images.append((a, m[p:m.find(b'\0', p)].decode()))
        self.sym = next((v for k, v in self.files.items() if k.endswith('.symbols')), None)

    def read(self, a, n):
        i = bisect.bisect_right(self.starts, a) - 1
        s, z, o, m = self.maps[i]
        if not s <= a < s + z:
            raise ValueError(hex(a))
        return m[o + a - s:o + a - s + n]


    def name(self, a):
        """The symbol at an address, whichever image it is in."""
        if not hasattr(self, 'order'):
            self.order, self.loaded = sorted(self.images), {}
        i = bisect.bisect_right(self.order, (a, '~')) - 1
        if i < 0:
            return None
        at, p = self.order[i]
        if p not in self.loaded:
            self.loaded[p] = Image(self, p)
        return self.loaded[p].names.get(a)


class Image:
    def __init__(self, c, suffix):
        self.c = c
        self.at, self.path = next((a, p) for a, p in c.images if p.endswith(suffix))
        h = c.read(self.at, 32)
        self.cpu = struct.unpack_from('<I', h, 4)[0]
        ncmds, size = struct.unpack_from('<2I', h, 16)
        lc = c.read(self.at + 32, size)
        self.segs, self.sects, o = {}, [], 0
        starts = symtab = None
        for _ in range(ncmds):
            cmd, z = struct.unpack_from('<2I', lc, o)
            if cmd == 0x19:
                name = lc[o + 8:o + 24].rstrip(b'\0').decode()
                a, vs, fo, fs = struct.unpack_from('<4Q', lc, o + 24)
                self.segs[name] = (a, vs, fo)
                for k in range(struct.unpack_from('<I', lc, o + 64)[0]):
                    q = o + 72 + 80 * k
                    self.sects.append((name, lc[q:q + 16].rstrip(b'\0').decode(), *struct.unpack_from('<2Q', lc, q + 32)))
            elif cmd == 2:
                symtab = struct.unpack_from('<4I', lc, o + 8)
            elif cmd == 0x26:
                starts = struct.unpack_from('<2I', lc, o + 8)
            o += z
        le = self.segs['__LINKEDIT']
        self.names = {}

        def add(tab, strs, n):
            for i in range(n):
                sx, ty, se, de, v = struct.unpack_from('<IBBHQ', tab, 16 * i)
                if ty & 0xe0 or (ty & 0xe) != 0xe:
                    continue
                e = strs.find(b'\0', sx)
                s = strs[sx:e].decode(errors='replace')
                if s and s != '<redacted>':
                    self.names[v] = s
        if symtab:
            so, sn, to, tz = symtab
            add(c.read(le[0] + so - le[2], 16 * sn), c.read(le[0] + to - le[2], tz), sn)
        if c.sym:
            lo = struct.unpack_from('<Q', c.sym, 72)[0]
            no, nn, sto, stz, eo, en = struct.unpack_from('<6I', c.sym, lo)
            for i in range(en):
                d, st, cnt = struct.unpack_from('<Q2I', c.sym, lo + eo + 16 * i)
                if d == self.at - c.base:
                    add(c.sym[lo + no + 16 * st:lo + no + 16 * (st + cnt)], c.sym[lo + sto:lo + sto + stz], cnt)
        self.funcs = []
        if starts:
            b = c.read(le[0] + starts[0] - le[2], starts[1])
            a, i = self.at, 0
            while i < len(b):
                v = s = 0
                while True:
                    x = b[i]; i += 1
                    v |= (x & 127) << s; s += 7
                    if not x & 128:
                        break
                if not v:
                    break
                a += v
                self.funcs.append(a)
        self.byname = {v: k for k, v in self.names.items()}

    def func(self, a):
        i = bisect.bisect_right(self.funcs, a) - 1
        f = self.funcs[i]
        end = self.funcs[i + 1] if i + 1 < len(self.funcs) else f + 4096
        return f, end

    def label(self, a):
        if a in self.names:
            return self.names[a]
        if self.funcs and self.funcs[0] <= a < self.segs['__TEXT'][0] + self.segs['__TEXT'][1]:
            f, _ = self.func(a)
            if f == a:
                return 'sub_%x' % (a - self.at)
        for s, n, b, z in self.sects:
            if b <= a < b + z:
                if 'stubs' in n:
                    return self.far(a)
                if n == '__cstring' or n.endswith('methname') or n == '__oslogstring':
                    t = self.c.read(a, 160)
                    return repr(t[:t.find(b'\0')].decode(errors='replace'))
                return '%s,%s+0x%x' % (s, n, a - b)
        return None

    def dis(self, a, end):
        if self.cpu == 0x01000007:
            md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
            md.syntax = capstone.CS_OPT_SYNTAX_ATT
        else:
            md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        code = self.c.read(a, end - a)
        page = {}
        out = []
        for i in md.disasm(code, a):
            note = ''
            t = re.search(r'(-?0x[0-9a-f]+)\(%rip\)', i.op_str)
            if t:
                note = self.label(i.address + i.size + int(t[1], 16))
                note = note or hex(i.address + i.size + int(t[1], 16))
            elif re.match(r'(j|call|(bl?|cbn?z|tbn?z)$|b\.)', i.mnemonic):
                t = re.search(r'#?(0x[0-9a-f]+)$', i.op_str)
                if t:
                    v = int(t[1], 16)
                    note = self.names.get(v) or ('+0x%x' % (v - a) if a <= v < end else self.label(v) or self.far(v))
            elif i.mnemonic == 'adrp':
                r, v = i.op_str.split(', #')
                page[r] = int(v, 16)
            else:
                t = re.match(r'(?:\w+), \[?(x\d+), #(0x[0-9a-f]+)', i.op_str)
                if t and t[1] in page:
                    note = self.label(page[t[1]] + int(t[2], 16)) or ''
            out.append('+0x%-6x %-24s %-9s %s%s' % (i.address - self.at, i.bytes.hex(), i.mnemonic, i.op_str, '   ; ' + note if note else ''))
        return out

    def far(self, v):
        """The name of what a call outside the image reaches, through one stub if there is one."""
        c, seen = self.c, 0
        while seen < 4:
            n = c.name(v)
            if n:
                return n
            seen += 1
            try:
                b = c.read(v, 16)
            except ValueError:
                break
            if self.cpu == 0x01000007:
                if b[:2] != b'\xff\x25':
                    break
                v = struct.unpack('<Q', c.read(v + 6 + struct.unpack_from('<i', b, 2)[0], 8))[0] & 0xffffffffff
                v += c.base if v < c.base else 0
                continue
            w = struct.unpack('<4I', b)
            if w[0] & 0x9f000000 != 0x90000000:
                break
            t = (w[0] >> 29 & 3) | (w[0] >> 5 & 0x7ffff) << 2
            t = (v & ~4095) + ((t - (1 << 21) if t >> 20 else t) << 12)
            if w[1] & 0xffc00000 == 0x91000000:                 # add: the slot, or the function itself
                t += w[1] >> 10 & 0xfff
                if w[2] & 0xffc00000 != 0xf9400000:
                    v = t
                    continue
                t += (w[2] >> 10 & 0xfff) * 8
            elif w[1] & 0xffc00000 == 0xf9400000:
                t += (w[1] >> 10 & 0xfff) * 8
            else:
                break
            v = c.base + (struct.unpack('<Q', c.read(t, 8))[0] & 0x3ffffffff)
        return hex(v)


def main():
    im = Image(Cache(sys.argv[1]), sys.argv[2])
    what = sys.argv[3]
    if what == 'segments':
        print(im.path, hex(im.at), 'cpu', hex(im.cpu), len(im.funcs), 'functions', len(im.names), 'names')
        for s in im.sects:
            print('  %s,%s +0x%x %d' % (s[0], s[1], s[2] - im.at, s[3]))
    elif what == 'dis':
        a = int(sys.argv[4], 16) if sys.argv[4].startswith('0x') else im.byname[sys.argv[4]]
        if a < im.at:
            a += im.at
        f, e = im.func(a)
        n = int(sys.argv[5]) if len(sys.argv) > 5 else 10**9
        print(im.names.get(f, 'sub_%x' % (f - im.at)), '+0x%x' % (f - im.at), 'to +0x%x' % (e - im.at))
        for l in im.dis(f, e)[:n]:
            print(l)
    elif what == 'find':
        h = sys.argv[4]
        pat = b''.join(b'.' if h[i:i + 2] == '..' else re.escape(bytes.fromhex(h[i:i + 2])) for i in range(0, len(h), 2))
        a, z, _ = im.segs['__TEXT']
        for m in re.finditer(pat, im.c.read(a, z), re.S):
            f, _ = im.func(a + m.start())
            print('+0x%x in %s (+0x%x)' % (a + m.start() - im.at, im.names.get(f, 'sub_%x' % (f - im.at)), f - im.at))
    elif what == 'dump':
        with open(sys.argv[4], 'w') as o:
            for f in im.funcs:
                f, e = im.func(f)
                print('%s:' % im.names.get(f, 'sub_%x' % (f - im.at)), '+0x%x' % (f - im.at), file=o)
                print('\n'.join(im.dis(f, e)), file=o)


main()
