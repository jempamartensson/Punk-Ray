# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""husk.sh: gathers each frame's recording with husk_scene.py's lights and
compares it with husk's normal render; depth must match it too."""
import os
import sys
import numpy as np
import OpenImageIO as oiio
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/pathcache'))
import prpaths

# husk writes colour vars as Rec.709; the cache's film is the working space, ACEScg.
TO_709 = np.linalg.inv([[0.6130974, 0.3395231, 0.0473795], [0.0701937, 0.9163539, 0.0134524],
                        [0.0206156, 0.1095698, 0.8698146]])


def read(name):
    """The colour, the depth (husk writes one part per var) and the cache's note."""
    i = oiio.ImageInput.open(name)
    note, parts = i.spec().get_string_attribute('punkray:pathCache'), {}
    k = 0
    while i.seek_subimage(k, 0):
        parts[i.spec().nchannels] = i.read_image(k, 0, 0, i.spec().nchannels, oiio.FLOAT).astype(float)
        k += 1
    if sorted(parts) != [1, 3]:
        sys.exit('%s: parts with %s channels' % (name, sorted(parts)))
    return parts[3], parts[1][:, :, 0], note


os.chdir(sys.argv[1])
bad = 0
for mode in sys.argv[2:]:
    for frame in (1, 2, 3):
        name = 'rec-%s.%04d' % (mode, frame)
        c = prpaths.Cache(name + '.prpaths')
        hidden = dict(camera=False)  # (USD: visibleInPrimaryRay is off)
        rig = [prpaths.Sphere((-1.2, 2.4, -0.5) if frame == 1 else (-0.4, 2.6, 0.5), 0.5,
                              c.white(12 if frame == 1 else 18), link=c.link('/World/sphere'), **hidden),
               prpaths.Quad((0.6, 2.8, -1), (1.6, 0, 0), (0, 0, 2), c.white(6),
                             link=c.link('/World/rect'), **hidden),
               prpaths.Dome(c.white(0.4), link=c.link('/World/dome'))]
        g = prpaths.gather(c, rig) @ TO_709.T
        ref, zref, _ = read('ref.%04d.exr' % frame)
        black, z, note = read(name + '.exr')
        d = (g - ref).reshape(-1, 3)
        score = d.mean(0) / (d.std(0) / np.sqrt(len(d)))
        ratio = g.mean((0, 1)) / ref.mean((0, 1))
        hit = np.isfinite(zref) & (zref < 1e6) & (zref > 0)
        dz = np.median(np.abs(z - zref)[hit] / zref[hit])
        ok = (np.abs(score) < 4).all() and (np.abs(ratio - 1) < 0.03).all() and \
            np.abs(black).max() == 0 and dz < 5e-3 and (name + '.prpaths') in (note or '')
        # Two linked lights, each with a bit of its own; the dome lights everything.
        ok &= list(c.lights) == ['/World/dome', '/World/rect', '/World/sphere'] and \
            c.link('/World/dome') is None and \
            {c.link('/World/rect'), c.link('/World/sphere')} == {0, 1}
        bad += not ok
        print('%s  %s: rgb %s  z %s  depth %.1e  "%s"' % (
            'PASS' if ok else 'FAIL', name, ' '.join('%.4f' % x for x in ratio),
            ' '.join('%+.1f' % x for x in score), dz, note))
sys.exit(bad > 0)
