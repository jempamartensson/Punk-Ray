# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V4: the shader input pbrt:water through husk.
#
#   hython tests/volumes/houdini_water.py DIR [--mode cpu|cpu-wf|gpu]
#
# A box of water 2 deep over a white floor, seen from above, as OpenPBR and as
# Standard Surface; metres per unit; a type that doesn't exist and a material that
# doesn't refract are reported. Exit 0 on pass.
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
    color3f[] primvars:displayColor = [(0.8, 0.8, 0.8)]
}
def Mesh "water" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
    int[] faceVertexIndices = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]
    point3f[] points = %(P)s
    uniform token subdivisionScheme = "none"
    rel material:binding = </m>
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
SS, PBR = 'ND_standard_surface_surfaceshader', 'ND_open_pbr_surface_surfaceshader'
clear = {SS: {'transmission': 1., 'specular_roughness': 0., 'base': 0.}, PBR: {'transmission_weight': 1., 'specular_roughness': 0.}}
cases = {'glass': (PBR, {}), 'pure': (PBR, {'pbrt:water': 'pure'}), 'pure_ss': (SS, {'pbrt:water': 'pure'}),
         'coast': (PBR, {'pbrt:water': '5C'}), 'mud': (PBR, {'pbrt:water': 'pure', 'pbrt:waterSediment': 20.}),
         'small': (PBR, {'pbrt:water': 'pure', 'pbrt:waterMetersPerUnit': .01}),
         'wrong': (PBR, {'pbrt:water': 'soup'}), 'solid': (PBR, {'pbrt:water': 'pure', 'transmission_weight': 0.})}
bad = 0; pic = {}
for name, (kind, more) in cases.items():
    f = f'{D}/water_{name}'; inputs = ''.join(f'        {"string" if isinstance(v, str) else "float"} inputs:{k} = {chr(34) + v + chr(34) if isinstance(v, str) else v}\n' for k, v in {**clear[kind], **more}.items())
    open(f + '.usda', 'w').write(scene % dict(f=f, P=str(P), id=kind, inputs=inputs))
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    said = [l for l in log.split('\n') if re.search('hdPunkRay problem: |warning.?\\S*:|error.?\\S*:', l, re.I)]
    if not os.path.exists(f + '.exr'): print(name, 'no picture', log[-300:]); bad += 1; continue
    pic[name] = oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[128:256, 128:256, :3].astype(float).mean((0, 1))
    text = open(f + '.pbrt', errors='ignore').read() if os.path.exists(f + '.pbrt') else ''
    water = '"string type" "water"' in text and '"spectrum eta" "water"' in text
    ok = (bool(said) and not water) if name in ('wrong', 'solid') else not said and water == (name != 'glass')
    bad += not ok; print(f'{a.mode} {name:8} {pic[name].round(4)}  {"ok" if ok else "WRONG"}', *said[:2], flush=True)
if len(pic) == len(cases):
    def check(text, ok):
        global bad
        bad += not ok; print('ok   ' if ok else 'WRONG', text)
    ratio = pic['pure'] / pic['small']
    check(f'2 m of water takes red first: {ratio.round(3)}', ratio[0] < .6 and ratio[0] < ratio[1] < ratio[2] + .02)
    check('Standard Surface as OpenPBR', np.abs(pic['pure_ss'] / pic['pure'] - 1).max() < .02)
    check('coastal water differs', np.abs(pic['coast'] / pic['pure'] - 1).max() > .1)
    check('sediment differs', np.abs(pic['mud'] / pic['pure'] - 1).max() > .1)
sys.exit(bad > 0)
