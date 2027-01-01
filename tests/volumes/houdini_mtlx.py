# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V7: MaterialX volume nodes, built with Houdini's own VOPs, on a VDB and in a mesh.
#
#   hython tests/volumes/houdini_mtlx.py DIR [--mode cpu|cpu-wf|gpu]
#
# Slabs 2 thick seen head on through a parallel camera, where the answer is known: glow e per unit
# length and extinction t give e (1 - exp(-2 t)) / t (2 e when clear); absorption alone shows
# exp(-2 t) of the sky; scattering alone in an even sky shows the sky. The VDB's "density" is .5,
# its "heat" 300. Exit 0 on pass.
import argparse, math, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio
import hou

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEBUG='1', PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')

geo = hou.node('/obj').createNode('geo'); merge = geo.createNode('merge')
for i, (name, value) in enumerate((('density', .5), ('heat', 300))):
    v = geo.createNode('volume'); v.parm('name').set(name)
    v.parmTuple('size').set((2, 2, 2)); v.parm('samplediv').set(20)
    w = geo.createNode('volumewrangle'); w.setInput(0, v); w.parm('snippet').set(f'@{name}={value};')
    c = geo.createNode('convertvdb'); c.setInput(0, w); c.parm('conversion').set('vdb'); merge.setInput(i, c)
merge.geometry().saveToFile(D + '/slab.vdb')

lib = hou.node('/stage').createNode('materiallibrary')
def node(t, name, sig=None, field=None, **p):
    n = lib.createNode(t, name, force_valid_node_name=True)
    if sig: n.parm('signature').set(sig)
    for k, v in p.items():
        if isinstance(v, hou.Node): n.setNamedInput(k, v, 0)
        else:
            q = n.parmTuple(f'{k}_{sig}' if sig and n.parmTuple(f'{k}_{sig}') else k)
            q.set(v if isinstance(v, tuple) else (v,) * len(q))
    if field: n.parm('geomprop').set(field)
    return n
n = 0
def N(t, sig=None, **p):
    global n; n += 1
    return node(t, f'n{n}', sig, **p)
