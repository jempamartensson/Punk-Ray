# Copyright 2027 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Lamps with a scale in their transform, through husk: each against the same lamp made in that size, and squashed
ones (which have no such lamp) against a glowing mesh of the same shape.

  hython tests/lights/scaled_lamps.py DIR [--mode cpu|cpu-wf|gpu]

Exit 0 on pass: each within 1%."""
import argparse, math, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu', PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
def lamp(kind, size, scale=(1, 1, 1), more=''):
    return (f'def {kind} "l" (prepend apiSchemas = ["ShapingAPI"]) {{\nfloat inputs:intensity = 20\n' + ''.join(f'float inputs:{k} = {v}\n' for k, v in size.items()) + more +
            f'double3 xformOp:translate = (0, 0, .7)\nfloat xformOp:rotateX = 20\nfloat3 xformOp:scale = {scale}\nuniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX", "xformOp:scale"]\n}}\n')
def mesh(points, faces):  # (and a lamp too weak to see: a scene without any gets a white sky)
    return ('def SphereLight "none" {\nfloat inputs:intensity = 1e-9\nfloat inputs:radius = .01\ndouble3 xformOp:translate = (0, 0, 99)\nuniform token[] xformOpOrder = ["xformOp:translate"]\n}\n' 'def Mesh "l" (prepend apiSchemas = ["MaterialBindingAPI"]) {\nrel material:binding = </Glow>\nuniform token subdivisionScheme = "none"\n' f'point3f[] points = {points}\nint[] faceVertexCounts = {[len(f) for f in faces]}\nint[] faceVertexIndices = {[i for f in faces for i in f]}\n'
            'double3 xformOp:translate = (0, 0, .7)\nfloat xformOp:rotateX = 20\nuniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"]\n}\n')
n, m = 96, 48; turn = [2 * math.pi * k / n for k in range(n)]
def ball(x, y, z):  # (its corners outside the ellipsoid by as much as its faces are inside)
    p = [(0, 0, z)] + [(x * math.sin(v) * math.cos(u), y * math.sin(v) * math.sin(u), z * math.cos(v)) for v in (math.pi * j / m for j in range(1, m)) for u in turn] + [(0, 0, -z)]
    at = lambda j, k: 1 + (j - 1) * n + k % n
    return mesh(p, [(0, at(1, k), at(1, k + 1)) for k in range(n)] + [(at(j, k), at(j + 1, k), at(j + 1, k + 1), at(j, k + 1)) for j in range(1, m - 1) for k in range(n)] + [(at(m - 1, k), len(p) - 1, at(m - 1, k + 1)) for k in range(n)])
cone = 'float inputs:shaping:cone:angle = 40\n'
cases = {
    'sphere twice the size': (lamp('SphereLight', {'radius': .1}, (2, 2, 2)), lamp('SphereLight', {'radius': .2})),
    'sphere half the size': (lamp('SphereLight', {'radius': .4}, (.5, .5, .5)), lamp('SphereLight', {'radius': .2})),
    'disk': (lamp('DiskLight', {'radius': .1}, (3, 3, 3)), lamp('DiskLight', {'radius': .3})),
    'disk, a spot': (lamp('DiskLight', {'radius': .1}, (3, 3, 3), cone), lamp('DiskLight', {'radius': .3}, more=cone)),
    'tube': (lamp('CylinderLight', {'radius': .02, 'length': .3}, (3, 3, 3)), lamp('CylinderLight', {'radius': .06, 'length': .9})),
    'tube, longer only': (lamp('CylinderLight', {'radius': .05, 'length': .3}, (3, 1, 1)), lamp('CylinderLight', {'radius': .05, 'length': .9})),
    'panel': (lamp('RectLight', {'width': .2, 'height': .1}, (3, 2, 1)), lamp('RectLight', {'width': .6, 'height': .2})),
    'squashed disk': (lamp('DiskLight', {'radius': .4}, (1, .25, 1)), mesh([(.4 * math.cos(-u), .1 * math.sin(-u), 0) for u in turn], [list(range(n))])),
    'squashed sphere': (lamp('SphereLight', {'radius': .4}, (1, .3, .2)), ball(.4, .12, .08)),
}
text = f'''#usda 1.0
( upAxis = "Y" )
def RenderSettings "rs" {{
rel camera = </cam>
int2 resolution = (48, 48)
int pbrt:pixelSamples = 4096
bool pbrt:denoise = 0
}}
def Camera "cam" {{
token projection = "orthographic"
float2 clippingRange = (.01, 100)
float horizontalAperture = 20
float verticalAperture = 20
double3 xformOp:translate = (0, 0, .2)
uniform token[] xformOpOrder = ["xformOp:translate"]
}}
def Material "Glow" {{
token outputs:surface.connect = </Glow/s.outputs:surface>
def Shader "s" {{
uniform token info:id = "UsdPreviewSurface"
color3f inputs:emissiveColor = (20, 20, 20)
color3f inputs:diffuseColor = (0, 0, 0)
token outputs:surface
}}
}}
def Mesh "floor" {{
point3f[] points = [(-9, -9, 0), (9, -9, 0), (9, 9, 0), (-9, 9, 0)]
int[] faceVertexCounts = [4]
int[] faceVertexIndices = [0, 1, 2, 3]
uniform token subdivisionScheme = "none"
color3f[] primvars:displayColor = [(.5, .5, .5)]
}}
'''
jobs = []
for k, pair in enumerate(cases.values()):
    for w, l in zip('ab', pair):
        f = f'{D}/{k}{w}'; open(f + '.usda', 'w').write(text + l); jobs.append(f)
def render(f):
    if os.path.exists(f'{f}_{a.mode}.exr'): os.remove(f'{f}_{a.mode}.exr')
    r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '--headlight', 'none', '-o', f'{f}_{a.mode}.exr', f + '.usda'], env=env, capture_output=True, text=True)
    try: return oiio.ImageBuf(f'{f}_{a.mode}.exr').get_pixels(oiio.FLOAT)[..., :3].mean(2).astype(float)
    except Exception: print('no picture', f, (r.stdout + r.stderr)[-900:]); sys.exit(1)
from concurrent.futures import ThreadPoolExecutor
with ThreadPoolExecutor(1 if a.mode == 'gpu' else 4) as ex: pictures = list(ex.map(render, jobs))
wrong = 0
for k, name in enumerate(cases):
    p, q = (pictures[2 * k + i].reshape(4, 12, 4, 12).mean((1, 3)) for i in (0, 1)); off = abs(p - q).max() / q.mean(); bad = not off < .01; wrong += bad
    print(f'{"WRONG" if bad else "ok   "} {name}: {p.mean() / q.mean():.4f} of the light, {100 * off:.2f}% off at most', flush=True)
print('PASS' if not wrong else f'{wrong} WRONG'); sys.exit(bool(wrong))
