# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""CLOSUREPLAN C8 through Houdini: the "Filter Normal Map" checkbox, inputs:pbrt:filterNormals, and the renderer.
  hython tests/normalfilter/houdini.py --out DIR [--mode cpu|cpu-wf|gpu] [--parms]
A metal floor with fine bumps, seen from afar: filtered it must have the light of real bumps and much less noise. Bump graphs and
maps with flat parts must be reported. --parms: only the shader nodes' parameters, new and from before this one."""
import argparse, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser()
ap.add_argument('--out', required=True); ap.add_argument('--mode', default='cpu'); ap.add_argument('--parms', action='store_true')
a = ap.parse_args(); D = os.path.join(os.path.abspath(a.out), 'houdini_' + a.mode); os.makedirs(D, exist_ok=True)
bad = []
def check(what, ok, more=''):
    print('%-58s %s %s' % (what, 'ok' if ok else 'WRONG', more)); bad.extend([] if ok else [what])

if a.parms:
    import hou
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../houdini/scripts/python'))
    import punkray_houdini as ph
    lib = hou.node('/stage').createNode('materiallibrary')
    for t in ('mtlxstandard_surface', 'mtlxopen_pbr_surface'):
        n = lib.createNode(t, t)
        ph.add_material_parms(n); check(t + ': has the checkbox', bool(n.parm(ph.FILTER)))
        g = n.parmTemplateGroup(); g.remove(ph.FILTER); n.setParmTemplateGroup(g)
        ph.add_material_parms(n)
        check(t + ': an older node gets it', bool(n.parm(ph.FILTER)) and bool(n.parm(ph.TOGGLE)))
        water = [p.name() for p in ph._water_parms()]; g = n.parmTemplateGroup()  # (from before the filter and water)
        for p in [ph.FILTER] + water: g.remove(p)
        n.setParmTemplateGroup(g); ph.add_material_parms(n); ph.add_material_parms(n)
        check(t + ': one from before water gets all', all(n.parm(p) for p in [ph.FILTER] + water))
        names = [p.name() for p in n.parms()]; check(t + ': once', len(names) == len(set(names)))
        n.parm(ph.FILTER).set(1)
    lib.parm('matpathprefix').set('/m/'); lib.parm('fillmaterials').pressButton()
    st = lib.stage(); got = [p.GetAttribute('inputs:pbrt:filterNormals').Get() for p in st.Traverse() if p.GetAttribute('inputs:pbrt:filterNormals')]
    check('written to USD', len(got) == 2 and all(v == 1 for v in got), str(got))
    print('PASS' if not bad else 'FAIL'); sys.exit(len(bad))

N = 256
def write(name, sx, sy):
    n = np.dstack([-sx, -sy, np.ones_like(sx)]); n /= np.linalg.norm(n, axis=2, keepdims=True)
    o = oiio.ImageOutput.create(f'{D}/{name}'); o.open(f'{D}/{name}', oiio.ImageSpec(N, N, 3, 'uint16'))
    o.write_image((n * .5 + .5).astype('f4')); o.close()
rng = np.random.default_rng(5); f = np.fft.fftfreq(N) * N; fy, fx = np.meshgrid(f, f, indexing='ij'); f0 = N / 24
s = np.fft.fft2(rng.normal(size=(N, N))) * np.exp(-.5 * ((np.hypot(fx, fy) - f0) / (f0 / 3)) ** 2)
sx, sy = np.fft.ifft2(2j * np.pi * fx * s).real, np.fft.ifft2(2j * np.pi * fy * s).real; k = .15 / np.sqrt((sx ** 2 + sy ** 2).mean() / 2)
write('bumps.png', sx * k, sy * k)
x = np.arange(N) % 32; e = np.where(x < 3, .5, np.where(x >= 29, -.5, 0.)); write('tiles.png', np.tile(e, (N, 1)), np.tile(e[:, None], (1, N)))
IMG = '''def Shader "i" { uniform token info:id = "ND_image_vector3"
        asset inputs:file = @%s@
        vector3f outputs:out }
    def Shader "n" { uniform token info:id = "ND_normalmap_float"
        vector3f inputs:in.connect = </m/i.outputs:out>
        vector3f outputs:out }'''