def times(v, field, kind): return N('mtlxmultiply', kind + 'FA', in1=v, in2=N('mtlxgeompropvalue', field=field))
def vol(name, **p): return node('mtlxvolume', name, **p)
ab = lambda v: N('mtlxabsorption_vdf', absorption=v)
sc = lambda v, a=0., g=0.: N('mtlxanisotropic_vdf', scattering=v, absorption=a, anisotropy=g)
gl = lambda v: N('mtlxuniform_edf', color=v)
E = (.4, .2, .1); S = .6  # S: the sky
# Materials are in ACEScg; husk's picture is Rec.709.
REC709 = np.array([[1.70505, -.62179, -.08326], [-.13026, 1.14080, -.01055], [-.02400, -.12897, 1.15297]])
slab = lambda e, t: np.array(e) * ((1 - math.exp(-2 * t)) / t if t else 2)
# name: material, sky, the answer on a VDB, in a mesh (None: not rendered there), warning expected
C = {
    'glow': (vol('glow', edf=gl(E)), 0, slab(E, 0) / 2, slab(E, 0), ''),
    'glow_smoke': (vol('glow_smoke', vdf=ab(1.5), edf=gl(E)), 0, slab(E, .75) / 2, slab(E, 1.5), ''),
    'glow_field': (vol('glow_field', vdf=ab(times((1.5,) * 3, 'density', 'vector3')), edf=gl(times(tuple(x / 1000 for x in E), 'heat', 'color3'))),
                   0, slab(E, .75) * .3, None, ''),
    'absorb': (vol('absorb', vdf=ab((1.,) * 3)), S, S * np.exp([-1.] * 3), S * np.exp([-2.] * 3), ''),
    'furnace': (vol('furnace', vdf=sc((1.5,) * 3, 0., .6)), S, S * np.ones(3), S * np.ones(3), ''),
    'combine': (vol('combine', vdf=N('mtlxmix', 'vdf', fg=ab((2.,) * 3), bg=ab((1.,) * 3), mix=.25) if 'vdf' in hou.nodeType(hou.vopNodeTypeCategory(), 'mtlxmix').definition().sections()['DialogScript'].contents()
                else N('mtlxmix', 'default'), edf=gl(E)), 0, slab(E, .625) / 2, slab(E, 1.25), ''),
    'lobes': (vol('lobes', vdf=N('mtlxadd', 'vdf', in1=sc((1.,) * 3, 0., .8), in2=sc((.5,) * 3, 0., -.3))), S, S * np.ones(3), S * np.ones(3), ''),
    'unknown': (vol('unknown', vdf=ab(1.), edf=N('mtlxconical_edf')), S, S * np.exp([-1.] * 3), S * np.exp([-2.] * 3), 'ND_conical_edf'),
}
lib.parm('materials').set(len(C))
for i, k in enumerate(C, 1): lib.parm(f'matnode{i}').set(k); lib.parm(f'matpath{i}').set('/m/' + k)
lib.parm('matpathprefix').set('')
if lib.errors(): sys.exit(str(lib.errors()))
lib.stage().Flatten().Export(D + '/mats.usda')
P = [(x, y, z) for z in (-1, 1) for y in (-1.2, 1.2) for x in (-1.2, 1.2)]
wrong = 0
def scene(sky, names):
    s = f'''#usda 1.0
(
    upAxis = "Y"
    metersPerUnit = 1
    subLayers = [@{D}/mats.usda@]
)
def RenderSettings "rs"
{{
    rel camera = </cam>
    int2 resolution = ({30 * len(names)}, 60)
    int pbrt:pixelSamples = 256
    int pbrt:maxDepth = 200
    bool pbrt:denoise = 0
}}
def Camera "cam"
{{
    token projection = "orthographic"
    float horizontalAperture = {30 * len(names)}
    float verticalAperture = 60
    float2 clippingRange = (1, 100)
    double3 xformOp:translate = ({1.5 * (len(names) - 1)}, 1.5, 20)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
'''
    if True: s += f'def DomeLight "sky"\n{{\n    float inputs:intensity = {sky}\n}}\n'
    for i, k in enumerate(names):
        over = k == 'overlap'; k = 'absorb' if over else k
        head = lambda y, m=None: f'''    rel material:binding = </m/{m or k}>
    double3 xformOp:translate = ({3 * i}, {y}, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
'''
        s += f'def Volume "v{i}" (prepend apiSchemas = ["MaterialBindingAPI"])\n{{\n{head(0) if not over else head(3).replace(', 0)', ', .3)')}'
        for g in ('density', 'heat'):
            s += f'    rel field:{g} = </v{i}/{g}>\n    def OpenVDBAsset "{g}"\n    {{\n        asset filePath = @{D}/slab.vdb@\n        token fieldName = "{g}"\n    }}\n'
        s += '}\n'
        if over: k = 'glow'
        if C[k][3] is not None:
            s += f'''def Mesh "b{i}" (prepend apiSchemas = ["MaterialBindingAPI"])
{{
{head(3)}    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
    int[] faceVertexIndices = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]
    point3f[] points = {P}
    uniform token subdivisionScheme = "none"
}}
'''
    return s
# A glowing mesh and absorbing smoke (.5) that reaches .3 further to the camera: both media at once.
e = np.array(E); over = math.exp(-.15) * e * (1 - math.exp(-.85)) / .5 + .3 * e * math.exp(-1)
C['overlap'] = (None, None, None, over, '')
white = ('furnace', 'lobes')  # apart: absorbing neighbours would take their light
for part, sky, names in (('dark', 0, [k for k in C if C[k][1] == 0] + ['overlap']), ('sky', S, [k for k in C if C[k][1] and k not in white]), ('white', S, white)):
    f = f'{D}/{part}_{a.mode}'
    open(f + '.usda', 'w').write(scene(sky, names))
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '--headlight', 'none', '-o', f + '.exr', f + '.usda'],
                       env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    open(f + '.log', 'w').write(log)
    if not os.path.exists(f + '.exr'): print('no picture', log[-800:]); sys.exit(1)
    im = oiio.ImageBuf(f + '.exr').get_pixels(oiio.FLOAT)[..., :3]
    for i, k in enumerate(names):
        for what, y, right in (('vdb', 45, C[k][2]), ('mesh', 15, C[k][3])):
            if right is None: continue
            right = REC709 @ right
            b = im[y - 8:y + 8, i * 30 + 7:i * 30 + 23]; m = b.mean((0, 1)); se = b.std((0, 1)) / 16
            off = (m / right - 1) * 100; lim = np.maximum(1., 400 * se / right); bad = bool((np.abs(off) > lim).any()); wrong += bad
            print(f'{"WRONG" if bad else "ok"} {k} {what}: {m.round(4)} right {np.round(right, 4)} off {off.round(2)} %')
        if C[k][4] and C[k][4] not in log: print('WRONG', k, 'no warning about', C[k][4]); wrong += 1
    for l in sorted({l[:190] for l in log.splitlines() if 'hdPunkRay problem: ' in l}): print('  ', l)
print('PASS' if not wrong else f'{wrong} WRONG'); sys.exit(bool(wrong))
