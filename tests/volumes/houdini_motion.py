# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Motion blur of volumes through husk: velocity fields, moving prims, and the settings that change them.

  hython tests/volumes/houdini_motion.py DIR [--mode cpu|cpu-wf|gpu]

Smoke that only absorbs, in front of an even sky, moves sideways by whole pixels. The right picture is the
still one, shifted and averaged over the shutter. At 30 frames a second, so that the plugin has to read it.
Exit 0 on pass."""
import argparse, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
import hou
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu', PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
V = 15.  # units a second: .5 a frame; the shutter is half a frame, -.25 to .25
geo = hou.node('/obj').createNode('geo')
def grids(fields, file, join=None):
    merge = geo.createNode('merge'); k = 0
    for name, code in fields:
        v = geo.createNode('volume'); v.parm('name').set(name); v.parm('samplediv').set(40)
        w = geo.createNode('volumewrangle'); w.setInput(0, v); w.parm('snippet').set(f'@{name.replace(".", "_") if "." in name else name} = {code};' if '.' not in name else f'f@density = {code};')
        if '.' in name: v.parm('name').set('density'); r = geo.createNode('attribwrangle'); r.setInput(0, w); r.parm('class').set('primitive'); r.parm('snippet').set(f's@name = "{name}";'); w = r
        c = geo.createNode('convertvdb'); c.setInput(0, w); c.parm('conversion').set('vdb'); merge.setInput(k, c); k += 1
    out = merge
    if join:
        out = geo.createNode('vdbvectormerge'); out.setInput(0, merge)
        for i in 'xyz': out.parm(f'{i}group').set(f'@name={join}.{i}')
        out.parm('merge_name').set(join)
    g = out.geometry(); print(file, [p.attribValue('name') for p in g.prims()], out.errors()); g.saveToFile(f'{D}/{file}')
smoke = ('density', 'length(@P * set(1, 1.3, 1)) < .35 ? 4 : 0')
vel = [(f'vel.{i}', f'@density * 0 + {V if i == "x" else 1e-9}') for i in 'xyz']
grids([smoke, *vel], 'vector.vdb', 'vel'); grids([smoke, *vel], 'scalars.vdb'); grids([smoke], 'plain.vdb')
C = {  # file, fields, its own move (units a frame), primvars, how far it goes in the shutter
    'still': ('plain', ['density'], 0, '', 0), 'vector': ('vector', ['density', 'vel'], 0, '', .25), 'scalars': ('scalars', ['density', 'vel.x', 'vel.y', 'vel.z'], 0, '', .25),
    'moved': ('plain', ['density'], .5, '', .25), 'both': ('vector', ['density', 'vel'], .5, '', .5), 'against': ('vector', ['density', 'vel'], -.5, '', 0),
    'off': ('vector', ['density', 'vel'], 0, 'custom int primvars:pbrt:motionBlur = 0', 0), 'scale': ('vector', ['density', 'vel'], 0, 'float primvars:pbrt:velocityBlurScale = 2', .5),
    'karma': ('vector', ['density', 'vel'], 0, 'float primvars:karma:object:volumevblurscale = 2', .5), 'zero': ('vector', ['density', 'vel'], 0, 'float primvars:pbrt:velocityBlurScale = 0', 0)}
R = 40; n = len(C)  # pixels a unit; a cell is 2 units
s = f'''#usda 1.0
( timeCodesPerSecond = 30
  startTimeCode = 1
  endTimeCode = 1 )
def RenderSettings "rs" {{
    rel camera = </cam>
    int2 resolution = ({2 * R * n}, {R + R // 2})
    int pbrt:pixelSamples = 1024
    bool pbrt:denoise = 0
}}
def Camera "cam" {{
    token projection = "orthographic"
    float horizontalAperture = {20 * n}
    float verticalAperture = 15
    float2 clippingRange = (1, 100)
    double shutter:open = -.25
    double shutter:close = .25
    double3 xformOp:translate = ({n - 1}, 0, 20)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
def DomeLight "sky" {{
    float inputs:intensity = 1
}}
def Material "m" {{ }}
'''
for i, (name, (file, fields, move, pv, _)) in enumerate(C.items()):
    at = f'double3 xformOp:translate = ({2 * i}, 0, 0)' if not move else f'double3 xformOp:translate.timeSamples = {{ 0: ({2 * i - move}, 0, 0), 1: ({2 * i}, 0, 0), 2: ({2 * i + move}, 0, 0) }}'
    s += f'def Volume "{name}" {{\n    {at}\n    uniform token[] xformOpOrder = ["xformOp:translate"]\n    color3f[] primvars:displayColor = [(0, 0, 0)]\n    {pv}\n'
    for g in fields:
        p = g.replace('.', '_'); s += f'    rel field:{g.replace(".", "_")} = </{name}/{p}>\n    def OpenVDBAsset "{p}" {{\n        asset filePath = @{D}/{file}.vdb@\n        token fieldName = "{g}"\n    }}\n'
    s += '}\n'
f = f'{D}/motion_{a.mode}'; open(f + '.usda', 'w').write(s)
if os.path.exists(f + '.exr'): os.remove(f + '.exr')
r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '-f', '1', '--headlight', 'none', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True)
log = r.stdout + r.stderr; open(f + '.log', 'w').write(log)
if not os.path.exists(f + '.exr'): print('no picture', log[-1500:]); sys.exit(1)
for l in sorted({l[:200] for l in log.splitlines() if 'hdPunkRay' in l}): print('  ', l)
im = oiio.ImageBuf(f + '.exr').get_pixels(oiio.FLOAT)[..., :3].mean(2).astype(float); wrong = 0
cell = lambda i: im[:, 2 * R * i:2 * R * (i + 1)]
still = cell(0)
for i, (name, c) in enumerate(C.items()):
    px = c[4] * R; k = int(round(px / 2)); w = np.ones(2 * k + 1); w[[0, -1]] = .5 if k else 1
    right = sum(x * np.roll(still, j, 1) for x, j in zip(w / w.sum(), range(-k, k + 1)))
    off = np.sqrt(((cell(i) - right) ** 2).mean()); motion = np.sqrt(((still - right) ** 2).mean()); mean = cell(i).mean() / right.mean() - 1
    bad = off > .012 or abs(mean) > .002; wrong += bad
    print(f'{"WRONG" if bad else "ok"} {name}: off {off:.4f}, mean {mean * 100:+.2f} % (still would be off {motion:.4f})')
print('PASS' if not wrong else f'{wrong} WRONG'); sys.exit(bool(wrong))
