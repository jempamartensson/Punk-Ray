# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Path caches (.prpaths, PERFPLAN P14; format: docs/PATH_CACHE.md): a reader
and an exact, slow reference gather. Only numpy.

  import prpaths
  cache = prpaths.Cache('shot.prpaths')
  rig = [prpaths.Sphere((0, 2, 0), 0.3, cache.white(20)),
         prpaths.Quad((-1, 3, -1), (2, 0, 0), (0, 0, 2), cache.blackbody(3000, 5)),
         prpaths.Dome(cache.white(0.2))]
  image = prpaths.gather(cache, rig)     # (h, w, 3), the film's RGB

A light's contribution is the sum, over the recorded segments that reach it,
of the segment's throughput times the light's radiance: the estimator of a
path tracer without light sampling. It is unbiased, but noisy for small lights.
"""
import json
import multiprocessing
import os
import numpy as np

CAMERA, SURFACE, MEDIUM, PASS, END, ESCAPE, DARK = 0, 1, 2, 3, 4, 5, 16


class Chunk:
    """One chunk's paths. Per path: pixel (n, 2), weight, wavelengths (n, 4, nm),
    invPdf (n, 4), first (index of its first vertex), count. Per vertex: p (world
    space; escape vertices: the direction), type, dark, link, path (its path's
    index), w (nv, 4: throughput of the segment leaving it; 0 for last ones)."""


class Cache:
    def __init__(self, path):
        self.data = np.memmap(path, np.uint8, 'r')
        raw = self.data
        if bytes(raw[:8]) != b'PRPATHS1' or bytes(raw[-8:]) != b'PRPATHS1':
            raise ValueError('%s: not a complete path cache' % path)
        version, n = np.frombuffer(raw[8:16], '<u4')
        if version != 1:
            raise ValueError('%s: path cache version %d' % (path, version))
        self.header = json.loads(bytes(raw[16:16 + n]))
        footer = int(np.frombuffer(raw[-16:-8], '<u8')[0])
        self.footer = json.loads(bytes(raw[footer:-16]))
        i = self.footer['chunkIndexOffset']
        self.offsets = np.frombuffer(raw[i:i + 8 * self.footer['chunkCount']], '<u8')
        self.links = np.array([int(m, 16) for m in self.footer['linkMasks']], np.uint64)
        self.worldFromRender = np.array(self.header['worldFromRender']).reshape(4, 4)
        self.lambdas = np.arange(self.header['lambdaRange'][0], self.header['lambdaRange'][1] + 1)
        self.response = np.array(self.header['outputResponse']).reshape(-1, 3)
        self.illuminant = np.array(self.header['illuminant'])
        self.photopic = np.array(self.header['photopic'])
        x0, y0, x1, y1 = self.header['pixelBounds']
        self.origin, self.shape = (x0, y0), (y1 - y0, x1 - x0)
        # The render's lights: name -> link bit (None: lights everything).
        # None as a whole when the cache doesn't name them.
        named = self.header.get('lights')
        self.lights = None if named is None else {l['name']: l['link'] for l in named}

    def link(self, name):
        """A light's link bit by its name (a USD path), for Light(link=...)."""
        if self.lights is None:
            raise ValueError("this path cache doesn't name its lights")
        return self.lights[name]

    # Light spectra: values per nanometer over self.lambdas.
    def white(self, scale=1):
        """The working space's white: pbrt's "rgb L" [scale scale scale]."""
        return scale * self.illuminant

    def spectrum(self, values, scale=1):
        """Any spectrum at luminance `scale`, as pbrt normalizes "spectrum L"."""
        values = np.asarray(values, float)
        return scale * values / (values * self.photopic).sum()

    def blackbody(self, kelvin, scale=1):
        l = self.lambdas * 1e-9
        return self.spectrum(1 / (l ** 5 * np.expm1(0.0143877688 / (l * kelvin))), scale)

    def __len__(self):
        return len(self.offsets)

    def chunk(self, i):
        raw, at = self.data, int(self.offsets[i])
        magic, n, nv, _ = np.frombuffer(raw[at:at + 16], '<u4')
        if magic != 0x4b435250:
            raise ValueError('bad chunk')
        n, nv = int(n), int(nv)
        box = np.frombuffer(raw[at + 16:at + 40], '<f4').astype(float).reshape(2, 3)
        at += 40

        def take(dtype, count):
            nonlocal at
            size = np.dtype(dtype).itemsize * count
            a = np.frombuffer(raw[at:at + size], dtype)
            at += size
            return a
        c = Chunk()
        q = take('<u8', nv)
        w = take('<f2', 4 * (nv - n)).reshape(-1, 4)
        hi, lo = self.header['lambdaRange'][1], self.header['lambdaRange'][0]
        c.wavelengths = lo + take('<u2', 4 * n).reshape(-1, 4) / 65535. * (hi - lo)
        c.invPdf = take('<f2', 4 * n).reshape(-1, 4).astype(np.float32)
        c.weight = take('<f4', n)
        c.pixel = take('<u2', 2 * n).reshape(-1, 2).astype(int)
        c.count = take('<u2', n).astype(int)
        c.link = take('<u2', nv)
        t = take('u1', nv)
        c.type, c.dark = t & 15, (t & DARK) != 0
        c.first = np.cumsum(c.count) - c.count
        c.path = np.repeat(np.arange(n), c.count)
        last = np.zeros(nv, bool)
        last[c.first + c.count - 1] = True
        c.last = last
        c.w = np.zeros((nv, 4), np.float32)
        c.w[~last] = w
        p = np.stack([(q >> np.uint64(21 * k)) & np.uint64(0x1fffff) for k in range(3)], 1)
        p = box[0] + p.astype(float) / 2097151. * (box[1] - box[0])
        m = self.worldFromRender
        p = p @ m[:3, :3].T + m[:3, 3]
        e = c.type == ESCAPE
        x = (q[e] & np.uint64(0xffffffff)).astype(float) / 4294967295. * 2 - 1
        y = (q[e] >> np.uint64(32)).astype(float) / 4294967295. * 2 - 1
        z = 1 - np.abs(x) - np.abs(y)
        neg = z < 0
        xo, yo = x.copy(), y.copy()
        x[neg] = (1 - np.abs(yo[neg])) * np.where(xo[neg] < 0, -1, 1)
        y[neg] = (1 - np.abs(xo[neg])) * np.where(yo[neg] < 0, -1, 1)
        d = np.stack([x, y, z], 1) @ m[:3, :3].T
        p[e] = d / np.linalg.norm(d, axis=1)[:, None]
        c.p = p
        return c


