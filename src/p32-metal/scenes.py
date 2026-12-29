#!/usr/bin/env python3
"""Writes the scenes that draw the same on Metal (metal_draw.m) and on Vulkan (draw/), and compares their images.

  scenes.py write <folder> <lib folder>        one <name>.json a scene, its textures beside it
  scenes.py compare <folder>                   <name>.metal.raw against <name>.vulkan.raw: greatest and mean difference

The scenes draw shaders of SkyLight and QuartzCore of macOS 27.2.1 with a vertex function whose outputs they take (the varyings'
names in the AIR agree); arguments and their places are those the AIR's metadata names. The image is BGRA8Unorm, 256 by 256."""
import json, math, os, struct, sys
import numpy as np

SIZE = 256


def mat(*rows):
    """A float4x4 of these rows, as Metal keeps it (by columns)."""
    return struct.pack('<16f', *(rows[r][c] for c in range(4) for r in range(4))).hex()


def turned(deg, scale=0.8, persp=0.0):
    a = math.radians(deg)
    c, s = math.cos(a) * scale, math.sin(a) * scale
    return mat((c, -s, 0, 0.03), (s, c, 0, -0.05), (0, 0, 1, 0), (persp, persp / 2, 0, 1))


def f(*v):
    return struct.pack('<%df' % len(v), *v).hex()


def flat(m):
    return struct.pack('<16f', *(m if isinstance(m, tuple) else ())).hex()


ORTHO = mat((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1))
CORNERS = ((-1, -1), (1, -1), (-1, 1), (1, 1))
UV = ((0, 1), (1, 1), (0, 0), (1, 0))


def constants(on, n):
    return [[i, 'Bool', '01' if i in on else '00'] for i in n]


def picture(n):
    """A test picture: smooth colour, hard edges, thin lines, and an alpha that is not 1 everywhere (premultiplied)."""
    y, x = np.mgrid[0:n, 0:n] / n
    r, g, b = x, y, 0.5 + 0.5 * np.sin(12 * x + 7 * y)
    a = np.where((x - .5) ** 2 + (y - .5) ** 2 < .2, 1.0, 0.6)
    line = ((np.arange(n)[:, None] + 2 * np.arange(n)[None, :]) % 16) == 0
    r, g, b = (np.where(line, 1 - c, c) for c in (r, g, b))
    return (np.stack([b * a, g * a, r * a, a], -1) * 255 + .5).astype(np.uint8)


def distance(n):
    """A rounded square in 16-bit floats: its signed distance and the direction to the edge; the same as a map of 0 to 1."""
    y, x = (np.mgrid[0:n, 0:n] + .5) / n - .5
    qx, qy = np.abs(x) - .25, np.abs(y) - .25
    d = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - .1
    gy, gx = np.gradient(d)
    l = np.maximum(np.hypot(gx, gy), 1e-6)
    one = np.ones_like(d)
    return (np.stack([d, gx / l, gy / l, one], -1).astype(np.float16),
            np.stack([np.clip(.5 - d, 0, 1), gx / l * .5 + .5, gy / l * .5 + .5, one], -1).astype(np.float16))


def gauss(n, s):
    w = [math.exp(-i * i / (2 * s * s)) for i in range(n)]
    t = w[0] + 2 * sum(w[1:])
    return [v / t for v in w]


