# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Whose diffuse limit counts when objects have their own (PERFPLAN P13.5)? The closed diffuse sphere of
karma_scenes.py in two halves, seen (S) and unseen (U), also in a mirror; against four possible rules.

  karma_objects.py write <dir>      the stages; render each with husk -R BRAY_HdKarma -s /Render/r -f 1
  karma_objects.py report <dir>     (hython) the table
  karma_objects.py compare <dir> <dir>   (hython) Punk Ray's against Karma's (karma.sh)"""
import math
import os
import runpy
import sys
from functools import lru_cache

HALVES = [(0, 0), (3, 3), (0, 3), (3, 0), (1, 3), (3, 1), (1, 2), (2, 1)]
MIRROR = [(0, 0), (3, 3), (0, 3), (3, 0)]  # mirror, sphere
LIMIT = 'float primvars:karma:object:diffuselimit=%d'


def write(out):
    os.makedirs(out, exist_ok=True)
    sys.argv = ['karma_scenes.py', out, '4096']
    g = runpy.run_path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'karma_scenes.py'))
    for f in os.listdir(out):  # its own stages
        if f.endswith('.usda'):
            os.remove(os.path.join(out, f))

    def half(name, seen, limit, n=48, m=96, r=2.0):
        p = [(round(r * math.sin(math.pi * i / n) * math.cos(2 * math.pi * j / m), 5),
              round(r * math.cos(math.pi * i / n), 5),
              round(r * math.sin(math.pi * i / n) * math.sin(2 * math.pi * j / m), 5))
             for i in range(n + 1) for j in range(m)]
        js = range(m // 2, m) if seen else range(m // 2)
        f = [k for i in range(n) for j in js
             for k in (i * m + j, i * m + (j + 1) % m, (i + 1) * m + (j + 1) % m, (i + 1) * m + j)]
        return g['MESH'] % (name, 1, [4] * (n * m // 2), f, p, LIMIT % limit)

    def sphere(s, u):
        return half('a', True, s) + half('b', False, u)
    for s, u in HALVES:
        g['stage']('halves_%d_%d' % (s, u), g['DIFFUSE'], sphere(s, u), dict(diffuse=5))
    c, t, h = math.cos(math.radians(30)), math.sin(math.radians(30)), 0.06
    p = [(round(x * c, 5), y, round(0.9 - x * t, 5)) for x, y in ((-h, -h), (h, -h), (h, h), (-h, h))]
    for a, s in MIRROR:
        plate = (g['MESH'] % ('plate', 1, [4], [0, 1, 2, 3], p, LIMIT % a)).replace('</W/m>', '</W/mm>')
        plate += '''def Material "mm"{
token outputs:mtlx:surface.connect=</W/mm/s.outputs:out>
def Shader "s"{
uniform token info:id="ND_standard_surface_surfaceshader"
float inputs:base=1
color3f inputs:base_color=(1,1,1)
float inputs:metalness=1
float inputs:specular_roughness=0
token outputs:out
}
}
'''
        g['stage']('mirror_%d_%d' % (a, s), g['DIFFUSE'], sphere(s, s) + plate, dict(diffuse=5))


def rule(kind, lim):
    """The seen half's brightness over direct light alone; c: diffuse bounces so far."""
    @lru_cache(None)
    def seen(x, c, least):
        least = min(least, lim[x])
        n = {'own': lim[x], 'first': lim[0], 'smallest': least}[kind]
        return 1 + (0.25 * (seen(0, c + 1, least) + seen(1, c + 1, least)) if c < n else 0)
    return seen(0, 0, 99)


def mean_of(out, n):
    import OpenImageIO as oiio
    b = oiio.ImageBuf(os.path.join(out, n + '.exr'))
    if b.has_error or not b.spec().width:
        sys.exit('FAIL  no image %s: %s' % (n, b.geterror()))
    return float(b.get_pixels(oiio.FLOAT)[10:22, 10:22, :3].mean())


def compare(ours, karmas):
    bad = 0
    for kind, what, cases in (('halves', 'seen %d, unseen %d', HALVES), ('mirror', 'mirror %d, sphere %d', MIRROR)):
        for c in cases:
            n = '%s_%d_%d' % ((kind,) + c)
            a, b = mean_of(ours, n), mean_of(karmas, n)
            ok = abs(a / b - 1) < 0.005
            bad += not ok
            print('%s  objects, %s: Punk Ray %.4f, Karma %.4f' % ('PASS' if ok else 'FAIL', what % c, a, b))
    sys.exit(bad > 0)


def report(out):
    def mean(n):
        return mean_of(out, n)
    print('S U  measured      own    first smallest')
    for s, u in HALVES[1:]:
        print('%d %d  %8.4f' % (s, u, mean('halves_%d_%d' % (s, u)) / mean('halves_0_0')) +
              ''.join(' %8.4f' % rule(k, (s, u)) for k in ('own', 'first', 'smallest')))
    print('mirror, sphere')
    for a, s in MIRROR[1:]:
        print('%d %d  %8.4f' % (a, s, mean('mirror_%d_%d' % (a, s)) / mean('mirror_0_0')))


if __name__ == '__main__':
    {'write': write, 'report': report, 'compare': compare}[sys.argv[1]](*sys.argv[2:])
