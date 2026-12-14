# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Whose limits has a camera path that meets smoke before a surface (PERFPLAN P13.5)? The closed diffuse
sphere of karma_scenes.py with a slab of even smoke (optical depth 1) in front of the camera; the scene,
the smoke and the sphere have each a limit of their own, all combinations of two values.

  karma_smoke.py write <dir> [spp]      (hython) the stages
  karma_smoke.py report <dir>           (hython) the table
  karma_smoke.py compare <dir> <dir>    (hython) Punk Ray's against Karma's (karma.sh)

Outputs: C all light, V paths that scatter in the smoke first, D paths that reach the sphere first."""
import itertools
import os
import runpy
import sys

# which limit, its values, the other limits on everything
KINDS = {'diffuse': ((0, 3), dict(volume=1)), 'volume': ((0, 4), dict(diffuse=1))}
AOVS = {'C': 'C.*[LO]', 'V': 'CV.*[LO]', 'D': 'C<RD>.*[LO]'}


def prims(limits):
    return ''.join('float primvars:karma:object:%slimit=%g\n' % kv for kv in limits.items())


def write(out, spp='4096'):
    import hou
    out = os.path.abspath(out)
    os.makedirs(out, exist_ok=True)
    lib = hou.node('/stage').createNode('materiallibrary')  # Houdini's own file: not kept in the repo
    lib.createNode('kma_pyroshader', 'pyro').setMaterialFlag(True)
    for p, v in dict(materials=1, matnode1='pyro', matpath1='/materials/pyro').items():
        lib.parm(p).set(v)
    lib.cook(force=True)
    lib.stage().Export(os.path.join(out, 'pyro_mat.usda'))
    box = hou.node('/obj').createNode('geo').createNode('volume')
    for p, v in dict(name='density', initialval1=1, sizex=2, sizey=2, sizez=0.4, tz=0.5, samplediv=80).items():
        box.parm(p).set(v)
    vdb = box.parent().createNode('convertvdb')
    vdb.setInput(0, box)
    vdb.parm('conversion').set('vdb')
    vdb.geometry().saveToFile(os.path.join(out, 'slab.vdb'))
    sys.argv = ['karma_scenes.py', out, spp]
    g = runpy.run_path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'karma_scenes.py'))
    for f in os.listdir(out):  # its own stages
        if f.endswith('.usda') and f != 'pyro_mat.usda':
            os.remove(os.path.join(out, f))
    for kind, (values, rest) in KINDS.items():
        for scene, smoke, wall in itertools.product(values, repeat=3):
            name = '%s_%d_%d_%d' % (kind, scene, smoke, wall)
            geometry = g['sphere'](prims({kind: wall, **rest})) + '''
def Material "smoke" (references=@./pyro_mat.usda@</materials/pyro>){
over "pyro"{
int inputs:enablesmoke=1
int inputs:enablefire=0
color3f inputs:smokecolor=(1,1,1)
float inputs:densityscale=2.5
}
}
def Volume "v" (prepend apiSchemas=["MaterialBindingAPI"]){
rel field:density=</W/v/density>
rel material:binding=</W/smoke>
%sdef OpenVDBAsset "density"{
asset filePath=@./slab.vdb@
token fieldName="density"
}
}
''' % prims({kind: smoke, **rest})
            g['stage'](name, g['DIFFUSE'], geometry, {kind: scene, **rest})
            path = os.path.join(out, name + '.usda')
            s = open(path).read()
            s = s.replace('[</Render/C>]', '[%s]' % ','.join('</Render/%s>' % a for a in AOVS))
            i = s.index('def RenderVar "C"')
            var = s[i:s.rindex('}')]
            s = s[:i] + ''.join(var.replace('"C"', '"%s"' % a).replace('"C.*[LO]"', '"%s"' % lpe)
                                for a, lpe in AOVS.items()) + '}\n'
            open(path, 'w').write(s)


def means(path):
    import OpenImageIO as oiio
    inp = oiio.ImageInput.open(path)
    if not inp:
        sys.exit('FAIL  no image ' + path)
    found = {}
    sub = 0
    while inp.seek_subimage(sub, 0):
        spec = inp.spec()
        px = inp.read_image(sub, 0, 0, spec.nchannels, oiio.FLOAT)[10:22, 10:22]
        for i, c in enumerate(spec.channelnames):
            found.setdefault(c.split('.')[0] if '.' in c else spec.getattribute('name') or 'C', []).append(
                float(px[:, :, i].mean()))
        sub += 1
    return {k: sum(v[:3]) / 3 for k, v in found.items()}


def report(out):
    for kind, (values, _) in KINDS.items():
        print('%s limit\nscene smoke wall        C        V        D' % kind)
        for c in itertools.product(values, repeat=3):
            m = means(os.path.join(out, '%s_%d_%d_%d.exr' % ((kind,) + c)))
            print('%5d %5d %4d ' % c + ' '.join('%8.5f' % m.get(a, float('nan')) for a in AOVS), '' if set(AOVS) <= set(m) else sorted(m))


def compare(ours, karmas):
    """What each limit adds, over both limits at their lowest: the smoke's edges differ a little (PERFPLAN)."""
    bad = 0
    for kind, (values, _) in KINDS.items():
        for c in itertools.product(values, repeat=3):
            a, b = ([means(os.path.join(d, '%s_%d_%d_%d.exr' % ((kind,) + k))) for k in (c, (0, 0, 0))]
                    for d in (ours, karmas))
            for aov, what in (('V', 'smoke first'), ('D', 'wall first')):
                x, y = a[0][aov] / a[1][aov], b[0][aov] / b[1][aov]
                ok = abs(x / y - 1) < 0.015
                bad += not ok
                print('%s  %s, %s limit, scene %d, smoke %d, wall %d: Punk Ray x%.4f, Karma x%.4f' % (
                    ('PASS' if ok else 'FAIL', what, kind) + c + (x, y)))
    sys.exit(bad > 0)


if __name__ == '__main__':
    {'write': write, 'report': report, 'compare': compare}[sys.argv[1]](*sys.argv[2:])
