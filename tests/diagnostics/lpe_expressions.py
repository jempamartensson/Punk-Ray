# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN 2c.2: light path expressions, on a glass, a mirror and a coated ball on a diffuse floor under one lamp.
#   hython tests/diagnostics/lpe_expressions.py --out DIR [--mode cpu|cpu-wf|gpu] [--spp 256]
# Writes a picture with every expression side by side, and their means. Three that share out all paths must sum to the beauty.
import argparse, os, subprocess, sys
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser()
ap.add_argument('--out', required=True); ap.add_argument('--mode', default='cpu'); ap.add_argument('--spp', type=int, default=256)
a = ap.parse_args(); D = os.path.join(os.path.abspath(a.out), a.mode); os.makedirs(D, exist_ok=True)
E = {'direct': 'C<RD>L', 'caustics': 'CDS+L', 'in_mirror': 'C<RS>+<RD>.*L', 'through_glass': 'C<TS>+<RD>.*L', 'coat': "C<R.'coat'>.*L",
     'one': 'C[DGV].*[LO]', 'two': 'CS.*[LO]', 'three': 'C[LO]', 'key': "C<RD>S*<L.'key'>", 'open': 'unoccluded;C<RD>L',
     'varnish': "C<R.'varnish'>.*L", 'dirt': "C<R.'dirt'>.*L", 'smoke': "C<V.'smoke'>.*L", 'sss': "C<T.'sss'>.*L"}  # (labels of our own, on 'named' and the cloud)
CLOUD = os.environ['HFS'] + '/houdini/usd/scenes/noise_sampler/cloud.vdb'
RAW = {'raw': 'punkray:rawBeauty', 'residual': 'punkray:residual'}
ball = lambda n, x, mat, r=1, z=0: f'''def Sphere "{n}" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {{ double radius = {r}
    rel material:binding = </{mat}>
    double3 xformOp:translate = ({x}, {r}, {z})
    uniform token[] xformOpOrder = ["xformOp:translate"] }}
'''
mat = lambda n, inputs: f'''def Material "{n}" {{ token outputs:mtlx:surface.connect = </{n}/s.outputs:out>
    def Shader "s" {{ uniform token info:id = "ND_open_pbr_surface_surfaceshader"
        {inputs}
        token outputs:out }} }}
'''
var = lambda n, src, t: f'''def RenderVar "{n}" {{ token dataType = "color3f"
        string sourceName = "{src}"
        token sourceType = "{t}"
        string driver:parameters:aov:name = "{n}" }}
'''
text = ('#usda 1.0\n( upAxis = "Y" )\n' + mat('floor', 'color3f inputs:base_color = (.6, .6, .6)\nfloat inputs:specular_weight = 0')
    + mat('glass', 'float inputs:transmission_weight = 1\nfloat inputs:specular_roughness = 0')
    + mat('mirror', 'float inputs:base_metalness = 1\ncolor3f inputs:base_color = (.9, .9, .9)\nfloat inputs:specular_roughness = 0')
    + mat('coated', 'color3f inputs:base_color = (.7, .1, .05)\nfloat inputs:coat_weight = 1\nfloat inputs:coat_roughness = .1')
    + ball('a', -2.3, 'glass') + ball('b', 0, 'mirror') + ball('c', 2.3, 'coated')
    + mat('skin', 'color3f inputs:subsurface_color = (.8, .4, .3)\nfloat inputs:subsurface_weight = 1\nfloat inputs:subsurface_radius = .1')
    + '''def Material "named" { token outputs:mtlx:surface.connect = </named/s.outputs:out>
    def Shader "s" { uniform token info:id = "ND_surface"
        token inputs:bsdf.connect = </named/l.outputs:out>
        token outputs:out }
    def Shader "l" { uniform token info:id = "ND_layer_bsdf"
        token inputs:top.connect = </named/v.outputs:out>
        token inputs:base.connect = </named/d.outputs:out>
        token outputs:out }
    def Shader "v" { uniform token info:id = "ND_dielectric_bsdf"
        float2 inputs:roughness = (.04, .04)
        string inputs:pbrt:aov = "varnish"
        token outputs:out }
    def Shader "d" { uniform token info:id = "ND_oren_nayar_diffuse_bsdf"
        color3f inputs:color = (.1, .4, .7)
        string inputs:pbrt:aov = "dirt"
        token outputs:out } }
def Volume "cloud" { string primvars:pbrt:aov = "smoke"
    rel field:density = </cloud/density>
    double3 xformOp:translate = (0, 2.4, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
    def OpenVDBAsset "density" { asset filePath = @''' + CLOUD + '''@
        token fieldName = "density" } }
''' + ball('d', -1.15, 'named', .4, 2.2) + ball('e', 1.15, 'skin', .4, 2.2) + '''def Mesh "ground" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-20, 0, 20), (20, 0, 20), (20, 0, -20), (-20, 0, -20)]
    uniform token subdivisionScheme = "none"
    rel material:binding = </floor> }
def SphereLight "lamp" { float inputs:radius = .6
    float inputs:intensity = 60
    string pbrt:lightGroup = "key"
    double3 xformOp:translate = (-4, 6, 3)
    uniform token[] xformOpOrder = ["xformOp:translate"] }
def DomeLight "sky" { float inputs:intensity = .15 }
def Camera "cam" { float2 clippingRange = (.1, 100)
    float focalLength = 40
    double3 xformOp:translate = (0, 3.2, 11)
    float xformOp:rotateX = -12
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"] }
def Scope "Render" {
    def RenderSettings "s" { rel camera = </cam>
        rel products = </Render/p>
        int2 resolution = (480, 270)
        string pbrt:device = "%s"
        int pbrt:pixelSamples = %d }
    def RenderProduct "p" { token productName = "%s/r.exr"
        rel orderedVars = [%s] }
    ''' % ('gpu' if a.mode == 'gpu' else 'cpu', a.spp, D, ', '.join(f'</Render/{n}>' for n in ['C'] + list(E) + list(RAW)))
    + var('C', 'C', 'raw') + ''.join(var(n, e, 'lpe') for n, e in E.items()) + ''.join(var(n, e, 'raw') for n, e in RAW.items()) + '}\n')
