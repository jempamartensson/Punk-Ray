# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Thin-walled subsurface (leaves, paper): how much light comes back and how much goes through. A big sheet lit
at 30 degrees from the camera's side and from behind, standard_surface and OpenPBR; Punk Ray against Karma.

  thin_sheets.py write <dir> [spp] [cpu|cpu-wf|gpu]    the stages
  thin_sheets.py compare <ours> <karma>                (hython) the sheets' brightness (thinwalls/run.sh)"""
import os
import sys

SS = 'ND_standard_surface_surfaceshader'
OP = 'ND_open_pbr_surface_surfaceshader'

TEX = 'color3f inputs:subsurface_color.connect=</W/m/tex.outputs:out>\n'
# The image: 4x4 pixels of one linear colour, other than subsurface_color's own value (a texture that's
# dropped falls back to that and fails).
TEX_RGB = (51, 153, 77)  # .2 .6 .3


def ss(sss, base=1, spec=0, extra=''):
    """A grey thin-walled standard_surface with an orange subsurface."""
    return SS, (f'float inputs:base={base}\n'
                'color3f inputs:base_color=(.5,.5,.5)\n'
                f'float inputs:specular={spec}\n'
                f'float inputs:subsurface={sss}\n'
                'color3f inputs:subsurface_color=(.8,.4,.2)\n'
                'bool inputs:thin_walled=1\n' + extra)


def op(sss, spec=0, extra=''):
    """The same in OpenPBR."""
    return OP, ('float inputs:base_weight=1\n'
                'color3f inputs:base_color=(.5,.5,.5)\n'
                f'float inputs:specular_weight={spec}\n'
                f'float inputs:subsurface_weight={sss}\n'
                'color3f inputs:subsurface_color=(.8,.4,.2)\n'
                'bool inputs:geometry_thin_walled=1\n' + extra)


M = {
    'ss_0': ss(0),
    'ss_1': ss(1),
    'ss_half': ss(.5),
    'ss_spec': ss(1, 1, 1),
    'ss_aniso': ss(1, 1, 0, 'float inputs:subsurface_anisotropy=.5\n'),
    'ss_coat': ss(1, 1, 1, 'float inputs:coat=1\n'),
    'ss_base0': ss(1, 0),
    'ss_metal': ss(1, 1, 1, 'float inputs:metalness=.5\n'),
    # (Karma spreads thin transmission by its roughness, Punk Ray passes it straight: roughness 0 here)
    'ss_trans': ss(.5, 1, 0, 'float inputs:transmission=.5\nfloat inputs:specular_roughness=0\n'),
    'op_0': op(0),
    'op_1': op(1),
    'op_half': op(.5),
    'op_spec': op(1, 1),
    'op_aniso': op(1, 0, 'float inputs:subsurface_scatter_anisotropy=.5\n'),
    # (coat darkening over saturated colours differs from Karma's, also without subsurface: off here)
    'op_coat': op(1, 1, 'float inputs:coat_weight=1\nfloat inputs:coat_darkening=0\n'),
    # a subsurface colour from an image
    'ss_tex': ss(1, extra=TEX),
    'op_tex': op(1, extra=TEX),
}


def png(path, rgb, size=4):
    """An 8-bit RGB PNG of one colour."""
    import struct
    import zlib

    def chunk(t, data):
        return struct.pack('>I', len(data)) + t + data + struct.pack('>I', zlib.crc32(t + data))
    rows = b''.join(b'\0' + bytes(rgb) * size for _ in range(size))
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def write(out, spp='256', mode='cpu'):
    os.makedirs(out, exist_ok=True)
    png(os.path.join(out, 'tex.png'), TEX_RGB)
    for n, (id, par) in M.items():
        for side, rot in (('front', 0), ('back', 180)):
            open(f'{out}/{n}_{side}.usda','w').write(f'''#usda 1.0
(
upAxis="Y"
)
def Xform "W"{{
def DistantLight "l"{{
float inputs:intensity=3.14159265
bool inputs:normalize=1
float inputs:angle=1
float3 xformOp:rotateXYZ=(-30,{rot},0)
uniform token[] xformOpOrder=["xformOp:rotateXYZ"]
}}
def Material "m"{{
token outputs:mtlx:surface.connect=</W/m/s.outputs:out>
def Shader "s"{{
uniform token info:id="{id}"
{par}token outputs:out
}}
def Shader "tex"{{
uniform token info:id="ND_image_color3"
asset inputs:file=@tex.png@ (colorSpace="lin_rec709")
color3f outputs:out
}}
}}
def Mesh "q" (prepend apiSchemas=["MaterialBindingAPI"]){{
rel material:binding=</W/m>
uniform token subdivisionScheme="none"
bool doubleSided=1
int[] faceVertexCounts=[4]
int[] faceVertexIndices=[0,1,2,3]
point3f[] points=[(-5,-5,0),(5,-5,0),(5,5,0),(-5,5,0)]
texCoord2f[] primvars:st=[(0,0),(1,0),(1,1),(0,1)] (interpolation="vertex")
}}
def Camera "c"{{
float horizontalAperture=10
float verticalAperture=10
float focalLength=60
float2 clippingRange=(0.01,100)
double3 xformOp:translate=(0,0,6)
uniform token[] xformOpOrder=["xformOp:translate"]
}}
}}
def Scope "Render"{{
def RenderSettings "r"{{
rel camera=</W/c>
int2 resolution=(16,16)
rel products=</Render/p>
int karma:global:samplesperpixel={spp}
int karma:global:pathtracedsamples={spp}
token karma:global:convergence_mode="Path Traced"
string karma:global:engine="cpu"
int pbrt:pixelSamples={spp}
string pbrt:device="{'gpu' if mode == 'gpu' else 'cpu'}"
string pbrt:integratorMode="{'wavefront' if mode == 'cpu-wf' else 'volpath'}"
}}
def RenderProduct "p"{{
rel orderedVars=[</Render/C>]
token productName="{n}_{side}.exr"
}}
def RenderVar "C"{{
token dataType="color3f"
string sourceName="C.*[LO]"
token sourceType="lpe"
string driver:parameters:aov:name="C"
token driver:parameters:aov:format="color3f"
}}
}}
''')


def compare(ours, karmas):
    import OpenImageIO as oiio
    bad = 0

    def mean(d, f):
        b = oiio.ImageBuf(os.path.join(d, f + '.exr'))
        if b.has_error:
            sys.exit('FAIL  no image %s/%s' % (d, f))
        return b.get_pixels(oiio.FLOAT)[..., :3].mean((0, 1))
    for n in M:
        for side in ('front', 'back'):
            a, b = (mean(d, n + '_' + side) for d in (ours, karmas))
            ok = all(abs(x - y) < 0.02 * max(b) + 1e-3 for x, y in zip(a, b))
            bad += not ok
            print('%s  %s, lit from the %s: Punk Ray %.4f %.4f %.4f, Karma %.4f %.4f %.4f' % (
                ('PASS' if ok else 'FAIL', n, side) + tuple(a) + tuple(b)))
    sys.exit(bad > 0)


if __name__ == '__main__':
    {'write': write, 'compare': compare}[sys.argv[1]](*sys.argv[2:])
