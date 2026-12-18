# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Cards whose colour or roughness comes from a node graph (GPUPLAN L17 step 2), for karma.sh.

hython make_usd.py <dir> <imgtool>: writes graphs.usda, img.exr and names.txt (one card per name)."""
import math, os, struct, subprocess, sys
out, imgtool = sys.argv[1:3]
N = 64
with open(out + '/img.pfm', 'wb') as f:
    f.write(b'PF\n%d %d\n-1\n' % (N, N))
    for y in range(N):  # bottom first
        for x in range(N):
            u, v = (x + .5) / N, (y + .5) / N
            f.write(struct.pack('<3f', .1 + .7 * u, .1 + .6 * v, .7 if (u < .5) == (v < .5) else .2))
subprocess.check_call([imgtool, 'convert', '--outfile', out + '/img.exr', out + '/img.pfm'])
with open(out + '/nrm.pfm', 'wb') as f:  # a normal map: tilts up to 40 degrees, its x and y different
    f.write(b'PF\n%d %d\n-1\n' % (N, N))
    for y in range(N):
        for x in range(N):
            u, v = (x + .5) / N, (y + .5) / N
            a, b = .6 * math.sin(6.2832 * u), .35 * math.sin(12.566 * v + 1)
            f.write(struct.pack('<3f', .5 + .5 * a, .5 + .5 * b, .5 + .5 * (1 - a * a - b * b) ** .5))
subprocess.check_call([imgtool, 'convert', '--outfile', out + '/nrm.exr', out + '/nrm.pfm'])

cards = []  # name, nodes, material kind, connections


def node(name, id, ins=(), outs='color3f outputs:out'):
    s = '        def Shader "%s" {\n            uniform token info:id = "%s"\n' % (name, id)
    for i in ins:
        s += '            %s\n' % i
    return s + '            %s\n        }\n' % outs


def to(p):  # a connection inside this card's material
    return '<@/%s>' % p


def std(name, nodes, color=None, extra=()):
    ins = ['float inputs:base = 1', 'float inputs:specular = 0'] if not extra else list(extra)
    if color:
        ins.append('color3f inputs:base_color.connect = ' + to(color + '.outputs:out'))
    cards.append((name, nodes + node('surf', 'ND_standard_surface_surfaceshader', ins, 'token outputs:out'),
                  'mtlx:surface', 'surf.outputs:out'))


V2, F, C3, V3 = 'float2 outputs:out', 'float outputs:out', 'color3f outputs:out', 'float3 outputs:out'
UV = node('uv', 'ND_texcoord_vector2', (), V2)
IMG = 'asset inputs:file = @./img.exr@'
NRM = 'asset inputs:file = @./nrm.exr@'


def image(tex=None, *more):
    ins = [IMG] + list(more)
    if tex:
        ins.append('float2 inputs:texcoord.connect = ' + to(tex + '.outputs:out'))
    return node('img', 'ND_image_color3', ins)


# No graph: how far the metal alone is from Karma's (the 'rough' card's control).
METAL = ('float inputs:metalness = 1', 'color3f inputs:base_color = (.8, .8, .8)', 'float inputs:base = 1')
std('metal_const', '', None, METAL + ('float inputs:specular_roughness = .4',))
std('image', image(), 'img')
std('ramp', node('r', 'ND_ramplr_color3', ['color3f inputs:valuel = (.7, .1, .05)', 'color3f inputs:valuer = (.05, .3, .6)']), 'r')
std('noise_mix', node('p', 'ND_position_vector3', (), V3) +
    node('n', 'ND_fractal3d_float', ['float3 inputs:position.connect = ' + to('p2.outputs:out')], F) +
    node('p2', 'ND_multiply_vector3FA', ['float3 inputs:in1.connect = ' + to('p.outputs:out'), 'float inputs:in2 = 3'], V3) +
    node('m', 'ND_mix_color3', ['color3f inputs:fg = (.8, .5, .1)', 'color3f inputs:bg = (.1, .2, .5)',
                                'float inputs:mix.connect = ' + to('c.outputs:out')]) +
    node('c', 'ND_smoothstep_float', ['float inputs:in.connect = ' + to('n.outputs:out'), 'float inputs:low = -.5',
                                      'float inputs:high = .5'], F), 'm')
std('worldnoise', node('p', 'ND_position_vector3', ['string inputs:space = "world"'], V3) +
    node('n', 'ND_noise3d_float', ['float3 inputs:position.connect = ' + to('p2.outputs:out'), 'float inputs:pivot = .5',
                                   'float inputs:amplitude = .4'], F) +
    node('p2', 'ND_multiply_vector3FA', ['float3 inputs:in1.connect = ' + to('p.outputs:out'), 'float inputs:in2 = 2'], V3) +
    node('k', 'ND_convert_float_color3', ['float inputs:in.connect = ' + to('n.outputs:out')]), 'k')
std('tint', image() + node('m', 'ND_multiply_color3', ['color3f inputs:in1.connect = ' + to('img.outputs:out'),
                                                      'color3f inputs:in2 = (.9, .4, .6)']), 'm')
P2 = ['float2 inputs:texcoord.connect = ' + to('uv.outputs:out')]
std('place', UV + node('pl', 'ND_place2d_vector2', P2 + ['float2 inputs:scale = (.5, .8)', 'float2 inputs:offset = (.2, .1)',
                                                      'float2 inputs:pivot = (.5, .5)'], V2) + image('pl'), 'img')
std('rotate', UV + node('pl', 'ND_place2d_vector2', P2 + ['float inputs:rotate = 30', 'float2 inputs:pivot = (.5, .5)'], V2) +
    image('pl'), 'img')
BIG = UV + node('pl', 'ND_multiply_vector2FA', ['float2 inputs:in1.connect = ' + to('uv.outputs:out'), 'float inputs:in2 = 2'], V2)
std('clamp', BIG + image('pl', 'string inputs:uaddressmode = "clamp"', 'string inputs:vaddressmode = "clamp"'), 'img')
std('mirror', BIG + image('pl', 'string inputs:uaddressmode = "mirror"', 'string inputs:vaddressmode = "mirror"'), 'img')
std('tiled', node('img', 'ND_tiledimage_color3', [IMG, 'float2 inputs:uvtiling = (2, 1)', 'float2 inputs:uvoffset = (.25, .5)']), 'img')
std('checker', UV + node('s', 'ND_multiply_vector2FA', ['float2 inputs:in1.connect = ' + to('uv.outputs:out'), 'float inputs:in2 = 4'], V2) +
    node('f', 'ND_floor_vector2', ['float2 inputs:in.connect = ' + to('s.outputs:out')], V2) +
    node('d', 'ND_dotproduct_vector2', ['float2 inputs:in1.connect = ' + to('f.outputs:out'), 'float2 inputs:in2 = (1, 1)'], F) +
    node('o', 'ND_modulo_float', ['float inputs:in1.connect = ' + to('d.outputs:out'), 'float inputs:in2 = 2'], F) +
    node('m', 'ND_ifgreater_color3', ['float inputs:value1.connect = ' + to('o.outputs:out'), 'float inputs:value2 = .5',
                                      'color3f inputs:in1 = (.7, .6, .1)', 'color3f inputs:in2 = (.1, .1, .4)']), 'm')
# The smooth normal (world space) on a coarse dome: no facets.
std('normal', node('n', 'ND_normal_vector3', ['string inputs:space = "world"'], V3) +
    node('e', 'ND_extract_vector3', ['float3 inputs:in.connect = ' + to('n.outputs:out'), 'int inputs:index = 1'], F) +
    node('m', 'ND_mix_color3', ['color3f inputs:fg = (.8, .8, .8)', 'color3f inputs:bg = (.1, .2, .05)',
                                'float inputs:mix.connect = ' + to('c.outputs:out')]) +
    node('c', 'ND_smoothstep_float', ['float inputs:in.connect = ' + to('e.outputs:out'), 'float inputs:low = -.5',
                                      'float inputs:high = .5'], F), 'm')
# A constant worked out by nodes: .3 * 2 - .1 = .5 grey.
std('constant', node('a', 'ND_constant_color3', ['color3f inputs:value = (.3, .2, .1)']) +
    node('m', 'ND_multiply_color3FA', ['color3f inputs:in1.connect = ' + to('a.outputs:out'), 'float inputs:in2 = 2']), 'm')
# Metal with a ramp of roughness (low: at .64 Punk Ray's metal is 21% darker than
# Karma's, with a constant roughness too).
std('rough', node('r', 'ND_ramplr_float', ['float inputs:valuel = .1', 'float inputs:valuer = .4'], F), None,
    METAL + ('float inputs:specular_roughness.connect = ' + to('r.outputs:out'),))


# Bump maps and graphs into normals (step 3), on a fairly sharp metal and on diffuse.
N3 = 'float3 outputs:out'
BUMP = lambda h, scale: node('b', 'ND_bump_vector3', ['float inputs:height.connect = ' + to(h + '.outputs:out'), 'float inputs:scale = %g' % scale], N3)
NOISE = node('p', 'ND_position_vector3', (), V3) + node('p2', 'ND_multiply_vector3FA', ['float3 inputs:in1.connect = ' +
    to('p.outputs:out'), 'float inputs:in2 = 4'], V3) + node('n', 'ND_noise3d_float', ['float3 inputs:position.connect = ' +
    to('p2.outputs:out'), 'float inputs:amplitude = .06'], F)
TON = 'float3 inputs:normal.connect = ' + to('b.outputs:out')
GREY = ('float inputs:base = 1', 'float inputs:specular = 0', 'color3f inputs:base_color = (.7, .6, .4)', TON)
SHINY = METAL + ('float inputs:specular_roughness = .3', TON)
std('bump_noise', NOISE + BUMP('n', 1), None, GREY)
std('bump_metal', NOISE + BUMP('n', 1), None, SHINY)
std('bump_half', NOISE + BUMP('n', .5), None, GREY)
std('bump_image', node('i', 'ND_image_float', [IMG], F) + node('h', 'ND_multiply_float', ['float inputs:in1.connect = ' +
    to('i.outputs:out'), 'float inputs:in2 = .3'], F) + BUMP('h', 1), None, GREY)
std('normal_rotated', UV + node('pl', 'ND_place2d_vector2', P2 + ['float inputs:rotate = 30'], V2) +
    node('i', 'ND_image_vector3', [NRM, 'float2 inputs:texcoord.connect = ' + to('pl.outputs:out')], N3) +
    node('b', 'ND_normalmap_float', ['float3 inputs:in.connect = ' + to('i.outputs:out'), 'float inputs:scale = .7'], N3), None, GREY)


def usd(name, nodes, ins):
    cards.append((name, nodes + node('surf', 'UsdPreviewSurface', ['float inputs:roughness = 1', 'int inputs:useSpecularWorkflow = 1',
                  'color3f inputs:specularColor = (0, 0, 0)'] + ins, 'token outputs:surface'), 'surface', 'surf.outputs:surface'))


RD = node('rd', 'UsdPrimvarReader_float2', ['string inputs:varname = "st"'], 'float2 outputs:result')
def utex(st, *more):
    return node('img', 'UsdUVTexture', [IMG, 'token inputs:sourceColorSpace = "raw"',
                'float2 inputs:st.connect = ' + to(st)] + list(more),
                'float3 outputs:rgb\n            float outputs:r\n            float outputs:g')
DC = ['color3f inputs:diffuseColor.connect = ' + to('img.outputs:rgb')]
usd('usd_xform', RD + node('tf', 'UsdTransform2d', ['float2 inputs:in.connect = ' + to('rd.outputs:result'),
    'float inputs:rotation = 25', 'float2 inputs:scale = (1.5, .8)', 'float2 inputs:translation = (.1, .3)'],
    'float2 outputs:result') + utex('tf.outputs:result', 'token inputs:wrapS = "repeat"', 'token inputs:wrapT = "repeat"'), DC)
usd('usd_bias', RD + utex('rd.outputs:result', 'float4 inputs:scale = (.5, .8, .3, 1)', 'float4 inputs:bias = (.2, .1, .3, 0)'), DC)

s = '''#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)
def Xform "World" {
    def Camera "cam" {
        float focalLength = 50
        float horizontalAperture = 20
        float verticalAperture = 20
        float2 clippingRange = (1, 1000)
        double3 xformOp:translate = (0, 0, 26)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def DomeLight "dome" {
        color3f inputs:color = (1, 1, 1)
        float inputs:intensity = .3
    }
    def DistantLight "sun" {
        float inputs:intensity = 500
        float inputs:angle = 5
        float3 xformOp:rotateXYZ = (-20, 25, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
    # Black, behind the cards: they are open, and only Punk Ray lights a tilted normal from behind.
    def Mesh "back" (prepend apiSchemas = ["MaterialBindingAPI"]) {
        rel material:binding = </World/black>
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-60, -60, -1), (60, -60, -1), (60, 60, -1), (-60, 60, -1)]
        uniform token subdivisionScheme = "none"
    }
    def Material "black" {
        token outputs:mtlx:surface.connect = </World/black/surf.outputs:out>
        def Shader "surf" {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            float inputs:base = 0
            float inputs:specular = 0
            token outputs:out
        }
    }
'''
def dome(n=4):  # a coarse piece of a sphere of radius 1.6 with smooth normals
    v = [(-.8 + 1.6 * x / n, -.8 + 1.6 * y / n) for y in range(n + 1) for x in range(n + 1)]
    z = [(1.6 ** 2 - x * x - y * y) ** .5 for x, y in v]
    f = [(y * (n + 1) + x, y * (n + 1) + x + 1, (y + 1) * (n + 1) + x + 1, (y + 1) * (n + 1) + x) for y in range(n) for x in range(n)]
    t = lambda p: '(%s)' % ', '.join('%.6g' % c for c in p)
    return '''            int[] faceVertexCounts = [%s]
            int[] faceVertexIndices = [%s]
            point3f[] points = [%s]
            normal3f[] normals = [%s] (interpolation = "vertex")
            uniform token subdivisionScheme = "none"
            texCoord2f[] primvars:st = [%s] (interpolation = "vertex")
''' % (', '.join(['4'] * len(f)), ', '.join(str(i) for q in f for i in q), ', '.join(t((x, y, c - 1.6)) for (x, y), c in zip(v, z)),
       ', '.join(t((x / 1.6, y / 1.6, c / 1.6)) for (x, y), c in zip(v, z)), ', '.join(t((x / 1.6 + .5, y / 1.6 + .5)) for x, y in v))


FLAT = '''            int[] faceVertexCounts = [4]
            int[] faceVertexIndices = [0, 1, 2, 3]
            point3f[] points = [(-.8, -.8, 0), (.8, -.8, 0), (.8, .8, 0), (-.8, .8, 0)]
            uniform token subdivisionScheme = "none"
            texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = "vertex")
'''
std('normal_plain', node('i', 'ND_image_vector3', [NRM], N3) +
    node('b', 'ND_normalmap_float', ['float3 inputs:in.connect = ' + to('i.outputs:out'), 'float inputs:scale = .7'], N3), None, GREY)
std('bump_flat', '', None, GREY[:3])  # what the bump cards are without bumps
# Emission from a graph (step 4): a ramp of colours times a noise, on a dark card.
std('emit', node('r', 'ND_ramplr_color3', ['color3f inputs:valuel = (2, .3, .1)', 'color3f inputs:valuer = (.1, .6, 2)']) +
    node('p', 'ND_position_vector3', (), V3) +
    node('p2', 'ND_multiply_vector3FA', ['float3 inputs:in1.connect = ' + to('p.outputs:out'), 'float inputs:in2 = 4'], V3) +
    node('n', 'ND_noise3d_float', ['float3 inputs:position.connect = ' + to('p2.outputs:out'), 'float inputs:pivot = .6',
                                   'float inputs:amplitude = .4'], F), None,
    ('float inputs:base = 1', 'color3f inputs:base_color = (.05, .05, .05)', 'float inputs:specular = 0',
     'color3f inputs:emission_color.connect = ' + to('r.outputs:out'), 'float inputs:emission.connect = ' + to('n.outputs:out')))
for i, (name, nodes, out_, conn) in enumerate(cards):
    mat = '/World/%s/mat' % name
    s += '''    def Xform "%s" {
        double3 xformOp:translate = (%g, %g, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        def Material "mat" {
            token outputs:%s.connect = %s
%s        }
        def Mesh "card" (prepend apiSchemas = ["MaterialBindingAPI"]) {
            rel material:binding = <%s>
%s        }
    }
''' % (name, -4 + 2 * (i % 5), 4 - 2 * (i // 5), out_, to(conn), nodes, mat, dome() if name == 'normal' else FLAT)
    s = s.replace('<@/', '<%s/' % mat)
open(out + '/graphs.usda', 'w').write(s + '}\n')
open(out + '/names.txt', 'w').write('\n'.join(c[0] for c in cards))