open(D + '/s.usda', 'w').write(text.replace('{ ', '{\n').replace(' }', '\n}'))  # (USD wants the line breaks)
if os.path.exists(D + '/r.exr'):
    os.remove(D + '/r.exr')
env = dict(os.environ, **({'PUNKRAY_INTEGRATOR_MODE': 'wavefront'} if a.mode == 'cpu-wf' else {}))
r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/s', '-V2', D + '/s.usda'], env=env, capture_output=True, text=True, timeout=300)
open(D + '/husk.log', 'w').write(r.stdout + r.stderr)
f = oiio.ImageInput.open(D + '/r.exr'); im = {}; s = 0
if not f:
    sys.exit('FAIL no picture, see ' + D + '/husk.log')
while f.seek_subimage(s, 0):
    sp = f.spec(); n = sp.channelnames[0].rpartition('.')[0] or sp.getattribute('name') or 'C'
    im[n] = np.asarray(f.read_image(s, 0, 0, sp.nchannels, 'float')).reshape(sp.height, sp.width, -1)[..., :3].astype('f8'); s += 1
for n in im:
    print('%-14s %-20s mean %s' % (n, E.get(n, 'beauty'), im[n].mean((0, 1)).round(4)))
e = np.abs(im['one'] + im['two'] + im['three'] - im['C']).max(-1) / (im['C'].max(-1) + .05)
print('one + two + three against the beauty: worst %.1e' % e.max())
show = [np.clip(im[n], 0, 1) for n in ('C', 'direct', 'open', 'caustics', 'in_mirror', 'through_glass', 'varnish', 'dirt', 'smoke')]
g = np.concatenate([np.concatenate(show[:3], 1), np.concatenate(show[3:6], 1), np.concatenate(show[6:], 1)], 0); g = np.where(g <= .0031308, g * 12.92, 1.055 * g ** (1 / 2.4) - .055)
b = oiio.ImageBuf(oiio.ImageSpec(g.shape[1], g.shape[0], 3, 'uint8')); b.set_pixels(oiio.ROI(), g.astype('f4')); b.write(D + '/sheet.png')
left = np.abs(im['residual']).max(-1) / (im['C'].max(-1) + .05); same = (np.abs(im['raw'] - im['C']).max(-1) / (im['C'].max(-1) + .05)).max()  # (Houdini's beauty is in half floats)
print('residual: worst %.1e; raw beauty against the beauty: worst %.1e' % (left.max(), same))
print('unoccluded direct light: %.3f of the direct light, darker by more than noise in %.2f%% of the pixels' % (im['open'].mean() / im['direct'].mean(), 100 * (im['open'].mean(-1) < im['direct'].mean(-1) * .8 - .01).mean()))
bad = im['open'].mean() < im['direct'].mean() or e.max() > 5e-3 or left.max() > 1e-3 or same > 2e-3 or any(not im[n].any() for n in E)
print('FAIL' if bad else 'PASS'); sys.exit(bad)
