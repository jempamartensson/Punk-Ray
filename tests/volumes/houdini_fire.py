# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V3: fire as glowing soot, through husk.
#
#   hython tests/volumes/houdini_fire.py DIR FILE.vdb [--mode cpu|cpu-wf|gpu]     (FILE: make_vdb.py's)
#
# The VDB's "gas" (.75 deep, 1500 K) as soot in front of a dark floor: its real brightness, colder and hotter, brightness,
# the fire as a light, a field that is no kelvin, one that isn't there, smoke. Exit 0 on pass.
import argparse, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('vdb'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEBUG='1', PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
P = [(x, y, z) for z in (-1.5, .5) for y in (-3, 3) for x in (-3, 3)]
field = lambda name, grid: f'''    def OpenVDBAsset "{name}" {{
        asset filePath = @{os.path.abspath(a.vdb)}@
        token fieldName = "{grid}"
    }}
'''
scene = '''#usda 1.0
( upAxis = "Z"
  metersPerUnit = 1 )
def Scope "Render" {
    def RenderSettings "Settings" {
        rel camera = </cam>
        int2 resolution = (128, 128)
        int pbrt:pixelSamples = 64
        int pbrt:maxDepth = 12
        bool pbrt:denoise = 0
        string pbrt:exportPath = "%(f)s.pbrt"
    }
}
def Camera "cam" {
    float focalLength = 100
    float horizontalAperture = 10
    float verticalAperture = 10
    float2 clippingRange = (0.01, 1000)
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def Mesh "wall" {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-9, -9, -2), (9, -9, -2), (9, 9, -2), (-9, 9, -2)]
    uniform token subdivisionScheme = "none"
    color3f[] primvars:displayColor = [(0.5, 0.5, 0.5)]
}
%(volume)s'''
soot = {'particleAmount': 'soot', 'particleAmountScale': 1e-5}  # opaque
cases = {'hot': soot, 'dim': {**soot, 'fireBrightness': .01}, 'hotter': {**soot, 'fireBrightness': .01, 'fireTemperatureScale': 1.2}, 'celsius': {**soot, 'fireBrightness': .01, 'fireTemperatureOffset': -273.15},
         'thin': {**soot, 'particleAmountScale': 1e-8}, 'cold': {**soot, 'fireTemperatureScale': .1}, 'smoke': (soot, 'no temperature'), 'nolight': {**soot, 'fireLights': False}}
bad = 0; pic = {}; GRID = 'temperature'
for name, more in cases.items():
    temperature = not isinstance(more, tuple); more = dict(more if temperature else more[0]); lights = more.pop('fireLights', True)
    f = f'{D}/fire_{name}'
    lines = ''.join(f'    {"string" if isinstance(v, str) else "float"} primvars:pbrt:{k} = {chr(34) + v + chr(34) if isinstance(v, str) else v} ( interpolation = "constant" )\n' for k, v in more.items())
    volume = 'def Volume "v" {\n    rel field:density = </v/density>\n' + ('    rel field:temperature = </v/temperature>\n' if temperature else '') + lines + field('density', 'gas') + (field('temperature', GRID) if temperature else '') + '}\n'
    text = scene % dict(f=f, volume=volume)
    if not lights: text = text.replace('        bool pbrt:denoise = 0\n', '        bool pbrt:denoise = 0\n        bool pbrt:fireLights = 0\n')
    open(f + '.usda', 'w').write(text)
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    said = sorted({l[:170] for l in log.split('\n') if re.search('never reaches|black smoke|hdpbrt failed|rror:', l)})
    if not os.path.exists(f + '.exr'): print(name, 'no picture', log[-300:]); bad += 1; continue
    p = oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[..., :3].astype(float); pic[name] = p[56:72, 56:72].mean((0, 1))
    exported = open(f + '.pbrt', errors='ignore').read() if os.path.exists(f + '.pbrt') else ''
    ok = bool(said) == (name in ('cold', 'smoke')) and 'particleamount" "soot"' in exported and ('"bool firelight" false' in exported) == (not lights)
    bad += not ok; print(f'{a.mode} {name:8} {pic[name].round(4)}  {"ok" if ok else "WRONG"}', *said[:2], flush=True)
if len(pic) == len(cases):
    def check(text, ok):
        global bad
        bad += not ok; print('ok   ' if ok else 'WRONG', text)
    l = np.arange(380, 781.)
    y = .821 * np.exp(-.5 * ((l - 568.8) * np.where(l < 568.8, .0213, .0247)) ** 2) + .286 * np.exp(-.5 * ((l - 530.9) * np.where(l < 530.9, .0613, .0322)) ** 2)  # (Wyman et al.'s fit of the eye's curve)
    nits = lambda T: 683 * (1.191042972e-16 / (l * 1e-9) ** 5 / np.expm1(1.438776877e-2 / (l * 1e-9 * T)) * 1e-9 * y).sum()
    lum = lambda c: float(np.dot(c, (.2126, .7152, .0722)))  # (linear Rec.709: no OCIO config here)
    for n, T, k in (('hot', 1500, 1), ('dim', 1500, .01), ('hotter', 1800, .01), ('celsius', 1773.15, .01)): check(f'{n}: {lum(pic[n]):.1f} cd/m2, a black body of {T} K {k * nits(T):.1f}', abs(lum(pic[n]) / (k * nits(T)) - 1) < .02)
    check('thin soot is dimmer', lum(pic['thin']) < .1 * lum(pic['hot']))
    check('no heat, no light', max(lum(pic['cold']), lum(pic['smoke'])) < 1e-3)
    check('the fire as a light or not: the same', abs(lum(pic['nolight']) / lum(pic['hot']) - 1) < .02)
sys.exit(bad > 0)
