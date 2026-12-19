# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Cards of node_values.py with their inputs written out (nodes the uv ramps alone can't test).

Each: label, node id, (output name, type), the node's USD inputs. {u}, {v}, {uv}: the card's u, v
(floats) and uv (float2) outputs to connect to.
"""
KEYS = 'float[] inputs:%s = [0, .25, .6, 1]'
COLORS = 'color3f[] inputs:%s = [(.9, .1, .1), (.1, .8, .2), (.2, .2, 1), (1, .9, .3)]'
FLOATS = 'float[] inputs:%s = [.1, .9, .3, 1]'
T = 'float inputs:t.connect = <{u}>'


def basis(name, b):
    return 'string[] inputs:%s = ["%s", "%s", "%s", "%s"]' % ((name,) + (b,) * 4)


CASES = []
for b in ('linear', 'constant', 'catmull-rom', 'monotonecubic', 'bezier', 'bspline', 'hermite'):
    CASES.append(dict(label='ramp_color_' + b, id='kma_ramp_color', out=('out', 'color3'),
                      ins=[T, KEYS % 'keys', COLORS % 'values', basis('basis', b)]))
    CASES.append(dict(label='ramp_float_' + b, id='kma_ramp_float', out=('out', 'float'),
                      ins=[T, KEYS % 'keys', FLOATS % 'values', basis('basis', b)]))
# Images: {img} is a small texture node_values.py writes (tex.exr), {nrm} a normal map (nrm.exr).
FILE = 'asset inputs:file = @{img}@'
HEX = dict(id='ND_hextiledimage_color3', out=('out', 'color3'))
CASES += [
    dict(label='image', id='ND_image_color3', out=('out', 'color3'), ins=[FILE]),
    dict(label='tiledimage', id='ND_tiledimage_color3', out=('out', 'color3'), ins=[FILE, 'float2 inputs:uvtiling = (3, 2)']),
    dict(label='hextile_plain', ins=[FILE, 'float2 inputs:tiling = (3, 3)', 'float inputs:rotation = 0', 'float inputs:scale = 0',
                                     'float inputs:offset = 0'], **HEX),
    dict(label='hextile_rotation', ins=[FILE, 'float2 inputs:tiling = (3, 3)', 'float inputs:scale = 0', 'float inputs:offset = 0'], **HEX),
    dict(label='hextile_scale', ins=[FILE, 'float2 inputs:tiling = (3, 3)', 'float inputs:rotation = 0', 'float inputs:offset = 0'], **HEX),
    dict(label='hextile_offset', ins=[FILE, 'float2 inputs:tiling = (3, 3)', 'float inputs:rotation = 0', 'float inputs:scale = 0'], **HEX),
    dict(label='hextile_all', ins=[FILE, 'float2 inputs:tiling = (4, 4)', 'float inputs:falloff = .3',
                                   'float inputs:falloffcontrast = .8'], **HEX),
    dict(label='hextile_normal', id='ND_hextilednormalmap_vector3', out=('out', 'vector3'), surface=True,
         ins=['asset inputs:file = @{nrm}@', 'float2 inputs:tiling = (3, 3)', 'float inputs:scale = 0', 'float inputs:offset = 0']),
    dict(label='hextile_normal_plain', id='ND_hextilednormalmap_vector3', out=('out', 'vector3'), surface=True,
         ins=['asset inputs:file = @{nrm}@', 'float2 inputs:tiling = (3, 3)', 'float inputs:rotation = 0', 'float inputs:scale = 0',
              'float inputs:offset = 0']),
]
CASES += [
    dict(label='ramp_color_mixed', id='kma_ramp_color', out=('out', 'color3'),
         ins=[T, KEYS % 'keys', COLORS % 'values',
              'string[] inputs:basis = ["constant", "linear", "catmull-rom", "linear"]']),
    dict(label='ramp_color_unsorted', id='kma_ramp_color', out=('out', 'color3'),
         ins=[T, 'float[] inputs:keys = [.6, 0, 1, .25]',
              'color3f[] inputs:values = [(.2, .2, 1), (.9, .1, .1), (1, .9, .3), (.1, .8, .2)]', basis('basis', 'linear')]),
    dict(label='ramp_color_inset', id='kma_ramp_color', out=('out', 'color3'),
         ins=[T, 'float[] inputs:keys = [.2, .5, .8]', 'color3f[] inputs:values = [(.9, .1, .1), (.1, .8, .2), (.2, .2, 1)]',
              'string[] inputs:basis = ["linear", "linear", "linear"]']),
    dict(label='ramp_float_monotone_rising', id='kma_ramp_float', out=('out', 'float'),
         ins=[T, KEYS % 'keys', 'float[] inputs:values = [.05, .2, .8, 1]', basis('basis', 'monotonecubic')]),
    dict(label='ramp_color_default', id='kma_ramp_color', out=('out', 'color3'), ins=[T]),
    dict(label='rampconst_color', id='kma_rampconst_color', out=('out', 'color3'),
         ins=[T, KEYS % 'vkeys', COLORS % 'vvalues', basis('vbasis', 'linear')]),
    dict(label='rampconst_float', id='kma_rampconst_float', out=('out', 'float'),
         ins=[T, KEYS % 'fkeys', FLOATS % 'fvalues', basis('fbasis', 'catmull-rom')]),
    dict(label='tangentrotate', id='kma_tangentrotate', out=('out', 'vector3'),
         ins=['float inputs:amount.connect = <{u}>', 'color3f inputs:tangent = (1, 0, 0)', 'color3f inputs:axis = (0, 0, 1)']),
    dict(label='tangentrotate_default', id='kma_tangentrotate', out=('out', 'vector3'),
         ins=['float inputs:amount.connect = <{u}>']),
    # Karma's Voronoi noise. 3D: MaterialX's Worley cells, compared pixel by pixel. 2D: other cells (built in): by the mean.
    dict(label='voronoi2d_f', id='kma_voronoinoise2d_float', out=('distance', 'float'),
         ins=['float2 inputs:texcoord.connect = <{uv}>', 'float2 inputs:freq = (14, 14)']),
    dict(label='voronoi2d_v3', id='kma_voronoinoise2d_vector3', out=('distance', 'vector3'),
         ins=['float2 inputs:texcoord.connect = <{uv}>', 'float2 inputs:freq = (14, 14)', 'float2 inputs:offset = (.3, .7)']),
    dict(label='voronoi2d_jitter', id='kma_voronoinoise2d_vector2', out=('distance', 'vector2'),
         ins=['float2 inputs:texcoord.connect = <{uv}>', 'float2 inputs:freq = (14, 14)', 'float inputs:jitter = .4']),
    dict(label='voronoi3d_v3', id='kma_voronoinoise3d_vector3', out=('distance', 'vector3'),
         ins=['float3 inputs:freq = (5, 5, 5)']),
    dict(label='voronoi3d_jitter', id='kma_voronoinoise3d_float', out=('distance', 'float'),
         ins=['float3 inputs:freq = (5, 5, 5)', 'float inputs:jitter = .5']),
    # Karma's hex tiling: its tile offsets are built in, ours are MaterialX's: compared by the mean.
    dict(label='khex_plain', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0']),
    dict(label='khex_default', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08']),
    dict(label='khex_rot', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'float inputs:rot = 30']),
    dict(label='khex_scale', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'float inputs:scale = 2']),
    dict(label='khex_randscale', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'float inputs:rand_scale = .5']),
    dict(label='khex_seed', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'int inputs:seed = 3']),
    dict(label='khex_contrast', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'float inputs:contrast = .75']),
    dict(label='khex_falloff', id='kma_color_hextiling', out=('out', 'vector4'),
         ins=['asset inputs:file = @{img}@', 'float2 inputs:texcoord.connect = <{uv}>', 'float inputs:size = .08', 'float inputs:rand_rot = 0', 'float inputs:contrast_falloff = .1']),
    dict(label='ocio_709_to_scene', id='kma_ocio_transform', out=('to', 'color3'),
         ins=['color3f inputs:from.connect = <{m}/c.outputs:out>', 'string inputs:fromspace = "Linear Rec.709 (sRGB)"',
              'string inputs:tospace = "scene_linear"'],
         pre=[('c', 'ND_combine3_color3', ['float inputs:in1.connect = <{u}>', 'float inputs:in2.connect = <{v}>', 'float inputs:in3 = .3'],
               'color3f outputs:out')]),
    dict(label='ocio_scene_to_709', id='kma_ocio_transform', out=('to', 'color3'),
         ins=['color3f inputs:from.connect = <{m}/c.outputs:out>', 'string inputs:fromspace = "scene_linear"',
              'string inputs:tospace = "Linear Rec.709 (sRGB)"'],
         pre=[('c', 'ND_combine3_color3', ['float inputs:in1.connect = <{u}>', 'float inputs:in2.connect = <{v}>', 'float inputs:in3 = .3'],
               'color3f outputs:out')]),
    dict(label='ocio_acescg', id='kma_ocio_transform', out=('to', 'color3'),
         ins=['color3f inputs:from.connect = <{m}/c.outputs:out>', 'string inputs:fromspace = "Linear Rec.709 (sRGB)"',
              'string inputs:tospace = "ACEScg"'],
         pre=[('c', 'ND_combine3_color3', ['float inputs:in1.connect = <{u}>', 'float inputs:in2.connect = <{v}>', 'float inputs:in3 = .3'],
               'color3f outputs:out')]),
    dict(label='melanin_color', id='kma_melanin', out=('color', 'color3'),
         ins=['float inputs:melanin.connect = <{u}>', 'float inputs:redness.connect = <{v}>']),
    dict(label='melanin_absorp', id='kma_melanin', out=('absorp', 'color3'),
         ins=['float inputs:melanin.connect = <{u}>', 'float inputs:redness.connect = <{v}>']),
    dict(label='melanin_pheo', id='kma_melanin', out=('color', 'color3'),
         ins=['float inputs:melanin.connect = <{u}>', 'float inputs:pheomelanin.connect = <{v}>', 'float inputs:redness = .5']),
    dict(label='melanin_mode1', id='kma_melanin', out=('color', 'color3'),
         ins=['float inputs:melanin.connect = <{u}>', 'float inputs:redness.connect = <{v}>', 'int inputs:mode = 1']),
    dict(label='blackbody_low', id='ND_blackbody', out=('out', 'color3'), scale=.02,
         ins=['float inputs:temperature.connect = <{m}/temp.outputs:out>'],
         pre=[('temp', 'ND_remap_float', ['float inputs:in.connect = <{u}>', 'float inputs:outlow = 800', 'float inputs:outhigh = 6500'], 'float outputs:out')]),
    dict(label='blackbody_cold', id='ND_blackbody', out=('out', 'color3'), scale=1,
         ins=['float inputs:temperature.connect = <{m}/temp.outputs:out>'],
         pre=[('temp', 'ND_remap_float', ['float inputs:in.connect = <{u}>', 'float inputs:outlow = 400', 'float inputs:outhigh = 2600'], 'float outputs:out')]),
    dict(label='blackbody_mid', id='ND_blackbody', out=('out', 'color3'), scale=0.002,
         ins=['float inputs:temperature.connect = <{m}/temp.outputs:out>'],
         pre=[('temp', 'ND_remap_float', ['float inputs:in.connect = <{u}>', 'float inputs:outlow = 2000', 'float inputs:outhigh = 12000'], 'float outputs:out')]),
    dict(label='blackbody_hot', id='ND_blackbody', out=('out', 'color3'), scale=0.0002,
         ins=['float inputs:temperature.connect = <{m}/temp.outputs:out>'],
         pre=[('temp', 'ND_remap_float', ['float inputs:in.connect = <{u}>', 'float inputs:outlow = 10000', 'float inputs:outhigh = 40000'], 'float outputs:out')]),
]
