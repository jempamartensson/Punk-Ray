# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""punkray:limitLoss through husk (PERFPLAN P13.4).

  python3 loss.py write <dir> <mode>...     the stages
  hython loss.py check <dir> <mode>...      their images (loss.sh renders them)

For each scene and mode (cpu, cpu-wf, gpu): "free" has no limits, "loss" has
limits and the AOV, "cut" has the same limits without it.
- loss: beauty + limitLoss = free's beauty, pixel by pixel (the same paths);
- loss: the light-path AOVs sum to the (limited) beauty;
- loss and cut agree within noise (cut stops its paths, so Russian roulette
  differs);
- limitLoss is black in free, and something in loss."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
CATS = ('directEmission', 'diffuse', 'specular', 'diffuseTransmission', 'transmission', 'volume')
MODES = {'cpu': '', 'cpu-wf': 'string pbrt:integratorMode = "wavefront"\n', 'gpu': 'string pbrt:device = "gpu"\n'}
# scene: (stage, camera, limits)
SCENES = {
    'balls': (TESTS + '/cycles_scene.usda', '/World/cam',
              dict(Diffuse=0, Reflection=1, Refraction=2)),
    'mixed': (TESTS + '/test_scene.usda', '/World/cam',
              dict(Diffuse=1.5, Reflection=0, Refraction=3)),
    'cloud': (TESTS + '/volume_scene.usda', '/World/cam', dict(Volume=2)),
    'skin': ('skin.usda', '/W/c', dict(SSS=0)),
}
SPP = 256


def write(out, modes):
    sys.path.insert(0, HERE)
    sys.argv = ['', out, str(SPP)]
    import karma_scenes as k  # (writes its stages too: sss_1 is the skin)
    k.stage('skin', k.SKIN, k.slab('a', -3, -2) + k.slab('b', 2, 3), use=False)
    for name, (stage, cam, limits) in SCENES.items():
        for mode in modes:
            for kind in ('free', 'loss', 'cut'):
                f = '%s_%s_%s' % (name, mode, kind)
                text = MODES[mode] + 'int pbrt:pixelSamples = %d\nint pbrt:maxDepth = 12\n' % SPP
                if kind != 'free':
                    text += ''.join('float pbrt:max%s = %g\n' % kv for kv in limits.items())
                names = {'C': 'C'}
                if kind != 'cut':
                    names.update({'loss': 'punkray:limitLoss'}, **{c: 'punkray:' + c for c in CATS})
                rvs = ''.join('def RenderVar "%s"{\ntoken dataType = "%s"\nstring sourceName = "%s"\n'
                              'token sourceType = "raw"\nstring driver:parameters:aov:name = "%s"\n'
                              'token driver:parameters:aov:format = "%s"\n}\n' %
                              (v, 'color4f' if v == 'C' else 'color3f', s, v,
                               'color4f' if v == 'C' else 'color3f') for v, s in names.items())
                with open(os.path.join(out, f + '.usda'), 'w') as o:
                    o.write('''#usda 1.0
(
subLayers = [@%s@]
)
def Scope "LossRender"{
def RenderSettings "r"{
rel camera = <%s>
int2 resolution = (96, 72)
rel products = </LossRender/p>
%s}
def RenderProduct "p"{
rel orderedVars = [%s]
token productName = "%s.exr"
}
%s}
''' % (stage, cam, text, ', '.join('</LossRender/%s>' % v for v in names), f, rvs))


def check(out, modes):
    import numpy as np
    import OpenImageIO as oiio
    bad = 0

    def load(f):
        path, r = os.path.join(out, f + '.exr'), {}
        for k in range(oiio.ImageBuf(path).nsubimages):  # one per render var
            b = oiio.ImageBuf(path, k, 0)
            n = b.spec().channelnames[0]
            name = n.split('.')[0] if '.' in n else b.spec().get_string_attribute('oiio:subimagename') or 'C'
            r[name] = b.get_pixels(oiio.FLOAT).astype(float)[..., :3]
        return r

    def apart(a, b):
        """The worst pixel, over its brightest channel (the images come rounded to
        half floats, then colour-converted), and the mean."""
        return (np.abs(a - b).max(2) / np.maximum(b.max(2), 0.05 * b.mean())).max(), abs((a - b).mean()) / b.mean()

    for name in SCENES:
        for mode in modes:
            free, loss, cut = (load('%s_%s_%s' % (name, mode, k)) for k in ('free', 'loss', 'cut'))
            m = free['C'].mean()
            e1, m1 = apart(loss['C'] + loss['loss'], free['C'])
            e2, m2 = apart(sum(loss[c] for c in CATS), loss['C'])
            d = (loss['C'] - cut['C']).reshape(-1, 3).mean(1)
            z = d.mean() / (d.std() / len(d)**.5) if d.any() else 0
            ratio = cut['C'].mean() / loss['C'].mean()
            part = loss['loss'].mean() / m
            ok = (max(e1, e2) < 3e-3 and max(m1, m2) < 3e-5 and abs(z) < 4 and abs(ratio - 1) < 0.01 and
                  np.abs(free['loss']).max() == 0 and part > 0.003)
            bad += not ok
            print('%s  %s, %s: beauty + loss = unlimited to %.1e (mean %.0e); AOV sum %.1e (%.0e); '
                  'stopped/limited %.4f (z %+.1f); lost %.1f%%' %
                  ('PASS' if ok else 'FAIL', name, mode, e1, m1, e2, m2, ratio, z, 100 * part))
    return bad


if __name__ == '__main__':
    what, out, modes = sys.argv[1], os.path.abspath(sys.argv[2]), sys.argv[3:]
    if what == 'write':
        write(out, modes)
    else:
        sys.exit(check(out, modes) > 0)
