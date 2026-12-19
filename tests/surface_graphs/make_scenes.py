# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Surface graph textures ("punkraygraph", GPUPLAN L17) next to plain pbrt textures that say the same.

make_scenes.py <dir>: <case>_map.pbrt runs the graph, <case>_ref.pbrt the reference (run.sh compares).
heavy_*.pbrt have no reference: they time the evaluator."""
import os, struct, sys
out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def pfm(name, w, h, f):  # f(x, y) from the top left
    with open(os.path.join(out, name), 'wb') as o:
        o.write(b'PF\n%d %d\n-1\n' % (w, h))
        for y in reversed(range(h)):
            for x in range(w):
                o.write(struct.pack('<3f', *f(x, y)))


pfm('a.pfm', 8, 8, lambda x, y: (.1 + .1 * x, .1 + .1 * y, .5 if (x + y) % 2 else .2))
pfm('b.pfm', 8, 8, lambda x, y: (.7 - .05 * y, .3, .1 + .08 * x))

HEAD = '''%s
LookAt 0 -3 3.2  0 0 .2  0 0 1
Camera "perspective" "float fov" 42
Sampler "zsobol" "integer pixelsamples" 64
Integrator "volpath" "integer maxdepth" 5
Film "rgb" "integer xresolution" 160 "integer yresolution" 120 "string filename" "x.pfm"
WorldBegin
LightSource "infinite" "rgb L" [.6 .6 .6]
LightSource "distant" "point3 from" [2 -2 4] "point3 to" [0 0 0] "rgb L" [1.5 1.5 1.5]
'''
QUAD = '''Shape "plymesh" "point3 P" [-1.5 -1.5 0  1.5 -1.5 0  1.5 1.5 0  -1.5 1.5 0] "integer indices" [0 1 2 0 2 3]
  "point2 uv" [0 0  1 0  1 1  0 1]
  "string punkrayprimvars" ["tint" "3" "" "amt" "1" ""]
  "float punkrayprimvar:tint" [.8 .1 .1  .1 .7 .2  .2 .2 .9  .6 .6 .1]
  "float punkrayprimvar:amt" [0.05 .3 .6 .9]
'''
IMG = 'Texture "%s" "float" "imagemap" "string filename" "%s" "string encoding" "linear" "string filter" "bilinear"\n'
SIMG = 'Texture "%s" "spectrum" "imagemap" "string filename" "%s" "string encoding" "linear" "string filter" "bilinear"%s\n'


def graph(kind, prog, images=(), spaces=None, pv=(), extra=''):
    s = ''.join(IMG % ('i%d' % i, f) for i, f in enumerate(images))
    s += 'Texture "g" "%s" "punkraygraph" "string punkraygraph" "%s"' % (kind, prog)
    if images:
        s += ' "string punkraygraphspaces" [%s]' % ' '.join('"%s"' % x for x in (spaces or [''] * len(images)))
        s += ''.join(' "texture punkraygraphimage%d" "i%d"' % (i, i) for i in range(len(images)))
    if pv:
        s += ' "string punkraygraphprimvars" [%s]' % ' '.join('"%s"' % x for x in pv)
    return s + extra + '\n'


DIFF = 'Material "diffuse" "texture reflectance" "g"\n'
METAL = 'Material "conductor" "texture roughness" "g"\n'


def case(name, map_, ref, material=DIFF, head='', shape=''):
    for s, t in (('map', map_), ('ref', ref)):
        open('%s/%s_%s.pbrt' % (out, name, s), 'w').write(HEAD % head + t + material + QUAD + shape)


CONST = 'Texture "g" "spectrum" "constant" "rgb value" [%s]\n'
case('constant', graph('spectrum', 'c 0 .2 .3 .1 0;c 1 2 2 2 2;mul 2 0 1;out 2'), CONST % '.4 .6 .2')
case('image', graph('spectrum', 'c 0 0 0 0 0;uv 1;img 2 0 1 0 3 0 0;out 2', ['a.pfm']), SIMG % ('g', 'a.pfm', ''))
case('mix', graph('spectrum', 'c 0 0 0 0 0;c 1 .3 .3 .3 .3;uv 2;img 3 0 2 0 3 0 0;img 4 1 2 0 3 0 0;mix 5 4 3 1;out 5',
                  ['a.pfm', 'b.pfm']),
     SIMG % ('x', 'a.pfm', '') + SIMG % ('y', 'b.pfm', '') +
     'Texture "g" "spectrum" "mix" "texture tex1" "x" "texture tex2" "y" "float amount" .3\n')
case('primvar', graph('spectrum', 'c 0 0 0 0 0;pv 1 0 0;out 1', pv=('tint', 3)),
     'Texture "g" "spectrum" "punkrayprimvar" "string primvar" "tint" "float default" [0 0 0]\n')
case('missing', graph('spectrum', 'c 0 .2 .5 .3 0;pv 1 0 0;out 1', pv=('nope', 3)), CONST % '.2 .5 .3')
case('rough', graph('float', 'c 0 0 0 0 0;pv 1 0 0;c 2 .5 .5 .5 .5;mul 3 1 2;out 3', pv=('amt', 1)),
     'Texture "g" "float" "punkrayprimvar" "string primvar" "amt" "float scale" .5\n', METAL)
# (x + y cells) mod 2 as pbrt's checkerboard.
CHECK = 'uv 1;c 2 4 4 4 4;mul 3 1 2;floor 4 3;ext 5 4 0;ext 6 4 1;add 7 5 6;c 8 2 2 2 2;mod 9 7 8;c 10 .5 .5 .5 .5;' \
        'c 11 .8 .2 .1 0;c 12 .1 .3 .7 0;ifgt 13 9 10 12 11;out 13'
case('checker', graph('spectrum', CHECK),
     'Texture "g" "spectrum" "checkerboard" "float uscale" 4 "float vscale" 4 "rgb tex1" [.8 .2 .1] "rgb tex2" [.1 .3 .7]\n')
# World position: a ramp over x, as the uv ramp.
case('world', graph('spectrum', 'pos 0 1;c 1 .3333333 0 0 0;c 2 .5 .2 .2 0;mul 3 0 1;add 4 3 2;out 4'),
     graph('spectrum', 'uv 0;c 1 1 0 0 0;c 2 0 .2 .2 0;mul 3 0 1;add 4 3 2;out 4'))
# An sRGB-primaries image in an ACEScg scene.
case('acescg', graph('spectrum', 'c 0 0 0 0 0;uv 1;img 2 0 1 0 3 0 0;out 2', ['a.pfm'], ['srgb']),
     SIMG % ('g', 'a.pfm', ' "string colorspace" "srgb"'), head='ColorSpace "acescg"')

# The smooth normal, not the triangle's, also under a normal map (a map that tilts it).
TILTED = '  "normal N" [%s]\n' % ' '.join(['.6 0 .8'] * 4)
NRM = graph('spectrum', 'nrm 0 1;c 1 .5 .5 .5 .5;mul 2 0 1;add 3 2 1;out 3')
case('normal', NRM, CONST % '.8 .5 .9', shape=TILTED)
pfm('tilt.pfm', 2, 2, lambda x, y: (.5, .8, .9))
MAPPED = 'Texture "n" "float" "imagemap" "string filename" "tilt.pfm" "string encoding" "linear"\n' \
         'Material "diffuse" "texture reflectance" "g" "texture punkraynormalmap" "n"\n'
case('normal_mapped', NRM, CONST % '.8 .5 .9', MAPPED, shape=TILTED)

# Graphs inside scaled and mixed textures (the normal too), and on a thin wall, whose shadow rays evaluate it.
NAMED = NRM.replace('"g"', '"n0"', 1)
case('scaled', NAMED + 'Texture "g" "spectrum" "scale" "texture tex" "n0" "float scale" .5\n', CONST % '.4 .25 .45',
     shape=TILTED)
case('mixed', NAMED + 'Texture "amt" "float" "constant" "float value" .25\n' + CONST.replace('"g"', '"k"') % '.2 .4 .6' +
     'Texture "g" "spectrum" "mix" "texture tex1" "n0" "texture tex2" "k" "texture amount" "amt"\n',
     CONST % '.65 .475 .825', shape=TILTED)
IMAGE_GRAPH = graph('spectrum', 'c 0 0 0 0 0;uv 1;img 2 0 1 0 3 0 0;out 2', ['a.pfm'])
PANE = 'AttributeBegin\nTranslate 0 0 .8\nScale .5 .5 1\n' \
       'Material "punkraylayered" "rgb reflectance" [0 0 0] "texture transmittance" "g" "float roughness" .3\n' + QUAD + \
       'AttributeEnd\n'
case('thin_wall', IMAGE_GRAPH, SIMG % ('g', 'a.pfm', ''), 'Material "diffuse" "rgb reflectance" [.7 .7 .7]\n', shape=PANE)

# Emission (GPUPLAN L17 step 4): a pane that lights the quad below with a graph, seen directly, through light
# sampling and in the quad's glossy reflection; also as an instance, scaled, and inside a medium.
GREY = 'Material "punkraylayered" "rgb reflectance" [.6 .6 .6] "float roughness" .25\n'
LIT = 'AreaLightSource "diffuse" "string punkrayltexture" "g" "float scale" 4 "bool twosided" true\n' \
      'Material "diffuse" "rgb reflectance" [0 0 0]\n' + QUAD
EMIT = 'AttributeBegin\nTranslate 0 0 .8\nScale .5 .5 1\n' + LIT + 'AttributeEnd\n'
case('emit_image', IMAGE_GRAPH, SIMG % ('g', 'a.pfm', ''), GREY, shape=EMIT)
case('emit_primvar', graph('spectrum', 'c 0 0 0 0 0;pv 1 0 0;out 1', pv=('tint', 3)),
     'Texture "g" "spectrum" "punkrayprimvar" "string primvar" "tint" "float default" [0 0 0]\n', GREY, shape=EMIT)
case('emit_checker', graph('spectrum', CHECK),
     'Texture "g" "spectrum" "checkerboard" "float uscale" 4 "float vscale" 4 "rgb tex1" [.8 .2 .1] "rgb tex2" [.1 .3 .7]\n',
     GREY, shape=EMIT)
case('emit_scaled', IMAGE_GRAPH.replace('"g"', '"n0"', 1) + 'Texture "g" "spectrum" "scale" "texture tex" "n0" "float scale" .5\n',
     SIMG % ('n0', 'a.pfm', '') + 'Texture "g" "spectrum" "scale" "texture tex" "n0" "float scale" .5\n', GREY, shape=EMIT)
case('emit_instance', IMAGE_GRAPH, SIMG % ('g', 'a.pfm', ''), GREY,
     shape='ObjectBegin "pane"\n' + LIT + 'ObjectEnd\n' +
     ''.join('AttributeBegin\nTranslate %s 0 .8\nScale .3 .3 1\nObjectInstance "pane"\nAttributeEnd\n' % x for x in (-.7, .7)))
case('emit_fog', IMAGE_GRAPH, SIMG % ('g', 'a.pfm', ''), GREY, shape=EMIT,
     head='MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [.02 .02 .02] "rgb sigma_s" [.25 .25 .25]\n'
          'MediumInterface "" "fog"')

# Opacity (step 4): a pane with holes over the quad, seen by camera rays and by the quad's shadow rays. The CPU
# tests the shape's alpha; the GPU the material's "punkrayopacity" (graphs only). Holes of 0 and 1 give the same
# pixels; a soft ramp the same means (the two draw different random numbers).
CUT = CHECK.replace('c 11 .8 .2 .1 0;c 12 .1 .3 .7 0', 'c 11 1 1 1 1;c 12 0 0 0 0')
OPANE = 'AttributeBegin\nTranslate 0 0 .8\nScale .5 .5 1\n' \
        'Material "punkraylayered" "rgb reflectance" [.7 .2 .2] "float roughness" .3 "texture punkrayopacity" "g"\n' + \
        QUAD + '  "texture alpha" "g"\nAttributeEnd\n'
FCHECK = 'Texture "g" "float" "checkerboard" "float uscale" 4 "float vscale" 4 "float tex1" 1 "float tex2" 0\n'
FOG = 'MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [.02 .02 .02] "rgb sigma_s" [.25 .25 .25]\n' \
      'MediumInterface "fog" "fog"'  # (the pane is inside the fog, not its boundary)
case('opacity_cut', graph('float', CUT), FCHECK, GREY, shape=OPANE)
case('opacity_fog', graph('float', CUT), FCHECK, GREY, shape=OPANE, head=FOG)
case('opacity_soft', graph('float', 'uv 0;ext 1 0 0;out 1'),
     'Texture "g" "float" "bilerp" "float v00" 0 "float v10" 1 "float v01" 0 "float v11" 1\n', GREY, shape=OPANE)

# Step 5's operations: colours to hsv and back, a two-key ramp as a mix, the view direction from the camera's
# position, the tangents of a plain input.
case('hsv', graph('spectrum', 'uv 0;c 1 .1 .2 .5 0;add 2 0 1;hsv 3 2;rgb 4 3;out 4'),
     graph('spectrum', 'uv 0;c 1 .1 .2 .5 0;add 2 0 1;out 2'))
case('ramp', graph('spectrum', 'uv 0;ext 1 0 0;c 2 .8 .2 .1 0;c 3 0 1 0 0;c 4 .1 .3 .7 0;c 5 1 1 0 0;ramp 6 1 2 3 4 5;out 6'),
     graph('spectrum', 'uv 0;ext 1 0 0;c 2 .8 .2 .1 0;c 4 .1 .3 .7 0;mix 6 4 2 1;out 6'))
case('ramp_steps', graph('spectrum', 'uv 0;ext 1 0 0;c 2 .8 .2 .1 0;c 3 0 0 0 0;c 4 .1 .3 .7 0;c 5 .5 0 0 0;ramp 6 1 2 3 4 5;out 6'),
     graph('spectrum', 'uv 0;ext 1 0 0;c 2 .8 .2 .1 0;c 4 .1 .3 .7 0;c 5 .5 .5 .5 .5;ifge 6 1 5 4 2;out 6'))
HALF = 'c 8 .5 .5 .5 .5;mul 9 %d 8;add 10 9 8;out 10'
case('view', graph('spectrum', 'view 0;' + HALF % 0),
     graph('spectrum', 'pos 0 1;c 1 0 -3 3.2 0;sub 2 0 1;norm 3 2 3;' + HALF % 3))
case('tangent', graph('spectrum', 'tan3 0 1;' + HALF % 0), CONST % '1 .5 .5')
case('bitangent', graph('spectrum', 'btan 0 1;' + HALF % 0), CONST % '.5 1 .5')

FRACT = 'pos 0 1;c 1 5 5 5 5;mul 2 0 1;c 3 8 8 8 8;c 4 2 2 2 2;c 5 .5 .5 .5 .5;fractal3 6 2 3 4 5 3;'
for name, prog in (('heavy_uv', 'uv 0;out 0'), ('heavy_fractal', FRACT + 'mul 7 6 5;add 8 7 5;out 8'),
                   ('heavy_worley', FRACT + 'c 9 1 1 1 1;c 10 0 0 0 0;worley3 11 2 9 10 3;mul 12 11 6;abs 13 12;out 13')):
    open('%s/%s.pbrt' % (out, name), 'w').write((HEAD % '').replace('"integer xresolution" 160 "integer yresolution" 120',
         '"integer xresolution" 1280 "integer yresolution" 960') + graph('spectrum', prog) + DIFF + QUAD)