def scenes():
    sky, qc = 'SkyLight', 'QuartzCore'
    pos2uv = lambda extra=(): ''.join(f(*c, *u, *extra) for c, u in zip(CORNERS, UV))
    vb2 = {'stride': 16, 'attributes': [[0, 'Float2', 0], [1, 'Float2', 8]]}
    std = lambda o=0: ''.join(f(*c, 0, 1, *(v + o for v in u), *u, 1, 1, 1, 1) for c, u in zip(CORNERS, UV))
    vq = {'stride': 48, 'attributes': [[0, 'Float4', 0], [1, 'Float2', 16], [2, 'Float2', 24], [3, 'Float4', 32]]}
    g = gauss(8, 3.2)
    yield dict(name='sky_color', library=sky, vertex='SimpleColorVertex', fragment='SimpleColorFragment',
               layout={'stride': 24, 'attributes': [[0, 'Float4', 0], [1, 'Float2', 16]]},
               vertices=''.join(f(*c, *p) for c, p in zip(((1, 0, 0, 1), (0, 1, 0, 1), (0, 0, 1, 1), (.4, .4, .4, .5)), CORNERS)),
               vertex_buffers={'1': turned(17, persp=.25)})
    yield dict(name='sky_composite', library=sky, vertex='UberCompositeVertex', fragment='UberCompositeFragment',
               vertex_constants=constants((), (8,)),
               constants=constants((0, 1, 4), (*range(12), 16, 17)),
               layout={'stride': 20, 'attributes': [[0, 'Float2', 0], [1, 'Float2', 8], [2, 'Float', 16]]},
               vertices=pos2uv((1.0,)), vertex_buffers={'1': turned(-11)}, fragment_buffers={'0': f(0.15, 0.8, 1.0)},
               textures={'0': 'picture'}, samplers={'0': 'Linear'})
    yield dict(name='sky_lanczos', library=sky, vertex='SimpleVertex', fragment='UberResampleLanczosFragmentBGRA',
               constants=constants((13,), (6, 7, 12, 13, 14, 15)), layout=vb2, vertices=pos2uv(),
               vertex_buffers={'1': turned(0, .5)}, fragment_buffers={'4': f(1.0, 0, 2.0 / 128, 2.0 / 128)},
               textures={'0': 'picture'}, samplers={'0': 'Linear'})
    yield dict(name='sky_shadow', library=sky, vertex='SimpleVertexShadow', fragment='ShadowHorizontalBlurFragment',
               constants=constants((0, 3, 6, 16, 48), range(52)), layout=vb2, vertices=pos2uv(), vertex_buffers={'1': ORTHO},
               fragment_buffers={'1': struct.pack('<3i3f2f4f4f', 2, 0, 1, .7, .5, .25, 0, 0, .1, .2, .3, .6, 0, 0, 0, 0).hex(),
                                 '2': f(*(v for i in range(16) for v in (g[i % 8], i + .5))),
                                 '3': f(*(v for i in range(16) for v in (g[i % 8], i + .5)))},
               textures={'0': 'picture'})
    yield dict(name='qc_conic', library=qc, vertex='std_vert2_lpf', fragment='conic_shading_frag_lpf', targets=2,
               layout=vq, vertices=std(-.5), vertex_buffers={'2': turned(0, .95)},
               fragment_buffers={'1': f(1.0, 0.1, 0.5, 2.0), '5': f(0.06)}, textures={'3': 'ramp', '9': 'picture'}, samplers={'0': 'Linear'})
    yield dict(name='qc_blur', library=qc, vertex='downsample_blur_vert_lpf', fragment='narrow_blur_15_frag_lpf',
               layout=vq, vertices=std(), vertex_buffers={'2': ORTHO, '3': f(1, 1, 0, 0)},
               fragment_buffers={'1': f(*(v for i in range(8) for v in ((2 * i + .5) / 128, 0)), *g, 1.0, 0, 0, 0), '6': f(1.0)},
               textures={'3': 'picture'}, samplers={'0': 'Linear'})
    yield dict(name='qc_displace', library=qc, vertex='variable_blur_vert_lpf', fragment='displacement_map_lpf',
               layout=vq, vertices=std(), vertex_buffers={'2': ORTHO, '3': f(1, 1, 0, 0, 1, 1, 0, 0)},
               fragment_buffers={'1': f(.12, 0, 0, .12, 1, 1, -.06, -.06), '6': f(1.0)}, textures={'3': 'picture', '4': 'map'})
    yield dict(name='qc_glass', library=qc, vertex='variable_blur_vert_lpf', fragment='glass_foreground_lpf',
               layout=vq, vertices=std(), vertex_buffers={'2': ORTHO, '3': f(1, 1, 0, 0, 1, 1, 0, 0)},
               fragment_buffers={'1': f(1, 0, 0, 1, -.08, 6, 0, .03, 6, 0, 1, 0, -.3, 0, 0, 1, 1, 0, 0, 0), '6': f(1.0)},
               textures={'3': 'picture', '4': 'distance'})


def main():
    d = sys.argv[2]
    if sys.argv[1] == 'write':
        os.makedirs(d, exist_ok=True)
        ramp = np.zeros((1, 256, 4), np.uint8)
        t = np.arange(256) / 255
        for k, c in enumerate((t, 1 - t, np.abs(2 * t - 1))):
            ramp[0, :, k] = c * 255 + .5
        ramp[..., 3] = 255
        sdf, field = distance(128)
        tex = {'picture': (picture(128), 'BGRA8Unorm'), 'distance': (sdf, 'RGBA16Float'), 'map': (field, 'RGBA16Float'),
               'ramp': (ramp, 'BGRA8Unorm')}
        for n, (a, _) in tex.items():
            a.tofile(d + '/%s.bin' % n)
        for s in scenes():
            s['library'] = os.path.abspath(sys.argv[3]) + '/%s.metallib' % s['library']
            s['size'] = SIZE
            s['textures'] = {k: {'file': os.path.abspath(d) + '/%s.bin' % v, 'width': tex[v][0].shape[1], 'height': tex[v][0].shape[0],
                                 'format': tex[v][1], 'row': tex[v][0].shape[1] * tex[v][0].itemsize * 4}
                             for k, v in s.get('textures', {}).items()}
            for k in ('constants', 'vertex_constants'):
                s.setdefault(k, [])
            for k in ('fragment_buffers', 'samplers'):
                s.setdefault(k, {})
            s.setdefault('targets', 1)
            json.dump(s, open(d + '/%s.json' % s['name'], 'w'), indent=1)
            print(d + '/%s.json' % s['name'])
        return
    bad = 0
    for s in scenes():
        a, b = (np.fromfile(d + '/%s.%s.raw' % (s['name'], k), np.uint8).reshape(SIZE, SIZE, 4).astype(int) for k in ('metal', 'vulkan'))
        e = np.abs(a - b)
        w = e.max(-1)
        print('%-14s greatest %3d of 255, mean %.4f; pixels that differ %5.2f %%, by more than 1: %d, by more than 4: %d of %d; '
              'drawn %d %%, colours %d' % (s['name'], e.max(), e.mean(), 100 * (w > 0).mean(), (w > 1).sum(), (w > 4).sum(), w.size,
                                           100 * (a.max(-1) > 0).mean(), len(np.unique(a.reshape(-1, 4), axis=0))))


main()
