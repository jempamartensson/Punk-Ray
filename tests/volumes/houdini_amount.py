# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V5: a volume's density as an amount of particles (pbrt:particleAmount), with their sizes from a field, through husk.
#
#   hython tests/volumes/houdini_amount.py DIR FILE.vdb [--mode cpu|cpu-wf|gpu]     (FILE: make_vdb.py's)
#
# Air bubbles in a box of water with a dielectric priority, over a dark floor, seen from above. Exit 0 on pass.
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
        int pbrt:pixelSamples = 32
        int pbrt:maxDepth = 12
        bool pbrt:denoise = 0
        string pbrt:exportPath = "%(f)s.pbrt"
    }
}
def Camera "cam" {
    float focalLength = 50
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def DomeLight "sky" {
    float inputs:intensity = 1
}
def Mesh "floor" {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-9, -9, -1.6), (9, -9, -1.6), (9, 9, -1.6), (-9, 9, -1.6)]
    uniform token subdivisionScheme = "none"
    color3f[] primvars:displayColor = [(0.02, 0.02, 0.02)]
}
def Mesh "water" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
    int[] faceVertexIndices = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]
    point3f[] points = %(P)s
    uniform token subdivisionScheme = "none"
    int primvars:pbrt:dielectricPriority = 1
    rel material:binding = </m>
}
def Material "m" {
    token outputs:mtlx:surface.connect = </m/s.outputs:out>
    def Shader "s" {
        uniform token info:id = "ND_open_pbr_surface_surfaceshader"
        token outputs:out
        float inputs:transmission_weight = 1
        float inputs:specular_roughness = 0
        string inputs:pbrt:water = "pure"
    }
}
%(volume)s'''
# The VDB holds 1e5 times a share of space and a radius in metres: units of 1e-5 m make both right.
base = {'particleAmount': 'volumefraction', 'phaseFunction': 'mie', 'particle': 'bubble', 'particleDiameter': 40., 'particleSpread': .2,
        'particleMetersPerUnit': 1e-5, 'particleAmountScale': 1.}
cases = {'clear': None, 'bubbles': {**base, 'particleSizeField': 'radius'}, 'one_size': base, 'no_field': {**base, 'particleSizeField': 'nothing'},
         'outside': {**base, 'insideDielectrics': False}, 'twice': {**base, 'particleAmountScale': 2.}}
bad = 0; pic = {}
for name, more in cases.items():
    f = f'{D}/amount_{name}'; volume = ''
    if more is not None:
        lines = ''.join(f'    {"string" if isinstance(v, str) else "bool" if isinstance(v, bool) else "float"} primvars:pbrt:{k} = {chr(34) + v + chr(34) if isinstance(v, str) else int(v) if isinstance(v, bool) else v}\n' for k, v in more.items())
        volume = 'def Volume "v" {\n    rel field:radius = </v/radius>\n    rel field:density = </v/density>\n' + lines + field('density', 'bubbles') + field('radius', 'radius') + '}\n'
    open(f + '.usda', 'w').write(scene % dict(f=f, P=str(P), volume=volume))
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    said = [l for l in log.split('\n') if re.search(r'hdPunkRay problem: |warning.?\S*:|error.?\S*:', l, re.I)]
    if not os.path.exists(f + '.exr'): print(name, 'no picture', log[-400:]); bad += 1; continue
    pic[name] = oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[40:88, 40:88, :3].astype(float).mean((0, 1))
    text = open(f + '.pbrt', errors='ignore').read()
    ok = bool(said) == (name == 'no_field') and ('"string particleamount" "volumefraction"' in text) == (more is not None)
    ok = ok and ('"string particlesizegrid"' in text) == (name == 'bubbles') and ('"bool punkrayindielectric" true' in text) == (name not in ('clear', 'outside'))
    bad += not ok; print(f'{a.mode} {name:9} {pic[name].round(4)}  {"ok" if ok else "WRONG"}', *said[:2], flush=True)
def check(text, ok):
    global bad
    bad += not ok; print('ok   ' if ok else 'WRONG', text)
if len(pic) == len(cases):
    m = {k: v.mean() for k, v in pic.items()}
    check('bubbles brighten the water', m['one_size'] > 1.1 * m['clear'])
    check('twice as many, brighter still', m['twice'] > 1.05 * m['one_size'])
    check('their sizes matter', abs(m['bubbles'] / m['one_size'] - 1) > .02)
    check('outside the water only: as clear water', abs(m['outside'] / m['clear'] - 1) < .03)
    check('a field that is missing: one size', abs(m['no_field'] / m['one_size'] - 1) < .02)
sys.exit(bad > 0)