BUMP = '''def Shader "h" { uniform token info:id = "ND_noise2d_float"
        float outputs:out }
    def Shader "n" { uniform token info:id = "ND_bump_vector3"
        float inputs:height.connect = </m/h.outputs:out>
        vector3f outputs:out }'''
def render(name, nodes, filt, spp=16):
    text = '''#usda 1.0
( upAxis = "Y" )
def Material "m" { token outputs:mtlx:surface.connect = </m/s.outputs:out>
    def Shader "s" { uniform token info:id = "ND_standard_surface_surfaceshader"
        float inputs:metalness = 1
        float inputs:specular_roughness = 0.3
        int inputs:pbrt:filterNormals = %d
        vector3f inputs:normal.connect = </m/n.outputs:out>
        token outputs:out }
    %s }
def Mesh "floor" ( prepend apiSchemas = ["MaterialBindingAPI"] ) { int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-100, 0, 100), (100, 0, 100), (100, 0, -100), (-100, 0, -100)]
    texCoord2f[] primvars:st = [(0, 0), (160, 0), (160, 160), (0, 160)] ( interpolation = "faceVarying" )
    uniform token subdivisionScheme = "none"
    rel material:binding = </m> }
def DistantLight "sun" { float inputs:intensity = 5
    float inputs:angle = 2
    float3 xformOp:rotateXYZ = (-130, 0, 0)
    uniform token[] xformOpOrder = ["xformOp:rotateXYZ"] }
def Camera "cam" { float focalLength = 50
    float horizontalAperture = 20
    float verticalAperture = 15
    double3 xformOp:translate = (0, 120, 143)
    float3 xformOp:rotateXYZ = (-40, 0, 0)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"] }
def Scope "Render" {
    def RenderSettings "s" { rel camera = </cam>
        rel products = </Render/p>
        int2 resolution = (160, 120)
        int pbrt:samplesPerPixel = %d
        token pbrt:device = "%s" }
    def RenderProduct "p" { token productName = "%s/%s.exr"
        rel orderedVars = </Render/C> }
    def RenderVar "C" { token dataType = "color3f"
        string sourceName = "C"
        string driver:parameters:aov:name = "C"
        token sourceType = "raw" } }
''' % (filt, nodes, spp, 'gpu' if a.mode == 'gpu' else 'cpu', D, name)
    open(f'{D}/{name}.usda', 'w').write(text.replace('{ ', '{\n').replace(' }', '\n}'))
    if os.path.exists(f'{D}/{name}.exr'): os.remove(f'{D}/{name}.exr')
    env = dict(os.environ, **({'PUNKRAY_INTEGRATOR_MODE': 'wavefront'} if a.mode == 'cpu-wf' else {}))
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/s', '--headlight', 'none', '-V2', f'{D}/{name}.usda'], env=env, capture_output=True, text=True, timeout=200)
    log = r.stdout + r.stderr; open(f'{D}/{name}.log', 'w').write(log)
    f = oiio.ImageInput.open(f'{D}/{name}.exr')
    if not f: sys.exit(f'FAIL no picture, see {D}/{name}.log')
    sp = f.spec(); return np.asarray(f.read_image(0, 0, 0, sp.nchannels, 'float')).reshape(sp.height, sp.width, -1)[..., 1].astype('f8'), log
off, l0 = render('off', IMG % f'{D}/bumps.png', 0); on, l1 = render('on', IMG % f'{D}/bumps.png', 1)
rough = lambda im: np.abs(im[1:] - im[:-1]).mean() / im.mean()
check('a picture', off.mean() > 1e-3, '%.4f' % off.mean())
# Real bumps give 7.9% more light here than the map read at points, which loses some (geometry.py --alpha .09 --lights 40
# --views 50: map -8.1%, filtered -0.9%).
check('the light of real bumps', abs(on.mean() / off.mean() - 1.079) < .025, '%+.1f%%' % (100 * (on.mean() / off.mean() - 1)))
check('less pixel noise', rough(on) < .7 * rough(off), '%.3f -> %.3f' % (rough(off), rough(on)))
check('no complaints', 'filterNormals' not in l0 + l1 and 'evenly bumpy' not in l0 + l1)
check('tiles are reported', 'evenly bumpy' in render('tiles', IMG % f'{D}/tiles.png', 1, 4)[1])
check('bump graphs are reported', 'filterNormals' in render('bump', BUMP, 1, 4)[1])
print('PASS' if not bad else 'FAIL'); sys.exit(len(bad))
