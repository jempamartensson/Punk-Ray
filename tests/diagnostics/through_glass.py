# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN 2c.1: passes of what is behind glass (punkray:through:<pass>, punkray:throughWeighted:<pass>).
#   hython tests/diagnostics/through_glass.py --out DIR [--mode cpu|cpu-wf|gpu] [--spp 256]
# A wall behind five panes: clear, frosted and colored glass, a mirror, and glass that passes stop at (pbrt:transmitAovs 0).
# The wall glows with its own color, so the light that comes through the glass is what the weighted color must be.
# Second render: pbrt:throughMirrors, where the mirror shows the wall behind the camera.
import argparse, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser()
ap.add_argument('--out', required=True); ap.add_argument('--mode', default='cpu'); ap.add_argument('--spp', type=int, default=256)
a = ap.parse_args(); D = os.path.join(os.path.abspath(a.out), 'through_' + a.mode); os.makedirs(D, exist_ok=True)
WALL, BACK, GREY = (.7, .35, .15), (.2, .5, .7), (.5, .5, .5)  # (grey behind the colored pane: a color that glows has another spectrum than a surface's)
V = {'glow': ('C<T[GS]>*O', 'lpe', 'color3f'), 'weighted': ('punkray:throughWeighted:albedo', 'raw', 'color3f'),
     'albedo': ('punkray:through:albedo', 'raw', 'color3f'), 'N': ('punkray:through:N', 'raw', 'normal3f'), 'P': ('punkray:through:P', 'raw', 'point3f'),
     'depth': ('punkray:through:depth', 'raw', 'float'), 'uv': ('punkray:through:uv', 'raw', 'float2'), 'first': ('albedo', 'raw', 'color3f')}
def quad(n, mat, x0, x1, y0, y1, z, back=False):
    p = [(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)]
    return mesh(n, mat, p[::-1] if back else p, [[0, 1, 2, 3]])
