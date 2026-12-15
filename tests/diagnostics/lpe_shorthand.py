# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Light path expressions without a direction (CD, C[GS], C<.D>): reflected and transmitted together.
A grey ball, a translucent sheet, a rough metal ball and a glass ball under a dome; Punk Ray and Karma.

  hython tests/diagnostics/lpe_shorthand.py <work dir> [cpu|cpu-wf|gpu]

Checks: CD.* = C<RD>.* + C<TD>.*, C[GS].* = C<R[GS]>.* + C<T[GS]>.*, per pixel; each of them direct plus
indirect; C<.D>.* is the same as CD.*; none is black; CD.* against Karma's, in the middle of the ball and the
sheet. The sheet is a translucent_bsdf: standard_surface's thin-walled subsurface reflects in Punk Ray."""
import os
import subprocess
import sys
import numpy as np
import OpenImageIO as oiio

out, mode = os.path.abspath(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else 'cpu'
os.makedirs(out, exist_ok=True)
V = {'C': 'C.*[LO]', 'D': 'CD.*[LO]', 'RD': 'C<RD>.*[LO]', 'TD': 'C<TD>.*[LO]', 'D0': 'CD[LO]', 'D1': 'CD.+[LO]',
     'Dd': 'C<.D>.*[LO]', 'S': 'C[GS].*[LO]', 'RS': 'C<R[GS]>.*[LO]', 'TS': 'C<T[GS]>.*[LO]', 'S0': 'C[GS][LO]',
     'S1': 'C[GS].+[LO]'}
MATERIALS = {'grey': 'float inputs:base=1\ncolor3f inputs:base_color=(.5,.4,.3)\nfloat inputs:specular=0',
             'metal': 'float inputs:base=1\nfloat inputs:metalness=1\nfloat inputs:specular_roughness=.4',
             'glass': 'float inputs:base=0\nfloat inputs:transmission=1\nfloat inputs:specular_roughness=0'}


def ball(name, x):
    return '''def Sphere "%s_ball" (prepend apiSchemas=["MaterialBindingAPI"]){
rel material:binding=</W/%s>
double radius=.45
double3 xformOp:translate=(%g,0,0)
uniform token[] xformOpOrder=["xformOp:translate"]
}
''' % (name, name, x)


with open(os.path.join(out, 'scene.usda'), 'w') as f:
    f.write('''#usda 1.0
(
upAxis="Y"
)
def Xform "W"{
def DomeLight "dome"{
}
%s%sdef Material "sheet"{
token outputs:mtlx:surface.connect=</W/sheet/s.outputs:out>
def Shader "s"{
uniform token info:id="ND_surface"
token inputs:bsdf.connect=</W/sheet/t.outputs:out>
token outputs:out
}
def Shader "t"{
uniform token info:id="ND_translucent_bsdf"
color3f inputs:color=(.8,.7,.6)
token outputs:out
}
}
def Mesh "sheet_mesh" (prepend apiSchemas=["MaterialBindingAPI"]){
rel material:binding=</W/sheet>
uniform token subdivisionScheme="none"
bool doubleSided=1
int[] faceVertexCounts=[4]
int[] faceVertexIndices=[0,1,2,3]
point3f[] points=[(-.95,-.45,0),(-.05,-.45,0),(-.05,.45,0),(-.95,.45,0)]
}
def Camera "c"{
float horizontalAperture=40
float verticalAperture=10
float focalLength=60
float2 clippingRange=(0.01,100)
double3 xformOp:translate=(0,0,6)
uniform token[] xformOpOrder=["xformOp:translate"]
}
}
def Scope "Render"{
def RenderSettings "r"{
rel camera=</W/c>
int2 resolution=(128,32)
rel products=</Render/p>
int karma:global:samplesperpixel=256
int karma:global:pathtracedsamples=256
token karma:global:convergence_mode="Path Traced"
string karma:global:engine="cpu"
int pbrt:pixelSamples=256
string pbrt:integratorMode="%s"
string pbrt:device="%s"
bool pbrt:useKarmaLimits=1
}
def RenderProduct "p"{
rel orderedVars=[%s]
token productName="out.exr"
}
%s}
''' % (''.join('def Material "%s"{\ntoken outputs:mtlx:surface.connect=</W/%s/s.outputs:out>\ndef Shader "s"{\n'
               'uniform token info:id="ND_standard_surface_surfaceshader"\n%s\ntoken outputs:out\n}\n}\n' % (n, n, m)
               for n, m in MATERIALS.items()),
       ball('grey', -1.5) + ball('metal', .5) + ball('glass', 1.5),
       'wavefront' if mode == 'cpu-wf' else 'volpath', 'gpu' if mode == 'gpu' else 'cpu',
       ','.join('</Render/%s>' % v for v in V),
       ''.join('def RenderVar "%s"{\ntoken dataType="color3f"\nstring sourceName="%s"\ntoken sourceType="lpe"\n'
               'string driver:parameters:aov:name="%s"\ntoken driver:parameters:aov:format="color3f"\n}\n' % (n, e, n)
               for n, e in V.items())))


def render(delegate):
    d = os.path.join(out, delegate)
    os.makedirs(d, exist_ok=True)
    exr = os.path.join(d, 'out.exr')
    if os.path.exists(exr):
        os.remove(exr)
    r = subprocess.run(['husk', '-R', delegate, '-s', '/Render/r', '-f', '1', '../scene.usda'], cwd=d,
                       capture_output=True, text=True)
    i = oiio.ImageInput.open(exr)
    if not i:
        sys.exit('FAIL  no image: ' + (r.stdout + r.stderr)[-800:])
    parts, k = {}, 0
    while i.seek_subimage(k, 0):
        parts[i.spec().getattribute('name') or 'C'] = i.read_image(k, 0, 0, i.spec().nchannels, oiio.FLOAT)[:, :, :3]
        k += 1
    return parts


bad = 0


def check(name, ok, text=''):
    global bad
    bad += not ok
    print('%s  %s %s' % ('PASS' if ok else 'FAIL', name, text))


a, k = render('HdPunkRayRendererPlugin'), render('BRAY_HdKarma')
check('every output is there', set(a) == set(V), ' '.join(sorted(set(V) ^ set(a))))
for n in V:
    check('%s isn\'t black' % V[n], a[n].mean() > 1e-4, '%.4f' % a[n].mean())
for n, parts in (('D', ('RD', 'TD')), ('D', ('D0', 'D1')), ('S', ('RS', 'TS')), ('S', ('S0', 'S1')), ('D', ('Dd',))):
    e = np.abs(a[n] - sum(a[p] for p in parts)).max()
    check('%s = %s' % (V[n], ' + '.join(V[p] for p in parts)), e < 2e-3, 'max error %.1e' % e)
e = np.abs(a['C'] - a['D'] - a['S']).mean()
print('      beauty - CD - C[GS] (what the camera sees directly): %.4f' % e)
for name, x in (('ball', 20), ('sheet', 48)):
    for n in ('D', 'RD', 'TD'):
        p, q = (i[n][10:22, x - 5:x + 5].mean() for i in (a, k))
        check('%s, %s against Karma\'s' % (name, V[n]), abs(p - q) < 0.03 * max(p, q) + 1e-4, '%.4f %.4f' % (p, q))
sys.exit(bad > 0)
