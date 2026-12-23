# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# Scene pairs for run.sh: <case>_map.pbrt and <case>_ref.pbrt (the normal authored).
import sys, numpy as np
out = sys.argv[1]

def pfm(name, rgb):
    img = np.broadcast_to(np.asarray(rgb, '<f4'), (4, 4, 3))
    with open('%s/%s' % (out, name), 'wb') as f:
        f.write(b'PF\n4 4\n-1.0\n' + img.tobytes())

def norm(v):
    v = np.asarray(v, float)
    return v / np.linalg.norm(v)

P = np.array([[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], float)
UV = {'plain': [[0, 0], [1, 0], [1, 1], [0, 1]],
      'mirror_u': [[1, 0], [0, 0], [0, 1], [1, 1]],
      'mirror_v': [[0, 1], [1, 1], [1, 0], [0, 0]],
      'rot90': [[0, 1], [0, 0], [1, 0], [1, 1]]}
T = {'plain': (1, 0, 0), 'mirror_u': (-1, 0, 0), 'mirror_v': (1, 0, 0), 'rot90': (0, 1, 0)}
B = {'plain': (0, 1, 0), 'mirror_u': (0, 1, 0), 'mirror_v': (0, -1, 0), 'rot90': (-1, 0, 0)}
N = np.array([0, 0, 1.])
MATS = {'diffuse': 'Material "diffuse" "rgb reflectance" [.6 .5 .4]',
        'metal': 'Material "conductor" "float roughness" .2 "bool remaproughness" false',
        'layered': 'Material "punkraylayered" "rgb reflectance" [.3 .1 .1] "float roughness" .3',
        'glass': 'Material "dielectric" "float roughness" .2'}

def scene(name, mat, uv, n, xform='', tex='', stock=''):
    fl = lambda a: ' '.join('%.9g' % x for x in np.ravel(a))
    open('%s/%s.pbrt' % (out, name), 'w').write('''
LookAt 0.6 -1.2 4  0 0 0  0 1 0
Camera "perspective" "float fov" 40
Sampler "zsobol" "integer pixelsamples" 64
Integrator "volpath" "integer maxdepth" %d
Film "rgb" "integer xresolution" 96 "integer yresolution" 96 "string filename" "x.pfm"
WorldBegin
AttributeBegin
  AreaLightSource "diffuse" "rgb L" [20 14 8] "bool twosided" true
  Shape "trianglemesh" "integer indices" [0 1 2 0 2 3] "point3 P" [2 1 2.5  3 1 2.5  3 2 2  2 2 2]
AttributeEnd
LightSource "distant" "point3 from" [-2 1 1.5] "point3 to" [0 0 0] "rgb L" [0.2 0.5 1.5]
LightSource "infinite" "rgb L" [.05 .05 .05]
# (Direct light only, but for glass: rays leave authored normals from a lifted point and could meet the quad again.)
# (Black just below: normal maps take no light from behind the surface, authored normals do.)
Material "diffuse" "rgb reflectance" [0 0 0]
Shape "bilinearmesh" "point3 P" [-50 -50 -.01  50 -50 -.01  -50 50 -.01  50 50 -.01]
%s
%s %s
%s
Shape "trianglemesh" "integer indices" [0 1 2 0 2 3] "point3 P" [%s] "point2 uv" [%s] "normal N" [%s]
''' % (4 if 'dielectric' in mat else 1, tex, mat, stock, xform, fl(P), fl(uv), fl([n] * 4)))

m = norm([0.35, 0.2, 1])
pfm('tilt.pfm', m * .5 + .5)
TEX = 'Texture "nm" "float" "imagemap" "string filename" "%s" "string encoding" "linear"%s'
USE = ' "texture punkraynormalmap" "nm"'
for k, uv in UV.items():
    world = m[0] * np.array(T[k]) + m[1] * np.array(B[k]) + m[2] * N
    for mn, mat in MATS.items():
        if k != 'plain' and mn in ('layered', 'glass'):
            continue
        scene('%s-%s_map' % (k, mn), mat, uv, N, tex=TEX % ('tilt.pfm', ''), stock=USE)
        scene('%s-%s_ref' % (k, mn), mat, uv, world)
world = m  # (plain UVs)
# A mirroring transform: normals go with it, and so do T and B.
for s, mat in (('map', 1), ('ref', 0)):
    scene('flipx-diffuse_' + s, MATS['diffuse'], UV['plain'], N if mat else world,
          xform='Scale -1 1 1', tex=TEX % ('tilt.pfm', '') if mat else '', stock=USE if mat else '')
# pbrt's own normalmap parameter is the same on unmirrored UVs.
scene('stock-metal_map', MATS['metal'], UV['plain'], N, tex=TEX % ('tilt.pfm', ''), stock=USE)
scene('stock-metal_ref', MATS['metal'], UV['plain'], N, stock=' "string normalmap" "tilt.pfm"')
# Strength 0.5 (MaterialX scale) and a flipped green channel (DirectX).
w = norm([m[0] * .5, -m[1] * .5, m[2]])
scene('strength-metal_map', MATS['metal'], UV['plain'], N, tex=TEX % ('tilt.pfm', ''),
      stock=USE + ' "float punkraynormalscale" [1 -1 2] "float punkraynormalbias" [-.5 .5 -1]')
scene('strength-metal_ref', MATS['metal'], UV['plain'], w)
# A black texel is no normal (MaterialX).
pfm('black.pfm', [0, 0, 0])
scene('black-metal_map', MATS['metal'], UV['plain'], N, tex=TEX % ('black.pfm', ''), stock=USE)
scene('black-metal_ref', MATS['metal'], UV['plain'], N)
# The image's orientation: the right half and the upper half of the quad tilt.
img = np.zeros((4, 4, 3), '<f4') + np.float32([.5, .5, 1])
img[2:, 2:] = m * .5 + .5  # PFM rows go bottom up: upper right
with open(out + '/corner.pfm', 'wb') as f:
    f.write(b'PF\n4 4\n-1.0\n' + img.tobytes())
scene('corner-metal_map', MATS['metal'], UV['plain'], N, tex=TEX % ('corner.pfm', ''), stock=USE)
scene('corner-metal_ref', MATS['metal'], UV['plain'], N, stock=' "string normalmap" "corner.pfm"')

# A normal tilted away from a grazing viewer: a diffuse surface looks as it does
# from above, not black (compare.py: the middle of the image).
t = norm([.5, 0, .866])
pfm('away.pfm', t * .5 + .5)
for s, eye in (('map', '-3.86 0 1.04'), ('ref', '0 0 4')):
    open('%s/rim-diffuse_%s.pbrt' % (out, s), 'w').write('''
LookAt %s  0 0 0  0 1 0
Camera "perspective" "float fov" 12
Sampler "zsobol" "integer pixelsamples" 64
Integrator "volpath" "integer maxdepth" 2
Film "rgb" "integer xresolution" 32 "integer yresolution" 32 "string filename" "x.pfm"
WorldBegin
LightSource "distant" "point3 from" [1 1 3] "point3 to" [0 0 0] "rgb L" [1 1 1]
%s
Material "diffuse" "rgb reflectance" [.5 .5 .5]%s
Shape "trianglemesh" "integer indices" [0 1 2 0 2 3] "point3 P" [-2 -2 0  2 -2 0  2 2 0  -2 2 0]
  "point2 uv" [0 0  1 0  1 1  0 1]
''' % (eye, TEX % ('away.pfm', ''), USE))
# Thin walls: light passes a mapped wall the same way for shadow rays and paths
# (the reference has the normal authored).
thin = 'Material "punkraylayered" "rgb reflectance" [.2 .2 .2] "float roughness" .2 "rgb transmittance" [.7 .7 .7]'
wall = '''AttributeBegin
Material "diffuse" "rgb reflectance" [.7 .7 .7]
Translate 0 0 -1 Scale 3 3 1
Shape "trianglemesh" "integer indices" [0 1 2 0 2 3] "point3 P" [-1 -1 0 1 -1 0 1 1 0 -1 1 0]
AttributeEnd
'''
scene('thin-layered_map', thin, UV['plain'], N, tex=wall + TEX % ('tilt.pfm', ''), stock=USE)
scene('thin-layered_ref', thin, UV['plain'], m, tex=wall)
