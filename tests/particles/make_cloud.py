#!/usr/bin/env python3
"""A spark cloud inside smoke, for tests/particles/scale.sh.

  python3 make_cloud.py <out dir> <count> particles|spheres

The same `count` sparks in clusters (total power the same for every count), as
one "punkrayparticles" shape or as pbrt spheres with a light each.
"""
import os, sys
import numpy as np
out, n, kind = sys.argv[1], int(sys.argv[2]), sys.argv[3]
os.makedirs(out, exist_ok=True)
rng = np.random.default_rng(3)
cl = rng.uniform([-1.6, 0.3, -1.2], [1.6, 1.6, 1.2], (30, 3))
P = np.maximum(cl[rng.integers(0, 30, n)] + rng.normal(0, 0.18, (n, 3)), [-9, 0.02, -9])
R = 0.004 * rng.uniform(0.3, 1, n) * (10000 / n) ** 0.5
heat = rng.uniform(0, 1, n) ** 3  # most are nearly cold
C = np.c_[0.05 + heat, 0.02 + 0.45 * heat ** 1.5, 0.12 * heat ** 2] * 120
name = '%s_%d' % (kind, n)
with open(os.path.join(out, name + '.pbrt'), 'w') as f:
    f.write('LookAt 0 1.4 -5.5  0 0.8 0  0 1 0\n'
            'MakeNamedMedium "smoke" "string type" "homogeneous" "rgb sigma_a" [0.05 0.05 0.05] '
            '"rgb sigma_s" [0.4 0.4 0.4] "float g" 0.3\nMediumInterface "" "smoke"\n'
            'Camera "perspective" "float fov" 45\n'
            'Film "rgb" "integer xresolution" 480 "integer yresolution" 320 "string filename" "%s.pfm"\n'
            'Sampler "zsobol" "integer pixelsamples" 64\nIntegrator "volpath" "integer maxdepth" 4\n'
            'WorldBegin\nMediumInterface "smoke" "smoke"\n'
            'Texture "glow" "spectrum" "punkrayprimvar" "string primvar" "glow"\n'
            'Material "diffuse" "rgb reflectance" [0.5 0.5 0.5]\n'
            'Shape "trianglemesh" "point3 P" [-9 0 -9 9 0 -9 9 0 9 -9 0 9] "integer indices" [0 1 2 0 2 3]\n' % name)
    s = lambda a: ' '.join('%.7g' % x for x in np.asarray(a).ravel())
    if kind == 'particles':
        f.write('AttributeBegin\nAreaLightSource "diffuse" "rgb L" [1 1 1] "string punkrayltexture" "glow"\n'
                'Shape "punkrayparticles" "point3 P" [%s] "float radius" [%s] "string punkrayprimvars" '
                '["glow" "3" ""] "float punkrayprimvar:glow" [%s]\nAttributeEnd\n' % (s(P), s(R), s(C)))
    else:
        for i in range(n):
            f.write('AttributeBegin AreaLightSource "diffuse" "rgb L" [%s] Translate %s Shape "sphere" '
                    '"float radius" %.7g AttributeEnd\n' % (s(C[i]), s(P[i]), R[i]))