class Light:
    """link: the light-link bit surfaces need (None: lights everything);
    camera: do camera rays see it? ends: a path that reaches the light's shape
    stops there, as in Punk Ray's renders (USD lights); False: light adds up
    independently of the other lights, as needed to sum one image per light."""
    def __init__(self, spectrum, link=None, camera=True, ends=True):
        self.spectrum, self.link, self.camera, self.ends = spectrum, link, camera, ends

    def hit(self, o, d, t, escape):
        """For segments o + [0, t] d: distance to the shape (inf: not reached)
        and the radiance scale found there (0 on a side that doesn't emit)."""
        raise NotImplementedError


class Dome(Light):
    """Radiance `spectrum` x scale(world directions) from every escape direction."""
    def __init__(self, spectrum, scale=None, **k):
        super().__init__(spectrum, **k)
        self.scale = scale

    def hit(self, o, d, t, escape):
        s = np.zeros(len(o))
        s[escape] = 1 if self.scale is None else self.scale(d[escape])
        return np.full(len(o), np.inf), s


class Sphere(Light):
    """Emits outward."""
    def __init__(self, center, radius, spectrum, **k):
        super().__init__(spectrum, **k)
        self.c, self.r = np.asarray(center, float), radius

    def hit(self, o, d, t, escape):
        f = o - self.c
        b = (f * d).sum(1)
        disc = self.r ** 2 - ((f - b[:, None] * d) ** 2).sum(1)
        r = np.sqrt(np.maximum(disc, 0))
        near, far = -b - r, -b + r
        th = np.where(near > 0, near, far)
        ok = (disc > 0) & (th > 0) & (th < t)
        return np.where(ok, th, np.inf), (ok & (near > 0)).astype(float)


