#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Normal maps, read at points and filtered (CLOSUREPLAN C8), against the same bumps as real geometry.

    geometry.py OUT [--pbrt punkray] [--spp 256] [--alpha .1] [--rms .15] [--threads N]

A flat metal seen from far away under an even sky (how much light comes back at all: 1 is all of it) and under a sun, from
several angles. The light the whole picture gets, for: the real bumps (light may bounce between them), the map read at
points, the filtered map. With the metal's own facets followed (punkraymicrofacet "walk").
"""
import argparse, os, subprocess
import numpy as np

ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--pbrt', default='punkray')
ap.add_argument('--spp', type=int, default=4)  # (footprints shrink with more samples; the picture has many pixels)
ap.add_argument('--alpha', type=float, default=.1)
ap.add_argument('--rms', type=float, default=.15)
ap.add_argument('--threads', type=int, default=0)
ap.add_argument('--lights', default='sky,0,30,60', help='sky, or the angle of a sun from the normal')
ap.add_argument('--views', default='0,30,60,75,82')
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)

# One tile (1 x 1 units) of smooth noise that repeats: heights at the vertices, and the normals they have.
N = 256
rng = np.random.default_rng(5)
fy, fx = np.meshgrid(np.fft.fftfreq(N) * N, np.fft.fftfreq(N) * N, indexing='ij')
f0 = N / 24
spec = np.fft.fft2(rng.normal(size=(N, N))) * np.exp(-.5 * ((np.hypot(fx, fy) - f0) / (f0 / 3)) ** 2)
h = np.fft.ifft2(spec).real
sx, sy = np.fft.ifft2(2j * np.pi * fx * spec).real, np.fft.ifft2(2j * np.pi * fy * spec).real
k = a.rms / np.sqrt(np.mean(sx ** 2 + sy ** 2) / 2)
h, sx, sy = h * k, sx * k, sy * k
n = np.dstack([-sx, -sy, np.ones_like(sx)])
n /= np.linalg.norm(n, axis=2, keepdims=True)
# The map: row 0 is v = 1, texel centres half a texel from the vertices (which only shifts the tile).
with open(os.path.join(a.out, 'n.pfm'), 'wb') as f:
    f.write(b'PF\n%d %d\n-1\n' % (N, N))
    f.write((n * .5 + .5).astype('<f4').tobytes())  # (a PFM's first row is the lowest: v = 0)
i = np.arange(N + 1)
hh, nn = h[np.ix_(i % N, i % N)], n[np.ix_(i % N, i % N)]
y, x = np.meshgrid(i / N, i / N, indexing='ij')
P = np.dstack([x - .5, y - .5, hh]).reshape(-1, 3)
q = (i[:-1, None] * (N + 1) + i[None, :-1]).ravel()
idx = np.stack([q, q + 1, q + N + 2, q, q + N + 2, q + N + 1], 1)
fmt = lambda v: ' '.join('%.7g' % t for t in np.ravel(v))
TILE = f'Shape "trianglemesh" "integer indices" [{" ".join(map(str, idx.ravel()))}] "point3 P" [{fmt(P)}] "normal N" [{fmt(nn)}]\n'
open(os.path.join(a.out, 'tile.pbrt'), 'w').write(TILE)
R, W = 72, 8  # tiles along the view and across; the picture sees the middle 8 (a pixel: 1/16 of a tile, over 1.5 bumps)
METAL = f'"conductor" "rgb reflectance" [%s] "float roughness" {a.alpha} "bool remaproughness" false "string punkraymicrofacet" "walk"'


def scene(kind, light, view):
    if light == 'sky':
        lights, grey, maxdepth = 'LightSource "infinite" "rgb L" [1 1 1]\n', '.9999 .9999 .9999', 100
    else:
        s = np.radians(light)
        lights = f'LightSource "distant" "rgb L" [100 100 100] "point3 from" [{-np.sin(s)} 0 {np.cos(s)}] "point3 to" [0 0 0] "float punkrayangle" 4\n'
        grey, maxdepth = '.9 .9 .9', 100
    t = np.radians(view)
    look = f'LookAt {60 * np.sin(t)} 0 {60 * np.cos(t)}  0 0 0  0 1 0\n'
    text = f'''{look}Camera "orthographic" "float screenwindow" [-4 4 -4 4]
Sampler "zsobol" "integer pixelsamples" {a.spp * (16 if kind == 'real' else 1)}
Integrator "volpath" "integer maxdepth" {maxdepth}
Film "rgb" "integer xresolution" 128 "integer yresolution" 128 "string filename" "x.pfm"
WorldBegin
{lights}'''
    if kind == 'real':
        text += f'Material {METAL % grey}\nObjectBegin "t"\nInclude "tile.pbrt"\nObjectEnd\n'
        for j in range(-W // 2 - 2, W // 2 + 2):
            for l in range(-R // 2, R // 2):
                text += f'AttributeBegin\nTranslate {l} {j} 0\nObjectInstance "t"\nAttributeEnd\n'
    else:
        filt = '"string punkraynormalfilter" "lean"' if kind == 'lean' else ''
        text += (f'Texture "n" "float" "imagemap" "string filename" "n.pfm" "string encoding" "linear" "string filter" "bilinear"\n'
                 f'Material {METAL % grey} "texture punkraynormalmap" "n" {filt}\n'
                 f'Shape "bilinearmesh" "point3 P" [{-R} {-R} 0 {R} {-R} 0 {-R} {R} 0 {R} {R} 0] "point2 uv" [0 0 {2 * R} 0 0 {2 * R} {2 * R} {2 * R}]\n')
    name = f'{kind}_{light}_{view}'
    open(os.path.join(a.out, name + '.pbrt'), 'w').write(text)
    flags = ['--nthreads', str(a.threads)] if a.threads else []
    r = subprocess.run([a.pbrt, *flags, '--quiet', '--outfile', name + '.pfm', name + '.pbrt'], cwd=a.out, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(name + ' failed:\n' + r.stdout[-1500:] + r.stderr[-1500:])
    with open(os.path.join(a.out, name + '.pfm'), 'rb') as f:
        f.readline(), f.readline(), f.readline()
        im = np.frombuffer(f.read(), '<f4')
    return im.mean(), im.reshape(128, 128, 3)[..., 1]


print(f'{"light":>8} {"view":>5} {"real":>8} {"map":>8} {"filtered":>9}   map/real filtered/real')
for light in [l if l == 'sky' else int(l) for l in a.lights.split(',')]:
    for view in map(int, a.views.split(',')):
        v = [scene(k, light, view)[0] for k in ('real', 'map', 'lean')]
        # (Far off the highlight there is next to nothing to compare.)
        print(f'{light if light == "sky" else "sun %d" % light:>8} {view:5} {v[0]:8.4f} {v[1]:8.4f} {v[2]:9.4f}   {100 * (v[1] / v[0] - 1):+7.1f}% {100 * (v[2] / v[0] - 1):+7.1f}%', flush=True)
