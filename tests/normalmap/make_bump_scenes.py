# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Node graphs into normals (GPUPLAN L17 step 3) next to scenes with the same normals.

make_bump_scenes.py <dir>: <case>_map.pbrt has the bump or graph, <case>_ref.pbrt authored normals or the
analytic normal as a graph without heights (run_bump.sh compares)."""
import os, struct, sys
out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def pfm(name, w, h, f):  # f(x, y) from the bottom left
    with open(os.path.join(out, name), 'wb') as o:
        o.write(b'PF\n%d %d\n-1\n' % (w, h))
        for y in range(h):
            for x in range(w):
                o.write(struct.pack('<3f', *f(x, y)))


pfm('ramp.pfm', 64, 64, lambda x, y: ((x + .5) / 64,) * 3)
pfm('n.pfm', 8, 8, lambda x, y: (.3 + .05 * x, .7 - .05 * y, .9))
HEAD = '''LookAt 0 -3 3.2  0 0 .2  0 0 1
Camera "perspective" "float fov" 42
Sampler "zsobol" "integer pixelsamples" 64
Integrator "volpath" "integer maxdepth" 1
Film "rgb" "integer xresolution" 160 "integer yresolution" 120 "string filename" "x.pfm"
WorldBegin
LightSource "infinite" "rgb L" [.4 .4 .4]
LightSource "distant" "point3 from" [2 -2 4] "point3 to" [0 0 0] "rgb L" [2 2 2]
# (Direct light only: rays leave authored normals from a lifted point and could meet the quad again.)
# (Black just below: bump maps take no light from behind the surface, authored normals do.)
Material "diffuse" "rgb reflectance" [0 0 0]
Shape "bilinearmesh" "point3 P" [-50 -50 -.01  50 -50 -.01  -50 50 -.01  50 50 -.01]
'''
UV, MIRRORED = '0 0  1 0  1 1  0 1', '1 0  0 0  0 1  1 1'
P = '-1.5 -1.5 0  1.5 -1.5 0  1.5 1.5 0  -1.5 1.5 0'


def quad(n=None, uv=UV, scale=1):
    s = 'Scale %g %g %g\n' % ((scale,) * 3) if scale != 1 else ''
    p = ' '.join('%g' % (float(x) / scale) for x in P.split())
    s += 'Shape "plymesh" "point3 P" [%s] "integer indices" [0 1 2 0 2 3] "point2 uv" [%s]\n' % (p, uv)
    if n:
        s += '  "normal N" [%s]\n' % ' '.join([n] * 4)
    return s + '  "string punkrayprimvars" ["po" "3" ""] "float punkrayprimvar:po" [%s]\n' % p


def normal(prog, heights=(), images=(), pv=False):
    s = ''.join('Texture "i%d" "float" "imagemap" "string filename" "%s" "string encoding" "linear" "string wrap" "clamp"\n' % x
                for x in enumerate(images))
    s += 'Texture "n" "float" "punkraygraph" "bool punkraygraphnormal" true "string punkraygraph" "%s"' % prog
    if heights:
        s += ' "string punkraygraphheights" [%s]' % ' '.join('"%s"' % h for h in heights)
    if images:
        s += ' "string punkraygraphspaces" [%s]' % ' '.join(['""'] * len(images))
        s += ''.join(' "texture punkraygraphimage%d" "i%d"' % (i, i) for i in range(len(images)))
    return s + (' "string punkraygraphprimvars" ["po" "3"]\n' if pv else '\n')


MATS = {'diffuse': 'Material "diffuse" "rgb reflectance" [.6 .5 .3]',
        'metal': 'Material "conductor" "float roughness" .3'}
MAP = ' "texture punkraynormalmap" "n"\n'
# The height's normal (0..1) -> world, through the hit's tangent frame.
FRAME = 'hn 0 0;c 1 2 2 2 2;c 2 1 1 1 1;mul 3 0 1;sub 4 3 2;ext 5 4 0;ext 6 4 1;ext 7 4 2;tan3 8 1;btan 9 1;nrm 10 1;' \
        'mul 11 8 5;mul 12 9 6;mul 13 10 7;add 14 11 12;add 15 14 13;norm 16 15 3;out 16'


def case(name, map_, ref, mapShape, refShape, refMapped=False):
    for m, mat in MATS.items():
        open('%s/%s_%s_map.pbrt' % (out, name, m), 'w').write(HEAD + map_ + mat + MAP + mapShape)
        open('%s/%s_%s_ref.pbrt' % (out, name, m), 'w').write(HEAD + ref + mat + (MAP if refMapped else '\n') + refShape)


def slope(d):  # the unit normal of a plane rising by d along x
    l = (1 + d * d) ** .5
    return '%.7g 0 %.7g' % (-d / l, 1 / l)


# A plane tilted by its height: over uv (3 units wide), world position, an image.
case('uv', normal(FRAME, ['uv 0;ext 1 0 0;c 2 .9 .9 .9 .9;mul 3 1 2;out 3']), '', quad(), quad(slope(.3)))
case('mirrored', normal(FRAME, ['uv 0;ext 1 0 0;c 2 .9 .9 .9 .9;mul 3 1 2;out 3']), '', quad(uv=MIRRORED), quad(slope(-.3)))
case('position', normal(FRAME, ['pos 0 1;ext 1 0 0;c 2 .3 .3 .3 .3;mul 3 1 2;out 3']), '', quad(), quad(slope(.3)))
case('image', normal(FRAME, ['c 0 0 0 0 0;uv 1;img 2 0 1 0 1 1 1;c 3 .9 .9 .9 .9;mul 4 2 3;out 4'], ['ramp.pfm']), '',
     quad(), quad(slope(.3)))
# Object-space position (a primvar) on an object scaled by 2: the height is in scene units.
case('object', normal(FRAME, ['c 0 0 0 0 0;pv 1 0 0;ext 2 1 0;c 3 .3 .3 .3 .3;mul 4 2 3;out 4'], pv=True), '',
     quad(scale=2), quad(slope(.15), scale=2))
# Waves: height .1 sin(6x), its normal (-.6 cos(6x), 0, 1).
WAVE = 'ext 1 0 0;c 2 6 6 6 6;mul 3 1 2;'
ANALYTIC = normal('pos 0 1;' + WAVE + 'cos 4 3;c 5 -.6 -.6 -.6 -.6;mul 6 4 5;c 7 0 0 0 0;c 8 1 1 1 1;comb 9 6 7 8;norm 10 9 3;out 10')
case('wave', normal(FRAME, ['pos 0 1;' + WAVE + 'sin 4 3;c 5 .1 .1 .1 .1;mul 6 4 5;out 6']), ANALYTIC, quad(), quad(), True)
case('wave_object', normal(FRAME, ['c 9 0 0 0 0;pv 0 0 9;' + WAVE + 'sin 4 3;c 5 .1 .1 .1 .1;mul 6 4 5;out 6'], pv=True), ANALYTIC,
     quad(), quad(), True)
# An image normal map through the graph's math equals pbrt's own path for it.
IMG = 'Texture "n" "float" "imagemap" "string filename" "n.pfm" "string encoding" "linear" "string wrap" "clamp" "string filter" "bilinear"\n'
case('normalmap', normal(FRAME.replace('hn 0 0', 'c 20 0 0 0 0;uv 21;img 0 0 21 20 3 1 1'), images=['n.pfm']), IMG, quad(), quad(), True)
