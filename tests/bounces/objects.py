# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Limits of an object's own (PERFPLAN P13.5; "punkraylimitsets", "punkraylimitset"): the first object a
camera path hits sets the limits for the whole path, as Karma (karma_objects.py). A closed diffuse sphere
with the light inside, in the half the camera sees and the other: every point sees half of each, so the
brightness is 1 + 1/2 + 1/4 + ... with as many terms as the seen half's limit.

  objects.py <work dir> <punkray> [mode, e.g. --wavefront]"""
import math
import os
import shutil
import subprocess
import sys
import numpy as np

out, pbrt, mode = sys.argv[1], shutil.which(sys.argv[2]), sys.argv[3:]
pbrt = os.path.abspath(pbrt) if pbrt else sys.exit('no such renderer')
os.makedirs(out, exist_ok=True)
os.chdir(out)
bad = 0
DIFFUSE = 'Material "diffuse" "rgb reflectance" [0.5 0.5 0.5]\n'
MIRROR = 'Material "conductor" "rgb reflectance" [1 1 1] "float roughness" 0\n'
PANE = 'Material "thindielectric" "float eta" 1.5\n'
BOX = ('Shape "trianglemesh" "integer indices" [0 2 1 0 3 2 4 5 6 4 6 7 0 1 5 0 5 4 2 3 7 2 7 6 0 4 7 0 7 3 1 2 6 '
       '1 6 5] "point3 P" [-1 -1 .3 1 -1 .3 1 1 .3 -1 1 .3 -1 -1 .7 1 -1 .7 1 1 .7 -1 1 .7]\n')
MEDIUM = ('MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [0 0 0] "rgb sigma_s" [.3 .3 .3]%s\n')
SMOKE = MEDIUM.replace('"fog"', '"smoke"').replace('[.3 .3 .3]', '[2.5 2.5 2.5]')


def half(seen, n=48, m=96, r=2.0):
    p = [(r * math.sin(math.pi * i / n) * math.cos(2 * math.pi * j / m), r * math.cos(math.pi * i / n),
          r * math.sin(math.pi * i / n) * math.sin(2 * math.pi * j / m)) for i in range(n + 1) for j in range(m)]
    js = range(m // 2, m) if seen else range(m // 2)
    f = [k for i in range(n) for j in js for a, b, c in
         (((i, j), (i, (j + 1) % m), (i + 1, (j + 1) % m)), ((i, j), (i + 1, (j + 1) % m), (i + 1, j)))
         for k in (a[0] * m + a[1], b[0] * m + b[1], c[0] * m + c[1])]
    return 'Shape "trianglemesh" "point3 P" [%s] "integer indices" [%s]' % (
        ' '.join('%.6g %.6g %.6g' % v for v in p), ' '.join(map(str, f)))


SEEN, UNSEEN = half(True), half(False)


def render(name, sets, seen, unseen, how='plain', scene='', front='', front_set=0, spp=1024, integ='',
           medium='', aov='', smoke=None, medium_set=0):
    """sets: diffuse limits of sets 1, 2, ...; seen, unseen: their set (0: the scene's); smoke: a slab of it in
    front of the camera, with that set; medium: fog everywhere, with medium_set"""
    def shape(geo, k):
        s = geo + (' "integer punkraylimitset" %d\n' % k if k else '\n')
        if how == 'instance':
            return 'ObjectBegin "o%d%s"\n%sObjectEnd\nObjectInstance "o%d%s"\n' % (
                k, geo is SEEN, s, k, geo is SEEN)
        if how == 'moving':  # (an instance that moves by nothing to speak of)
            return ('ObjectBegin "o%d%s"\n%sObjectEnd\nAttributeBegin\nActiveTransform EndTime Translate 0 1e-5 0\n'
                    'ActiveTransform All\nObjectInstance "o%d%s"\nAttributeEnd\n' % (k, geo is SEEN, s, k, geo is SEEN))
        return s
    t = ' "float punkraylimitsets" [%s]' % ' '.join('%g %g %g %g %g' % tuple(d if isinstance(d, list) else [d, -1, -1, -1, -1]) for d in sets) if sets else ''
    own = lambda k: ' "integer punkraylimitset" %d' % k if k else ''
    h, a = 0.06, math.radians(30)
    quad = 'Shape "bilinearmesh" "point3 P" [%s]' % ' '.join(
        '%g %g %g' % (x * math.cos(a), y, 0.9 - x * math.sin(a)) for x, y in ((-h, -h), (h, -h), (-h, h), (h, h)))
    look = '0 0 -1'
    if front is PANE:  # past the light, which shows through a pane
        look = '1.2 0 -1'
        quad = 'Shape "bilinearmesh" "point3 P" [-.1 -.1 .9  .2 -.1 .9  -.1 .1 .9  .2 .1 .9]'
    with open(name + '.pbrt', 'w') as f:
        f.write('Film "rgb" "integer xresolution" 24 "integer yresolution" 24 "string filename" "%s.pfm" '
                '"bool savefp16" false%s\nSampler "independent" "integer pixelsamples" %d\n'
                'Integrator "volpath" "integer maxdepth" 40%s%s%s\nLookAt 0 0 1  %s  0 1 0\n%s'
                'Camera "perspective" "float fov" 14\nWorldBegin\n%s'
                'AttributeBegin\nAreaLightSource "diffuse" "rgb L" [400 400 400] "bool punkraycamera" false\n'
                'Material "interface"\nShape "sphere" "float radius" 0.05\nAttributeEnd\n%s%s%s' % (
                    name, aov, spp, scene, t, integ, look,
                    MEDIUM % own(medium_set) + 'MediumInterface "" "fog"\n' if medium else '',
                    'MediumInterface "fog" "fog"\n' if medium else '', DIFFUSE,
                    shape(SEEN, seen) + shape(UNSEEN, unseen),
                    front + quad + (' "integer punkraylimitset" %d\n' % front_set if front_set else '\n')
                    if front else '') + ('' if smoke is None else 'AttributeBegin\n' + SMOKE % own(smoke) +
                                         'MediumInterface "smoke" ""\nMaterial "interface"\n' + BOX + 'AttributeEnd\n'))
    r = subprocess.run([pbrt] + mode + ['--quiet', name + '.pbrt'], capture_output=True, text=True)
    if r.returncode or 'rror' in r.stderr:
        sys.exit('%s: %s' % (name, r.stderr[-800:]))
    with open(name + '.pfm', 'rb') as f:
        f.readline(), f.readline(), f.readline()
        return np.frombuffer(f.read(), '<f4').copy()


def check(name, ok, text=''):
    global bad
    bad += not ok
    print('%s  %s %s' % ('PASS' if ok else 'FAIL', name, text))


def near(name, a, b, tol=0.005):
    check(name, abs(a / b - 1) < tol, '%.4f (%.4f)' % (a, b))


series = lambda n: 2 - 0.5 ** n
SCENE = ' "float punkraymaxdiffuse" 5'
base = render('base', [], 0, 0, scene=' "float punkraymaxdiffuse" 0').mean()
for s, u in ((0, 3), (3, 0), (1, 3), (3, 1), (2, 1)):
    near('seen %d, unseen %d' % (s, u), render('h%d%d' % (s, u), [0, 1, 2, 3], s + 1, u + 1, scene=SCENE).mean() / base,
         series(s))
near('1.5', render('h15', [1.5], 1, 0, scene=SCENE).mean() / base, (series(1) + series(2)) / 2)
near('no limit in the scene, 1 on the object', render('only', [1], 1, 0).mean() / base, series(1))
near('a set of its own without limits', render('free', [-1], 1, 0, scene=' "float punkraymaxdiffuse" 0').mean() / base, 2)
near('the unseen object alone: the scene\'s', render('other', [0], 0, 1, scene=' "float punkraymaxdiffuse" 3').mean() / base,
     series(3))
for how in ('instance', 'moving'):
    near(how, render(how, [1, 3], 1, 2, how, scene=SCENE).mean() / base, series(1))
for front, n in ((MIRROR, 'mirror'), (PANE, 'pane')):
    z = render(n + '00', [0], 1, 1, scene=SCENE, front=front, front_set=1).mean()
    near('%s 0, sphere 3: the %s\'s' % (n, n),
         render(n + '03', [0, 3], 2, 2, scene=SCENE, front=front, front_set=1).mean() / z, 1)
    near('%s 3, sphere 0: the %s\'s' % (n, n),
         render(n + '30', [0, 3], 1, 1, scene=SCENE, front=front, front_set=2).mean() / z,
         render(n + '33', [0, 3], 2, 2, scene=SCENE, front=front, front_set=2).mean() / z)
for d in (2, 1.5):
    a = render('same%g' % d, [d, d], 1, 2, scene=' "float punkraymaxdiffuse" %g' % d, spp=64)
    b = render('scene%g' % d, [], 0, 0, scene=' "float punkraymaxdiffuse" %g' % d, spp=64)
    check('sets equal to the scene\'s (%g): the same image' % d, np.array_equal(a, b))
a, b = (render('nolimits%d' % k, [[-1]] * 0 if not k else [-1], k, k, spp=64) for k in (0, 1))
check('sets without limits: the same image as without sets', np.array_equal(a, b))
a = render('fog_a', [1], 1, 1, scene=' "float punkraymaxdiffuse" 1', medium=1, spp=64)
b = render('fog_b', [], 0, 0, scene=' "float punkraymaxdiffuse" 1', medium=1, spp=64)
check('in fog, sets equal to the scene\'s: the same image', np.array_equal(a, b))
a = render('fog_c', [0], 1, 1, scene=' "float punkraymaxdiffuse" 9', medium=1).mean()
b = render('fog_d', [], 0, 0, scene=' "float punkraymaxdiffuse" 0', medium=1).mean()
c = render('fog_e', [], 0, 0, scene=' "float punkraymaxdiffuse" 9', medium=1).mean()
check('in fog: between the object\'s and the scene\'s', b < a < c, '%.4f < %.4f < %.4f' % (b, a, c))
a = render('fog_f', [1], 1, 1, scene=' "float punkraymaxdiffuse" 1', medium=1, medium_set=1, spp=64)
b = render('fog_b', [], 0, 0, scene=' "float punkraymaxdiffuse" 1', medium=1, spp=64)
check('the fog\'s set too: the same image', np.array_equal(a, b))
# Smoke in front (karma_smoke.py): paths that scatter in it first have its limits, the others the wall's.
for what, sets, limit in (('diffuse', [0, 3], ' "float punkraymaxdiffuse" %d'),
                          ('volume', [[-1, -1, -1, 0, -1], [-1, -1, -1, 4, -1]], ' "float punkraymaxvolume" %d')):
    m = {(s, w): render('smoke_%s%d%d' % (what, s, w), sets, w + 1, w + 1, scene=limit % 9, smoke=s + 1, spp=4096).mean()
         for s in (0, 1) for w in (0, 1)}
    for k in (0, 1):
        a, b = (render('smoke_%s_%s%d' % (what, n, k), *c, smoke=c[1], spp=64)
                for n, c in (('a', (sets, k + 1, k + 1, 'plain', limit % 9)),
                             ('b', ([], 0, 0, 'plain', limit % (0 if not k else 3 if what == 'diffuse' else 4)))))
        check('smoke, %s: one set on all = the scene\'s limits' % what, np.array_equal(a, b))
    near('smoke, %s: its part and the wall\'s add up' % what, m[0, 1] + m[1, 0], m[0, 0] + m[1, 1], 0.002)
    check('smoke, %s: both count' % what, m[0, 0] < 0.998 * min(m[0, 1], m[1, 0]) and max(m[0, 1], m[1, 0]) < 0.998 * m[1, 1],
          ' '.join('%.4f' % v for v in m.values()))
sys.exit(bad > 0)
