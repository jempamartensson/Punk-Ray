# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Gathers each recording's rig (the lights of make_scenes.py) and compares it
with the normal render: means per channel, and z = the difference of the means
in standard errors (from the pixels' spread)."""
import os
import sys
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/pathcache'))
import prpaths


def rd(n):
    with open(n + '.pfm', 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)[::-1].astype(float)


os.chdir(sys.argv[1])
bad = 0
for name in sys.argv[2:] or ('sphere', 'quad', 'dome', 'rig', 'fog', 'grid', 'overlap', 'link', 'disperse', 'walk'):
    c = prpaths.Cache(name + '.prpaths')
    linked = name == 'link'
    # (the names make_scenes.py gives; without them a cache says so)
    named = c.lights == ({'/rig/key "a"': 0, '/rig/rect': 1, '/rig/dome': None} if linked else None)
    sphere = prpaths.Sphere((-1.2, 2.4, -0.5), 0.5, c.white(12),
                            link=c.link('/rig/key "a"') if linked else None)
    quad = prpaths.Quad((0.6, 2.8, -1), (1.6, 0, 0), (0, 0, 2), c.blackbody(3000, 6),
                        link=c.link('/rig/rect') if linked else None)
    dome = prpaths.Dome(c.white(0.5))
    rig = {'sphere': [sphere], 'quad': [quad], 'dome': [dome], 'link': [sphere, quad],
           'disperse': [dome, sphere]}.get(name, [dome, sphere, quad])
    g, r = prpaths.gather(c, rig), rd(name)
    m = r.max(2) < 4  # (pixels that see a light leave little else to compare)
    d = (g - r)[m]
    z = d.mean(0) / (d.std(0) / np.sqrt(len(d)))
    ratio = g[m].mean(0) / r[m].mean(0)
    ok = named and (np.abs(z) < 4).all() and (np.abs(ratio - 1) < 0.03).all()
    bad += not ok
    f = c.footer
    print('%-9s rgb %s  z %s  median |d|/mean %.3f  %s vertices/path, %.1f bytes/path  %s' % (
        name, ' '.join('%.4f' % x for x in ratio), ' '.join('%+.1f' % x for x in z),
        np.median(np.abs(d)) / r[m].mean(), '%.2f' % (f['vertices'] / f['paths']),
        os.path.getsize(name + '.prpaths') / f['paths'], 'ok' if ok else 'DIFFERS'))
sys.exit(bad > 0)