def pane(n, mat, x, w=.8, t=.1):
    p = [(x + i * w, j * 1.2, k * t) for k in (1, -1) for i, j in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    return mesh(n, mat, p, [[0, 1, 2, 3], [5, 4, 7, 6], [4, 0, 3, 7], [1, 5, 6, 2], [3, 2, 6, 7], [4, 5, 1, 0]])
def mesh(n, mat, p, f):
    return f'''def Mesh "{n}" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {{
    int[] faceVertexCounts = {[4] * len(f)}
    int[] faceVertexIndices = {sum(f, [])}
    point3f[] points = {p}
    uniform token subdivisionScheme = "none"
    rel material:binding = </{mat}> }}
'''
def glow(n, c):
    return f'''def Material "{n}" {{ token outputs:mtlx:surface.connect = </{n}/s.outputs:out>
    def Shader "s" {{ uniform token info:id = "ND_surface"
        token inputs:bsdf.connect = </{n}/d.outputs:out>
        token inputs:edf.connect = </{n}/e.outputs:out>
        token outputs:out }}
    def Shader "d" {{ uniform token info:id = "ND_oren_nayar_diffuse_bsdf"
        color3f inputs:color = {c}
        token outputs:out }}
    def Shader "e" {{ uniform token info:id = "ND_uniform_edf"
        color3f inputs:color = {c}
        token outputs:out }} }}
'''
def glass(n, inputs):
    return f'''def Material "{n}" {{ token outputs:mtlx:surface.connect = </{n}/s.outputs:out>
    def Shader "s" {{ uniform token info:id = "ND_open_pbr_surface_surfaceshader"
        {inputs}
        token outputs:out }} }}
'''
T = 'float inputs:transmission_weight = 1\nfloat inputs:specular_roughness = '
def render(name, mirrors):
    var = lambda n, s, t, d: f'''def RenderVar "{n}" {{ token dataType = "{d}"
        string sourceName = "{s}"
        token sourceType = "{t}"
        string driver:parameters:aov:name = "{n}" }}
'''
    text = ('#usda 1.0\n( upAxis = "Y" )\n' + glow('wall', WALL) + glow('back', BACK) + glow('grey', GREY) + glass('clear', T + '0') + glass('frosted', T + '.4')
        + glass('colored', T + '0\ncolor3f inputs:transmission_color = (.3, .8, .5)\nfloat inputs:transmission_depth = .4')
        + glass('mirror', 'float inputs:base_metalness = 1\nfloat inputs:specular_roughness = 0') + glass('stop', T + '0\nint inputs:pbrt:transmitAovs = 0')
        + quad('w', 'wall', -30, 30, -30, 30, -3) + quad('g', 'grey', -1.2, 1.2, -1.5, 1.5, -2.99) + quad('bs', 'back', -30, 30, 2.3, 30, -2.99) + quad('b', 'back', -30, 30, -30, 30, 14, True)
        + ''.join(pane('p%d' % i, m, 2 * i - 4) for i, m in enumerate(('clear', 'frosted', 'colored', 'mirror', 'stop')))
        + f'''def Camera "cam" {{ float2 clippingRange = (.1, 100)
    float focalLength = 40
    double3 xformOp:translate = (0, 0, 13)
    uniform token[] xformOpOrder = ["xformOp:translate"] }}
def Scope "Render" {{
    def RenderSettings "s" {{ rel camera = </cam>
        rel products = </Render/p>
        int2 resolution = (500, 150)
        string pbrt:device = "{'gpu' if a.mode == 'gpu' else 'cpu'}"
        bool pbrt:throughMirrors = {int(mirrors)}
        int pbrt:pixelSamples = {a.spp} }}
    def RenderProduct "p" {{ token productName = "{D}/{name}.exr"
        rel orderedVars = [{', '.join(f'</Render/{n}>' for n in ['C'] + list(V))}] }}
    ''' + var('C', 'C', 'raw', 'color3f') + ''.join(var(n, *v) for n, v in V.items()) + '}\n')
    open(f'{D}/{name}.usda', 'w').write(text.replace('{ ', '{\n').replace(' }', '\n}'))
    if os.path.exists(f'{D}/{name}.exr'):
        os.remove(f'{D}/{name}.exr')
    env = dict(os.environ, **({'PUNKRAY_INTEGRATOR_MODE': 'wavefront'} if a.mode == 'cpu-wf' else {}))
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/s', '-V2', f'{D}/{name}.usda'], env=env, capture_output=True, text=True, timeout=300)
    open(f'{D}/{name}.log', 'w').write(r.stdout + r.stderr)
    f = oiio.ImageInput.open(f'{D}/{name}.exr'); im = {}; s = 0
    if not f:
        sys.exit(f'FAIL no picture, see {D}/{name}.log')
    while f.seek_subimage(s, 0):
        sp = f.spec(); n = sp.channelnames[0].rpartition('.')[0] or sp.getattribute('name') or 'C'
        im[n] = np.asarray(f.read_image(s, 0, 0, sp.nchannels, 'float')).reshape(sp.height, sp.width, -1)[..., :3].astype('f8'); s += 1
    return im
im = render('plain', False); mi = render('mirrors', True); bad = []
H, W = im['C'].shape[:2]; px = 40 / 15.2908 * H / 13  # pixels per unit at the panes (the lens is widened to the picture's shape)
out = lambda c: np.array([[1.70505, -.62179, -.08326], [-.13026, 1.14080, -.01055], [-.02400, -.12897, 1.15297]]) @ c  # (ACEScg, as rendered, to the file's linear sRGB)
def at(img, x, y=0):
    cx, cy = int(W / 2 + x * px), int(H / 2 - y * px); return img[cy - 8:cy + 8, cx - 8:cx + 8].mean((0, 1))
def check(what, got, want, tol):
    got, want = np.atleast_1d(got), np.atleast_1d(np.asarray(want, 'f8')); ok = np.abs(got - want).max() <= tol
    print('%-46s %s, expected %s%s' % (what, got.round(4), want.round(4), '' if ok else '   <-- WRONG')); bad.extend([] if ok else [what])
places = {'no glass': (0, 1.55), 'clear': (-4, 0), 'frosted': (-2, 0), 'colored': (0, 0)}
for n, (x, y) in places.items():
    check(n + ': weighted color against the light', at(im['weighted'], x, y), at(im['glow'], x, y), .012)
    check(n + ': color', at(im['albedo'], x, y), out(GREY if n == 'colored' else WALL), .01)
    check(n + ': normal', at(im['N'], x, y), (0, 0, 1), .01)
    check(n + ': depth', at(im['depth'], x, y)[:1], 16, .05)
for n, i in (('first hit', 'first'), ('through', 'albedo')):
    check('blue wall, no glass, %s: color' % n, at(im[i], 0, 2.2), out(BACK), .01)
check('clear: what gets through', at(im['weighted'], -4)[0] / out(WALL)[0], .96 ** 2, .012)
check('mirror: its own depth', at(im['depth'], 2)[:1], 12.9, .05)
check('stopped at the glass: depth', at(im['depth'], 4)[:1], 12.9, .05)
check('mirrors too, mirror: color', at(mi['albedo'], 2), out(BACK), .01)
check('mirrors too, mirror: normal', at(mi['N'], 2), (0, 0, -1), .01)
check('mirrors too, no glass: color', at(mi['albedo'], 0, 1.55), out(WALL), .01)
rows = [np.concatenate([np.clip(i[k], 0, 1) for i, k in r], 1) for r in (((im, 'C'), (im, 'first')), ((im, 'albedo'), (im, 'weighted')), ((mi, 'albedo'), (mi, 'weighted')))]
g = np.concatenate(rows, 0); g = np.where(g <= .0031308, g * 12.92, 1.055 * g ** (1 / 2.4) - .055)
b = oiio.ImageBuf(oiio.ImageSpec(g.shape[1], g.shape[0], 3, 'uint8')); b.set_pixels(oiio.ROI(), g.astype('f4')); b.write(D + '/sheet.png')
print('FAIL' if bad else 'PASS'); sys.exit(bool(bad))
