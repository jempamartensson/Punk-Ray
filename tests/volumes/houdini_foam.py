# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V6: foam on a surface, the shader inputs pbrt:foam*, through husk.
#
#   hython tests/volumes/houdini_foam.py DIR [--mode cpu|cpu-wf|gpu]
#
# A box of water over a white floor, seen from above, with foam on it: how much is covered, a point attribute that
# goes from 0 to 1 across the box, thickness; foam on a dark solid; glass that isn't water. Exit 0 on pass.
import argparse, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEBUG='1',  # (husk hides warnings)
           PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
P = [(x, y, z) for z in (-20, 20) for y in (0, 2) for x in (-20, 20)]
scene = '''#usda 1.0
( upAxis = "Y"
  metersPerUnit = 1 )
def Scope "Render" {
    def RenderSettings "Settings" {
        rel camera = </cam>
        int2 resolution = (384, 384)
        int pbrt:pixelSamples = 16
        int pbrt:maxDepth = 16
        bool pbrt:denoise = 0
        string pbrt:exportPath = "%(f)s.pbrt"
   
}
}
def Camera "cam" {
    float focalLength = 50
    double3 xformOp:translate = (0, 12, 0)
    float3 xformOp:rotateXYZ = (-90, 0, 0)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
}
def DomeLight "sky" {
    float inputs:intensity = 1
}
def Mesh "floor" {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-30, -0.01, 30), (30, -0.01, 30), (30, -0.01, -30), (-30, -0.01, -30)]
    uniform token subdivisionScheme = "none"
    color3f[] primvars:displayColor = [(0.05, 0.05, 0.05)]
}
def Mesh "water" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
    int[] faceVertexIndices = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]
    point3f[] points = %(P)s
    uniform token subdivisionScheme = "none"
    rel material:binding = </m>
    float[] primvars:foam = [0, 1, 0, 1, 0, 1, 0, 1] ( interpolation = "vertex" )
}
def Material "m" {
    token outputs:mtlx:surface.connect = </m/s.outputs:out>
    def Shader "s" {
    uniform token info:id = "%(id)s"
        token outputs:out
%(inputs)s   
}
}
'''
PBR = 'ND_open_pbr_surface_surfaceshader'
clear = {'transmission_weight': 1., 'specular_roughness': 0.}; water = {**clear, 'pbrt:water': 'pure'}; solid = {'base_color': None, 'specular_weight': 0.}
full = {'pbrt:foamAmount': 1., 'pbrt:foamThickness': 20.}
cases = {'water': water, 'none': {**water, 'pbrt:foamAmount': 0.}, 'full': {**water, **full}, 'half': {**water, **full, 'pbrt:foamAmount': .5},
         'thin': {**water, **full, 'pbrt:foamThickness': 1.}, 'across': {**water, **full, 'pbrt:foamAttribute': 'foam'},
         'acrosshalf': {**water, **full, 'pbrt:foamAmount': .5, 'pbrt:foamAttribute': 'foam'}, 'glass': {**clear, **full}, 'sand': {**solid, **full}, 'bare': solid, 'sandhalf': {**solid, **full, 'pbrt:foamAmount': .5},
         'sandacross': {**solid, **full, 'pbrt:foamAttribute': 'foam'}, 'sandacrosshalf': {**solid, **full, 'pbrt:foamAmount': .5, 'pbrt:foamAttribute': 'foam'}}
def line(k, v):
    if k == 'base_color': return '        color3f inputs:base_color = (0.05, 0.05, 0.05)\n'
    return f'        string inputs:{k} = "{v}"\n' if isinstance(v, str) else f'        float inputs:{k} = {v}\n'
bad = 0; pic = {}
for name, inputs in cases.items():
    f = f'{D}/foam_{name}'
    open(f + '.usda', 'w').write(scene % dict(f=f, P=str(P), id=PBR, inputs=''.join(line(k, v) for k, v in inputs.items())))
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    said = [l for l in log.split('\n') if re.search('hdPunkRay problem: |warning.?\\S*:|error.?\\S*:|not layers', l, re.I)]
    if not os.path.exists(f + '.exr'): print(name, 'no picture', log[-300:]); bad += 1; continue
    p = oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[128:256, 64:320, :3].astype(float); pic[name] = p.mean((0, 2))  # across x
    text = open(f + '.pbrt', errors='ignore').read() if os.path.exists(f + '.pbrt') else ''
    ok = not said and (' = foam ' in text) == (inputs.get('pbrt:foamAmount', 0) > 0)
    bad += not ok; print(f'{a.mode} {name:10} {pic[name].mean():.4f}  {"ok" if ok else "WRONG"}', *said[:2], flush=True)
if len(pic) == len(cases):
    m = {k: v.mean() for k, v in pic.items()}
    def check(text, ok):
        global bad
        bad += not ok; print('ok   ' if ok else 'WRONG', text)
    check('no foam changes nothing', abs(m['none'] / m['water'] - 1) < .01)
    # (On water half is more than half: light that got in through a clear patch lights the foam from below.)
    check(f'half is half on a solid: {m["sandhalf"]:.4f} {(m["sand"] + m["bare"]) / 2:.4f}', abs(m['sandhalf'] / ((m['sand'] + m['bare']) / 2) - 1) < .01)
    check('and more on water', (m['full'] + m['water']) / 2 < m['half'] < m['full'])
    check('thin foam lets water show', m['water'] < m['thin'] < .8 * m['full'])
    want = m['full'] - m['water']; x, y = (np.polyfit(np.arange(256), pic[k], 1)[0] * 256 for k in ('sandacross', 'sandacrosshalf'))
    check(f'the attribute: brighter across {x:.4f}, half of it {y:.4f}', x > .02 and abs(y / x - .5) < .04)
    check('its middle is half', abs(m['sandacross'] / m['sandhalf'] - 1) < .01)
    check('foam on a solid', m['sand'] > m['bare'] + .5 * want)
sys.exit(bad > 0)
