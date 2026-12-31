# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN C7: the light-path AOVs of layered materials, on the balls of tests/closure/graphs_scene.py.
#   hython tests/diagnostics/layer_aovs.py --out DIR [--mode cpu|cpu-wf|gpu] [--layering exact|albedo|standard] [--spp 32]
# Per pixel: all buckets sum to the beauty; coat + sheen + base specular = specular; direct + indirect = whole.
# Per ball: coat and sheen only on the materials that have one.
import argparse, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser()
ap.add_argument('--out', required=True)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
ap.add_argument('--layering', default='exact')
ap.add_argument('--spp', type=int, default=32)
a = ap.parse_args()
here = os.path.dirname(os.path.abspath(__file__)); D = os.path.join(os.path.abspath(a.out), a.mode + '_' + a.layering); os.makedirs(D, exist_ok=True)
subprocess.run(['python3', os.path.join(here, '../closure/graphs_scene.py'), D], check=True)
names = open(D + '/cases.txt').read().split(); rows = (len(names) + 5) // 6
SPLIT = ['diffuse', 'specular', 'coat', 'sheen', 'baseSpecular', 'diffuseTransmission', 'transmission', 'volume']
V = ['emission', 'background'] + [s + x for s in SPLIT for x in ('', 'Direct', 'Indirect')]
var = lambda n, src: f'''        def RenderVar "{n}" {{
            token dataType = "color3f"
            string sourceName = "{src}"
            token sourceType = "raw"
            token driver:parameters:aov:format = "color3f"
            string driver:parameters:aov:name = "{n}"
        }}
'''
paths = ', '.join(f'</Render/v/{n}>' for n in ['C'] + V)
open(D + '/r.usda', 'w').write(f'''#usda 1.0
( subLayers = [@graphs.usda@] )
def Scope "Render" {{
    def RenderSettings "s" {{
        rel camera = </World/cam>
        rel products = </Render/p>
        int2 resolution = (720, {120 * rows})
        string pbrt:layering = "{a.layering}"
        string pbrt:device = "{'gpu' if a.mode == 'gpu' else 'cpu'}"
        int pbrt:pixelSamples = {a.spp}
    }}
    def RenderProduct "p" {{
        token productName = "{D}/r.exr"
        rel orderedVars = [{paths}]
    }}
    def Scope "v" {{
''' + var('C', 'C') + ''.join(var(n, 'punkray:' + n) for n in V) + '    }\n}\n')
env = dict(os.environ, **({'PUNKRAY_INTEGRATOR_MODE': 'wavefront'} if a.mode == 'cpu-wf' else {}))
log = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/s', '-V2', D + '/r.usda'], env=env,
                     capture_output=True, text=True, timeout=400)
open(D + '/husk.log', 'w').write(log.stdout + log.stderr)
im = {}
f = oiio.ImageInput.open(D + '/r.exr'); s = 0
if not f:
    sys.exit('FAIL no picture: ' + D + '/husk.log')
while f.seek_subimage(s, 0):
    sp = f.spec(); px = np.asarray(f.read_image(s, 0, 0, sp.nchannels, 'float')).reshape(sp.height, sp.width, -1)
    for i, c in enumerate(sp.channelnames):
        n, _, ch = c.rpartition('.'); n = n or sp.getattribute('name') or sp.getattribute('oiio:subimagename') or 'C'
        im.setdefault(n, {})[ch] = px[..., i]
    s += 1
P = lambda n: np.stack([im[n][k] for k in ('RGB' if 'R' in im[n] else 'rgb')], -1).astype('f8')
missing = [n for n in ['C'] + V if n not in im]
if missing:
    sys.exit('FAIL missing: %s (have %s)' % (missing, sorted(im)))
B = P('C'); bad = 0
def check(what, x, y, rel=1e-3):  # relative to the pixel's brightest channel (the picture travels as half floats: steps of 5e-4)
    global bad
    e = np.abs(x - y) / (np.abs(y).max(-1, keepdims=True) + .05); k = np.unravel_index(e.argmax(), e.shape); w = e[k]
    ok = w < rel; bad += not ok
    print('%-4s %-34s worst %.2e at %s (%s)' % ('ok' if ok else 'FAIL', what, w, k[:2], names[min(k[0] // 120 * 6 + k[1] // 120, len(names) - 1)]))
check('buckets sum to the beauty', sum(P(n) for n in ('emission', 'background', 'diffuse', 'specular', 'diffuseTransmission', 'transmission', 'volume')), B, 3e-3)
check('coat + sheen + base = specular', P('coat') + P('sheen') + P('baseSpecular'), P('specular'))
for n in SPLIT:
    check(n + ': direct + indirect', P(n + 'Direct') + P(n + 'Indirect'), P(n))
yy, xx = np.mgrid[:120, :120]; ball = (xx - 60) ** 2 + (yy - 60) ** 2 < 45 ** 2
row = lambda n: {c: P(n)[120 * (k // 6):120 * (k // 6) + 120, 120 * (k % 6):120 * (k % 6) + 120][ball].mean() for k, c in enumerate(names)}
T = {n: row(n) for n in ('C', 'diffuse', 'coat', 'sheen', 'baseSpecular', 'diffuseTransmission', 'transmission')}
print('%-12s' % 'ball' + ''.join('%9s' % n[:8] for n in T))
for c in names:
    print('%-12s' % c + ''.join('%9.4f' % T[n][c] for n in T))
have = {'coat': {'ss_coat', 'op_coat', 'op_glow'}, 'sheen': {'ss_sheen', 'op_fuzz'}}
for n, cs in have.items():
    for c in names:
        if (T[n][c] > 1e-3) != (c in cs):
            print('FAIL', n, 'on', c, round(T[n][c], 4)); bad += 1
print('PASS' if not bad else 'FAIL'); sys.exit(bool(bad))
