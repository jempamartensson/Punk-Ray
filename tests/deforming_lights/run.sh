#!/bin/bash
# Deforming emitters (pbrt patch 159): a mesh light with three motion keys
# (moving, turning, growing) against the mean of 48 static renders.
#
#   OUT=<work dir> PBRT=<punkray> [MODE="--wavefront"|"--gpu"] tests/deforming_lights/run.sh
#
# Cases: big / small triangles (solid angle / area sampling), tex (a primvar
# emission with a sampling table), inst (the deforming mesh in an instance),
# insttex (both), insttrans (a mesh light moved by a three-key instance).
# Prints the mean and the relative RMSE of 8x8-pixel blocks (1 and ~0.01).
set -euo pipefail
: "${OUT:?work dir}"
PBRT=${PBRT:-punkray}
mkdir -p "$OUT"; cd "$OUT"; rm -f *.pbrt *.pfm
python3 - <<'PY'
import math
import numpy as np
K = 48
TIMES = [0, 0.3, 1]
def pose(k, n):
    x, y = np.meshgrid(np.linspace(-.5, .5, n + 1), np.linspace(-.5, .5, n + 1))
    p = np.c_[x.ravel(), np.zeros(x.size), y.ravel()]
    s, a, t = [(0.5, 0.2, (-1.3, .9, 0)), (1.0, 0.9, (.2, 1.3, .4)), (0.7, -0.6, (1.4, .7, -.5))][k]
    c, d = math.cos(a), math.sin(a)
    return (p * s) @ np.array([[c, d, 0], [-d, c, 0], [0, 0, 1]]) + t
def at(poses, t):
    k = 0 if t < TIMES[1] else 1
    f = (t - TIMES[k]) / (TIMES[k + 1] - TIMES[k])
    return poses[k] + f * (poses[k + 1] - poses[k])
fmt = lambda a: ' '.join('%.9g' % v for v in np.ravel(a))
def mesh(n, P, motion, tex):
    idx = [v for j in range(n) for i in range(n) for a in [j * (n + 1) + i]
           for v in (a, a + 1, a + n + 1, a + 1, a + n + 2, a + n + 1)]
    s = 'Shape "plymesh" "point3 P" [%s] "integer indices" [%s] ' % (fmt(P), ' '.join(map(str, idx)))
    if motion:
        s += '"point3 punkraymotionP" [%s] "float motiontimes" [%s] ' % (fmt(motion), fmt(TIMES))
    if tex:
        u = np.linspace(0, 1, n + 1)
        g = np.array([[(0.05 + 3 * a ** 4), 0.05 + 2 * b ** 4, 0.3] for b in u for a in u])
        s += '"string punkrayprimvars" ["glow" "3" ""] "float punkrayprimvar:glow" [%s]' % fmt(g)
    return s + '\n'
def scene(name, body, spp, mov):
    open(name + '.pbrt', 'w').write('''Film "rgb" "string filename" "%s.pfm" "integer xresolution" 160 "integer yresolution" 120
Sampler "zsobol" "integer pixelsamples" %d
Integrator "volpath" "integer maxdepth" 3
LookAt 0 2.5 5  0 .5 0  0 1 0
Camera "perspective" "float fov" 45 %s
WorldBegin
Texture "glow" "spectrum" "punkrayprimvar" "string primvar" "glow"
Material "diffuse" "rgb reflectance" [.6 .6 .6]
Shape "trianglemesh" "point3 P" [-6 0 -6 6 0 -6 6 0 6 -6 0 6] "integer indices" [0 2 1 0 3 2]
%s''' % (name, spp, '"float shutteropen" 0 "float shutterclose" 1' if mov else '', body))
def light(tex):
    return 'AreaLightSource "diffuse" "rgb L" [1 1 1] "bool twosided" true "float scale" 8 %s\n' % (
        '"string punkrayltexture" "glow"' if tex else '')
XF = 'Translate .3 .2 -.4 Rotate 25 0 1 0 Scale 1.2 .8 1\n'
def obj(inner, use): return 'ObjectBegin "o"\n' + inner + 'ObjectEnd\n' + use
def case(name, n, tex, inst):
    poses = [pose(k, n) for k in range(3)]
    for k in range(-1, K):
        P, mo = (poses[0], poses[1:]) if k < 0 else (at(poses, (k + .5) / K), None)
        b = light(tex) + mesh(n, P, mo, tex)
        b = obj(b, 'AttributeBegin\n' + XF + 'ObjectInstance "o"\nAttributeEnd\n') if inst else (
            'AttributeBegin\n' + b + 'AttributeEnd\n')
        scene(name if k < 0 else '%s_s%02d' % (name, k), b, 4096 if k < 0 else 256, k < 0)
case('big', 1, False, False)
case('small', 24, False, False)
case('tex', 2, True, False)
case('inst', 4, False, True)
case('insttex', 2, True, True)
# The same mesh, moved by a three-key instance (translation only).
T3 = [(-1.3, .9, 0), (.2, 1.3, .4), (1.4, .7, -.5)]
base = pose(1, 4) - np.array(T3[1])
def m16(t): return '1 0 0 0 0 1 0 0 0 0 1 0 %g %g %g 1' % tuple(t)
for k in range(-1, K):
    if k < 0:
        u = 'AttributeBegin\nAttribute "shape" "float punkraymotionxforms" [%s] "float punkraymotiontimes" [%s]\nObjectInstance "o"\nAttributeEnd\n' % (
            ' '.join(m16(t) for t in T3), fmt(TIMES))
        scene('insttrans', obj(light(False) + mesh(4, base, None, False), u), 4096, True)
    else:
        scene('insttrans_s%02d' % k, 'AttributeBegin\n' + light(False) + mesh(
            4, base + at([np.array(t) for t in T3], (k + .5) / K), None, False) + 'AttributeEnd\n', 256, False)
PY
for s in *.pbrt; do "$PBRT" ${MODE:-} --quiet "$s" > "${s%.pbrt}.log" 2>&1 || { echo "$s failed"; tail -3 "${s%.pbrt}.log"; }; done
{ grep -i "warning\|error" *.log || true; } | head -5
python3 - <<'PY'
import numpy as np
def rd(n):
    with open(n + '.pfm', 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), dtype='<f4').reshape(h, w, 3)[::-1].astype(float)
bl = lambda x: x.reshape(15, 8, 20, 8, 3).mean((1, 3))
for n in ('big', 'small', 'tex', 'inst', 'insttex', 'insttrans'):
    t = np.mean([rd('%s_s%02d' % (n, k)) for k in range(48)], 0)
    a = rd(n); m = t.max(2) < np.percentile(t.max(2), 90)
    print('%-9s mean %.4f  lit surfaces %.4f  block rel RMSE %.4f' % (
        n, a.mean() / t.mean(), a[m].mean() / t[m].mean(), np.sqrt(((bl(a) - bl(t)) ** 2).mean()) / t.mean()))
PY
