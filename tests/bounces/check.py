# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Limits per bounce type (PERFPLAN P13; run.sh). A limit of N is N bounces of
that type, then direct light only: with one type in the scene, "maxdepth" N + 1.

  check.py <work dir> <punkray> [mode, e.g. --wavefront]"""
import os
import subprocess
import sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
out, pbrt, mode = sys.argv[1], sys.argv[2], sys.argv[3:]
os.makedirs(out, exist_ok=True)
os.chdir(out)
TYPES = ('diffuse', 'reflection', 'refraction', 'volume', 'sss')
bad = 0

HEAD = '''Film "rgb" "integer xresolution" %d "integer yresolution" %d "string filename" "%s.pfm" "bool savefp16" false%s
Sampler "independent" "integer pixelsamples" %d
Integrator "volpath" "integer maxdepth" %d%s
%s
WorldBegin
'''
INSIDE = 'LookAt 0 0 1  0 0 -1  0 1 0\nCamera "perspective" "float fov" 60'
FRONT = 'LookAt 0 1.2 6  0 0.6 0  0 1 0\nCamera "perspective" "float fov" 35'
BALL = '''AttributeBegin
AreaLightSource "diffuse" "rgb L" [400 400 400]
Material "interface"
Shape "sphere" "float radius" 0.05
AttributeEnd
%s
ReverseOrientation
Shape "sphere" "float radius" 2
'''
DIFFUSE = 'Material "diffuse" "rgb reflectance" [0.5 0.5 0.5]'
METAL = 'Material "conductor" "rgb reflectance" [0.5 0.5 0.5] "float roughness" 0.3'
DOME = 'LightSource "infinite" "rgb L" [1 1 1]\n'
PANES = DOME + 'Material "dielectric" "float eta" 1.0001\n' + ''.join(
    'Shape "bilinearmesh" "point3 P" [-9 -9 %g  9 -9 %g  -9 9 %g  9 9 %g]\n' % ((-1 - k,) * 4)
    for k in range(5))
SHEETS = DOME + 'Material "diffusetransmission" "rgb reflectance" [0 0 0] "rgb transmittance" [0.8 0.7 0.6]\n' + ''.join(
    'Shape "bilinearmesh" "point3 P" [-30 -30 %g  30 -30 %g  -30 30 %g  30 30 %g]\n' % ((-1 - k / 2,) * 4)
    for k in range(3))
FOG = DOME + '''MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [0.1 0.1 0.1] "rgb sigma_s" [2 1.5 1]
MediumInterface "fog" ""
Material "interface"
Shape "sphere" "float radius" 1.5
'''
SKIN = DOME + '''MakeNamedMedium "skin" "string type" "homogeneous" "rgb sigma_a" [0.3 1 3] "rgb sigma_s" [20 18 12] "bool punkraysss" true
Material "punkraylayered" "rgb reflectance" [0 0 0] "float subsurface" 1 "float specularweight" 0
MediumInterface "skin" ""
Shape "trianglemesh" "point3 P" [-4 0 -4  4 0 -4  4 0 4  -4 0 4  -4 -2 -4  4 -2 -4  4 -2 4  -4 -2 4]
  "integer indices" [0 2 1 0 3 2  4 5 6 4 6 7  0 1 5 0 5 4  3 7 6 3 6 2  0 4 7 0 7 3  1 2 6 1 6 5]
Translate 0 0.85 0
Shape "sphere" "float radius" 0.8
'''
# A layered floor (all the camera sees) under a diffuse wall with a light of its own.
FLOOR = ('AttributeBegin\nMaterial "punkraylayered" "rgb reflectance" [%s] "float specularweight" 1 '
         '"float roughness" 0.4\nShape "bilinearmesh" "point3 P" [-9 0 -9  9 0 -9  -9 0 9  9 0 9]\nAttributeEnd\n'
         'AttributeBegin\nAreaLightSource "diffuse" "rgb L" [20 20 20]\nMaterial "interface"\n'
         'Translate 0 1.5 -2.2\nShape "sphere" "float radius" 0.3\nAttributeEnd\n'
         'Material "diffuse" "rgb reflectance" [0.8 0.8 0.8]\n'
         'Shape "bilinearmesh" "point3 P" [-3 0 -3  3 0 -3  -3 3 -3  3 3 -3]\n')
DOWN = 'LookAt 0 1.6 1.2  0 0 -0.9  0 1 0\nCamera "perspective" "float fov" 30'


def render(name, world, camera, depth, spp=64, aovs='', res=48, cpu=False, record=False, **limits):
    text = ''.join(' "float punkraymax%s" %g' % kv for kv in limits.items())
    if record:
        text += ' "bool punkrayrecordpaths" true'
    with open(name + '.pbrt', 'w') as f:
        f.write(HEAD % (res, res, name, aovs and
                        ' "string punkrayaovs" [%s]' % ' '.join('"%s"' % a for a in aovs), spp, depth, text,
                        camera) + world)
    r = subprocess.run([os.environ.get('REF', pbrt) if cpu else pbrt, '--quiet', *([] if cpu else mode), name + '.pbrt'], capture_output=True, text=True)
    if r.returncode or 'ignored' in r.stderr + r.stdout:
        sys.exit('%s: %s%s' % (name, r.stdout, r.stderr))
    return read(name)


def read(name):
    with open(name + '.pfm', 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, -1)[::-1].astype(float)


def check(name, ok, note=''):
    global bad
    bad += not ok
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', name, note and '  (%s)' % note))


def compare(a, b):
    """Do two images with different random numbers agree? And how well."""
    d = (a - b).reshape(-1, 3)
    z, ratio = d.mean(0) / (d.std(0) / np.sqrt(len(d))), a.mean((0, 1)) / b.mean((0, 1))
    return (np.abs(z) < 4).all() and np.abs(ratio - 1).max() < 0.01, 'ratio %s, z %s' % (
        ' '.join('%.4f' % x for x in ratio), ' '.join('%+.1f' % x for x in z))


# One type: limit N is the same image as maxdepth N + 1 (a subsurface walk takes
# two vertices, its entry and its exit).
for kind, world, cam, limits, vertices in (
        ('diffuse', BALL % DIFFUSE, INSIDE, (0, 1, 2, 3), 1),
        ('reflection', BALL % METAL, INSIDE, (0, 1, 2, 3), 1),
        ('refraction', PANES, INSIDE, (0, 4, 5), 1), ('volume', FOG, FRONT, (0, 1, 4), 1),
        ('sheets', SHEETS, INSIDE, (0, 1, 2), 1),  # (diffuse transmission: the subsurface limit)
        ('sss', SKIN, FRONT, (0, 1, 2), 2)):
    limit = 'sss' if kind == 'sheets' else kind
    free, last = render(kind + '_free', world, cam, 60), None
    for n in limits:
        a = render('%s_%d' % (kind, n), world, cam, 60, **{limit: n})
        b = render('%s_d%d' % (kind, n), world, cam, vertices * (n + 1))
        new = last is None or not np.array_equal(a, last)
        ok, note = np.array_equal(a, b), 'the same bytes'
        if not ok:
            note = 'largest difference %.1e' % np.abs(a - b).max()
        if mode and kind == 'sss':  # (the wavefront's random numbers in a walk depend on maxdepth)
            ok, note = compare(a, b)
        check('%s %d = maxdepth %d' % (kind, n, vertices * (n + 1)), ok,
              '%s; mean %.4f of %.4f' % (note, a.mean(), free.mean()))
        last = a
    others = {t: 0 for t in TYPES if t != limit}
    check('%s: the other limits do nothing' % kind,
          np.array_equal(render(kind + '_others', world, cam, 60, **others), free))
    check('%s: the limit does something' % kind,
          not np.array_equal(read(kind + '_%d' % limits[0]), free))

a, b, c = (render('part%g' % n, BALL % DIFFUSE, INSIDE, 60, 1024, diffuse=n).mean() for n in (1, 1.5, 2))
check('diffuse 1.5 is the mean of 1 and 2', abs(b / ((a + c) / 2) - 1) < 0.005,
      '%.4f, %.4f, %.4f' % (a, b, c))

# Lobes of one material. With two vertices, forbidding diffuse bounces leaves
# the indirect light the material without its diffuse lobe has.
def lobes(name, color):
    world, n = FLOOR % color, dict(spp=4096, res=32)
    full, direct = render(name, world, DOWN, 2, **n), render(name + '_1', world, DOWN, 1, **n)
    nod = render(name + '_d0', world, DOWN, 2, diffuse=0, **n)
    nor = render(name + '_r0', world, DOWN, 2, reflection=0, **n)
    check(name + ': both kinds forbidden = maxdepth 1', np.array_equal(
        render(name + '_00', world, DOWN, 60, diffuse=0, reflection=0, **n), direct))
    total = (nod + nor - direct).mean((0, 1)) / full.mean((0, 1))
    check(name + ': the two kinds add up', np.abs(total - 1).max() < 0.003,
          'ratio %s' % ' '.join('%.4f' % x for x in total))
    spec = FLOOR % '0 0 0'
    want = render(name + '_s2', spec, DOWN, 2, **n) - render(name + '_s1', spec, DOWN, 1, **n)
    got, all_ = nod - direct, (full - direct).mean()
    ratio = got.mean((0, 1)) / want.mean((0, 1))
    check(name + ': without diffuse bounces the reflection lobe is left', np.abs(ratio - 1).max() < 0.03,
          'ratio %s; %.0f%% of the indirect light' % (' '.join('%.4f' % x for x in ratio),
                                                      100 * got.mean() / all_))


lobes('grey', '0.5 0.5 0.5')
lobes('colour', '0.8 0.4 0.1')

# All limits at once, in a scene with every type of bounce: the mode's image and
# volpath's agree, and so does the gather of a path cache (recorded by the mode).
ALL = DOME + '''MakeNamedMedium "skin" "string type" "homogeneous" "rgb sigma_a" [0.3 1 3] "rgb sigma_s" [20 18 12] "bool punkraysss" true
MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [0.02 0.02 0.02] "rgb sigma_s" [0.5 0.4 0.3]
AttributeBegin
Material "punkraylayered" "rgb reflectance" [0.7 0.3 0.1] "float specularweight" 1 "float roughness" 0.3
Shape "bilinearmesh" "point3 P" [-4 0 -4  4 0 -4  -4 0 4  4 0 4]
Shape "bilinearmesh" "point3 P" [-4 0 -2.5  4 0 -2.5  -4 4 -2.5  4 4 -2.5]
AttributeEnd
AttributeBegin
Material "punkraylayered" "rgb reflectance" [0 0 0] "float subsurface" 1 "float specularweight" 1 "float roughness" 0.2
MediumInterface "skin" ""
Translate -1.1 0.7 0
Shape "sphere" "float radius" 0.6
AttributeEnd
AttributeBegin
Material "dielectric" "float eta" 1.5
Translate 0.3 0.7 0.3
Shape "sphere" "float radius" 0.6
AttributeEnd
AttributeBegin
Material "punkraylayered" "rgb reflectance" [0.2 0.2 0.2] "rgb transmittance" [0.6 0.4 0.3]
Shape "bilinearmesh" "point3 P" [0.9 0 1  2 0 1  0.9 1.2 1  2 1.2 1]
AttributeEnd
AttributeBegin
Material "diffusetransmission" "rgb reflectance" [0.2 0.2 0.2] "rgb transmittance" [0.6 0.4 0.3]
Shape "bilinearmesh" "point3 P" [-0.6 0 1.5  -0.1 0 1.2  -0.6 0.8 1.5  -0.1 0.8 1.2]
AttributeEnd
AttributeBegin
Material "interface"
MediumInterface "fog" ""
Translate 1.4 0.8 -1
Shape "sphere" "float radius" 0.7
AttributeEnd
'''
sys.path.insert(0, os.path.join(HERE, '../../tools/pathcache'))
import prpaths
for limits in ({}, dict(diffuse=1, reflection=1, refraction=4, volume=0, sss=0),
               dict(diffuse=0, reflection=2), dict(reflection=0, refraction=2, volume=1)):
    note = ' '.join('%s %g' % kv for kv in limits.items())
    ref = render('all_ref', ALL, FRONT, 20, 4096, cpu=True, **limits)
    free = render('all_free', ALL, FRONT, 20, 1024, cpu=True) if limits else ref
    tests = [('gather', None)] if not mode else [('image', render('all', ALL, FRONT, 20, 4096, **limits)),
                                                 ('gather', None)]
    for what, a in tests:
        if what == 'gather':
            render('all_rec', ALL, FRONT, 20, 4096, record=True, **limits)
            c = prpaths.Cache('all_rec.prpaths')
            a = prpaths.gather(c, [prpaths.Dome(c.white(1))])
        ok, text = compare(a, ref)
        check('%s: %s = volpath' % (note or 'no limits', what), ok,
              '%s; limits keep %.1f%%' % (text, 100 * ref.mean() / free.mean()))
sys.exit(bad > 0)