class Quad(Light):
    """corner + [0, 1] a + [0, 1] b; emits toward cross(a, b) (or both ways)."""
    def __init__(self, corner, a, b, spectrum, twosided=False, **k):
        super().__init__(spectrum, **k)
        self.o, self.a, self.b = (np.asarray(v, float) for v in (corner, a, b))
        self.twosided = twosided

    def hit(self, o, d, t, escape):
        n = np.cross(self.a, self.b)
        g = np.linalg.inv(np.array([[self.a @ self.a, self.a @ self.b],
                                    [self.a @ self.b, self.b @ self.b]]))
        dn = d @ n
        with np.errstate(divide='ignore', invalid='ignore'):
            tq = ((self.o - o) @ n) / dn
            h = o + tq[:, None] * d - self.o
            uv = np.stack([h @ self.a, h @ self.b], 1) @ g
            ok = (tq > 0) & (tq < t) & (uv >= 0).all(1) & (uv <= 1).all(1)
        return np.where(ok, tq, np.inf), (ok & (self.twosided | (dn < 0))).astype(float)


def segments(c):
    """The lightable segments: vertex index, origin, unit direction, length
    (inf for escapes), escape flag, and whether it is still the camera ray."""
    i = np.flatnonzero(~c.last & ~c.dark)
    o, e = c.p[i], c.type[i + 1] == ESCAPE
    d = np.where(e[:, None], c.p[i + 1], c.p[i + 1] - o)
    t = np.linalg.norm(d, axis=1)
    ok = t > 0
    i, o, d, t, e = i[ok], o[ok], d[ok] / t[ok, None], t[ok], e[ok]
    t = np.where(e, np.inf, t)
    s = np.cumsum((c.type == SURFACE) | (c.type == MEDIUM))
    base = s[c.first] - ((c.type[c.first] == SURFACE) | (c.type[c.first] == MEDIUM))
    return i, o, d, t, e, (s - base[c.path])[i] == 0


def _gather_chunk(cache, lights, k):
    """One chunk's sums: (pixels, 3) per light, and the pixels' weights."""
    h, w = cache.shape
    sums = np.zeros((len(lights), h * w, 3))
    c = cache.chunk(k)
    pix = (c.pixel[:, 1] - cache.origin[1]) * w + c.pixel[:, 0] - cache.origin[0]
    weights = np.bincount(pix, c.weight, h * w)
    i, o, d, t, e, cam = segments(c)
    mask = cache.links[c.link[i]]
    # Where the light shapes end the paths: per segment the nearest one, and
    # per path the first segment that reaches one.
    hits, stop = [], np.full(len(i), np.inf)
    for light in lights:
        th, s = light.hit(o, d, t, e)
        if not light.camera:
            th, s = np.where(cam, np.inf, th), np.where(cam, 0, s)
        hits.append((th, s))
        if light.ends:
            stop = np.minimum(stop, th)
    ended = np.cumsum(np.isfinite(stop)) - np.isfinite(stop)  # before this one
    seg_path = c.path[i]
    first = np.searchsorted(seg_path, seg_path)
    alive = ended == ended[first]
    for light, j in zip(lights, range(len(lights))):
        th, s = hits[j]
        s = s * (alive & ((th <= stop) & ~(np.isinf(th) & np.isfinite(stop))))
        if light.link is not None:
            s[~cam & ((mask >> np.uint64(light.link)) & np.uint64(1) == 0)] = 0
        on = np.flatnonzero(s)
        if not len(on):
            continue
        p = c.path[i[on]]
        l = c.wavelengths[p]
        f = s[on, None] * c.w[i[on]] * c.invPdf[p] / 4 * c.weight[p, None]
        f = f * np.interp(l, cache.lambdas, light.spectrum)
        for ch in range(3):
            v = (f * np.interp(l, cache.lambdas, cache.response[:, ch])).sum(1)
            sums[j, :, ch] += np.bincount(pix[p], v, h * w)
    return sums, weights


def _work(k):
    return _gather_chunk(*_job, k)


def gather(cache, lights, per_light=False, workers=None):
    """The image lit by `lights`, in the film's output RGB (per_light: a list
    of images, which sum to it). workers: processes (default: one per core)."""
    global _job
    h, w = cache.shape
    sums, weights = np.zeros((len(lights), h * w, 3)), np.zeros(h * w)
    workers = min(workers or os.cpu_count(), len(cache))
    _job = (cache, lights)  # (the workers are forked: they share it)
    pool = multiprocessing.get_context('fork').Pool(workers) if workers > 1 else None
    for a, b in (pool.imap_unordered if pool else map)(_work, range(len(cache))):
        sums += a
        weights += b
    if pool:
        pool.close()
        pool.join()
    img = (sums / np.maximum(weights, 1e-30)[None, :, None]).reshape(len(lights), h, w, 3)
    return list(img) if per_light else img.sum(0)
