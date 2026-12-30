"""Scene of the MaterialX graph tests (CLOSUREPLAN C6): one sphere per material under a white sky, seen
straight on. graphs_scene.py <dir> writes <dir>/graphs.usda, its images and <dir>/cases.txt."""
import os, sys
import numpy as np

N = 6  # spheres per row


def lines(d):
    return ''.join('            %s\n' % x for x in d)


def shader(name, nodeid, *inputs):
    return ('        def Shader "%s" {\n            uniform token info:id = "%s"\n%s%s        }\n' %
            (name, nodeid, lines('%s' % i for i in inputs), '            token outputs:out\n'))


def link(typ, name, node):
    return '%s inputs:%s.connect = <../%s.outputs:out>' % (typ, name, node)


def f(name, v): return 'float inputs:%s = %g' % (name, v)
def c(name, *v): return 'color3f inputs:%s = (%g, %g, %g)' % ((name,) + v)
def v2(name, *v): return 'float2 inputs:%s = (%g, %g)' % ((name,) + v)


SS, OP = 'ND_standard_surface_surfaceshader', 'ND_open_pbr_surface_surfaceshader'
RED = (.7, .12, .08)
IMAGE = shader('img', 'ND_image_color3', 'asset inputs:file = @color.exr@')
MASK = shader('mask', 'ND_image_float', 'asset inputs:file = @mask.exr@')


def bsdfs(bsdf, *nodes):
    return ''.join(nodes) + shader('s', 'ND_surface', link('token', 'bsdf', bsdf))


DIFF = shader('diff', 'ND_oren_nayar_diffuse_bsdf', c('color', *RED))
GOLD = shader('gold', 'ND_conductor_bsdf', v2('roughness', .09, .09))
WATER = shader('water', 'ND_dielectric_bsdf', f('ior', 1.33), v2('roughness', .001, .001))

CASES = {
    'ss_default': shader('s', SS, c('base_color', *RED)),
    'ss_metal': shader('s', SS, c('base_color', .9, .6, .3), f('metalness', 1), f('specular_roughness', .4)),
    'ss_glass': shader('s', SS, f('transmission', 1), f('specular_roughness', .05)),
    'ss_coat': shader('s', SS, c('base_color', *RED), f('coat', 1), f('coat_roughness', .1)),
    'ss_skin': shader('s', SS, f('subsurface', 1), c('subsurface_color', .8, .5, .4), 'color3f inputs:subsurface_radius = (.1, .05, .03)'),
    'ss_sheen': shader('s', SS, c('base_color', *RED), f('sheen', 1), f('sheen_roughness', .5)),
    'ss_image': IMAGE + MASK + shader('s', SS, link('color3f', 'base_color', 'img'), link('float', 'specular_roughness', 'mask')),
    'op_default': shader('s', OP, c('base_color', *RED)),
    'op_coat': shader('s', OP, c('base_color', *RED), f('coat_weight', 1), f('coat_roughness', .2)),
    'op_metal': shader('s', OP, c('base_color', .9, .6, .3), f('base_metalness', 1), f('specular_roughness', .4)),
    'op_glass': shader('s', OP, f('transmission_weight', 1), c('transmission_color', .3, .8, .5), f('transmission_depth', 1), f('specular_roughness', .05)),
    'op_fuzz': shader('s', OP, c('base_color', *RED), f('fuzz_weight', 1)),
    'op_skin': shader('s', OP, f('subsurface_weight', 1), c('subsurface_color', .8, .5, .4), f('subsurface_radius', .1)),
    'op_leaf': shader('s', OP, f('subsurface_weight', 1), c('subsurface_color', .3, .6, .2), 'bool inputs:geometry_thin_walled = 1'),
    'op_film': shader('s', OP, c('base_color', .02, .02, .02), f('thin_film_weight', 1), f('thin_film_thickness', .4), f('specular_roughness', .1)),
    'op_glow': shader('s', OP, c('base_color', 0, 0, 0), f('coat_weight', 1), c('emission_color', 1, .5, .2), f('emission_luminance', 1)),
    'op_cutout': shader('s', OP, c('base_color', *RED), f('geometry_opacity', .5)),
    'gltf': shader('s', 'ND_gltf_pbr_surfaceshader', c('base_color', *RED), f('metallic', 0), f('roughness', .4)),
    'lama': shader('d', 'ND_lama_diffuse', c('color', *RED)) + shader('g', 'ND_lama_dielectric', f('roughness', .1)) +
            shader('l', 'ND_lama_layer_bsdf', link('token', 'materialTop', 'g'), link('token', 'materialBase', 'd')) +
            shader('s', 'ND_lama_surface', link('token', 'materialFront', 'l')),
    'g_diffuse': bsdfs('diff', DIFF),
    'g_gold': bsdfs('gold', GOLD),
    'g_wet': bsdfs('l', DIFF, MASK, shader('water', 'ND_dielectric_bsdf', f('ior', 1.33), v2('roughness', .001, .001), link('float', 'weight', 'mask')),
                   shader('l', 'ND_layer_bsdf', link('token', 'top', 'water'), link('token', 'base', 'diff'))),
    'g_mix': bsdfs('m', DIFF, GOLD, MASK, shader('m', 'ND_mix_bsdf', link('token', 'fg', 'gold'), link('token', 'bg', 'diff'), link('float', 'mix', 'mask'))),
    # The plan's production materials.
    'p_wet': bsdfs('wet', MASK, shader('ground', 'ND_oren_nayar_diffuse_bsdf', c('color', .35, .25, .15), f('roughness', .5)),
                   shader('water', 'ND_dielectric_bsdf', f('ior', 1.33), v2('roughness', .001, .001), link('float', 'weight', 'mask')),
                   shader('murk', 'ND_anisotropic_vdf', 'vector3f inputs:absorption = (.1, .2, .5)', 'vector3f inputs:scattering = (0, 0, 0)'),
                   shader('film', 'ND_layer_vdf', link('token', 'top', 'water'), link('token', 'base', 'murk')),
                   shader('wet', 'ND_layer_bsdf', link('token', 'top', 'film'), link('token', 'base', 'ground'))),
    'p_dirt': bsdfs('m', MASK, GOLD, DIFF, shader('lacquer', 'ND_dielectric_bsdf', v2('roughness', .01, .01)),
                    shader('clean', 'ND_layer_bsdf', link('token', 'top', 'lacquer'), link('token', 'base', 'gold')),
                    shader('m', 'ND_mix_bsdf', link('token', 'fg', 'diff'), link('token', 'bg', 'clean'), link('float', 'mix', 'mask'))),
    'p_oxide': bsdfs('m', MASK, shader('copper', 'ND_conductor_bsdf', c('ior', .27, .68, 1.32), c('extinction', 3.6, 2.63, 2.29), v2('roughness', .06, .06)),
                     shader('rust', 'ND_oren_nayar_diffuse_bsdf', c('color', .15, .4, .32), f('roughness', .8)),
                     shader('m', 'ND_mix_bsdf', link('token', 'fg', 'rust'), link('token', 'bg', 'copper'), link('float', 'mix', 'mask'))),
    'p_carpaint': bsdfs('l', shader('paint', 'ND_oren_nayar_diffuse_bsdf', c('color', .4, .02, .03)),
                        shader('flake', 'ND_conductor_bsdf', c('ior', 1.35, .97, .62), c('extinction', 7.47, 6.4, 5.3), v2('roughness', .12, .12)),
                        shader('m', 'ND_mix_bsdf', link('token', 'fg', 'flake'), link('token', 'bg', 'paint'), f('mix', .3)),
                        shader('clear', 'ND_dielectric_bsdf', v2('roughness', .0005, .0005)),
                        shader('l', 'ND_layer_bsdf', link('token', 'top', 'clear'), link('token', 'base', 'm'))),
    'p_skin': bsdfs('l', shader('flesh', 'ND_subsurface_bsdf', c('color', .8, .5, .4), 'vector3f inputs:radius = (.1, .05, .03)'),
                    shader('broad', 'ND_dielectric_bsdf', f('ior', 1.4), v2('roughness', .2, .2)),
                    shader('sharp', 'ND_dielectric_bsdf', f('ior', 1.4), v2('roughness', .05, .05)),
                    shader('two', 'ND_mix_bsdf', link('token', 'fg', 'sharp'), link('token', 'bg', 'broad'), f('mix', .3)),
                    shader('l', 'ND_layer_bsdf', link('token', 'top', 'two'), link('token', 'base', 'flesh'))),
    'op_weight': shader('s', OP, c('base_color', .8, .8, .8), f('base_weight', .35)),
    'g_mix_half': bsdfs('m', DIFF, GOLD, shader('m', 'ND_mix_bsdf', link('token', 'fg', 'gold'), link('token', 'bg', 'diff'), f('mix', .5))),
}


def exr(path, a):
    """An uncompressed float EXR (rows from the top)."""
    import struct
    a = np.asarray(a, '<f4')
    h, w = a.shape[:2]
    names = ['Y'] if a.ndim == 2 else ['B', 'G', 'R']
    planes = [a] if a.ndim == 2 else [a[..., 2], a[..., 1], a[..., 0]]
    attr = lambda n, t, d: n.encode() + b'\0' + t.encode() + b'\0' + struct.pack('<i', len(d)) + d
    box = struct.pack('<4i', 0, 0, w - 1, h - 1)
    head = struct.pack('<2i', 20000630, 2)
    head += attr('channels', 'chlist', b''.join(n.encode() + b'\0' + struct.pack('<4i', 2, 0, 1, 1) for n in names) + b'\0')
    head += attr('compression', 'compression', b'\0') + attr('dataWindow', 'box2i', box) + attr('displayWindow', 'box2i', box)
    head += attr('lineOrder', 'lineOrder', b'\0') + attr('pixelAspectRatio', 'float', struct.pack('<f', 1))
    head += attr('screenWindowCenter', 'v2f', struct.pack('<2f', 0, 0)) + attr('screenWindowWidth', 'float', struct.pack('<f', 1)) + b'\0'
    size = 8 + 4 * w * len(names)
    with open(path, 'wb') as o:
        o.write(head + b''.join(struct.pack('<Q', len(head) + 8 * h + y * size) for y in range(h)))
        for y in range(h):
            o.write(struct.pack('<2i', y, size - 8) + b''.join(p[y].tobytes() for p in planes))


def main(out):
    os.makedirs(out, exist_ok=True)
    y, x = np.mgrid[0:64, 0:64]
    check = ((x // 8 + y // 8) % 2).astype('f4')
    exr(out + '/mask.exr', .1 + .8 * check)
    exr(out + '/color.exr', np.stack([.2 + .5 * check, .3 + 0 * check, .6 - .4 * check], -1))
    rows = (len(CASES) + N - 1) // N
    s = '#usda 1.0\n(\n    upAxis = "Y"\n    metersPerUnit = 1\n    defaultPrim = "World"\n)\ndef Xform "World" {\n'
    # (Orthographic, in tenths of a unit; spheres of radius 1, 2.4 apart.)
    s += '''    def Camera "cam" {
        token projection = "orthographic"
        float horizontalAperture = %g
        float verticalAperture = %g
        float2 clippingRange = (1, 100)
        double3 xformOp:translate = (0, 0, 20)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def DomeLight "sky" {
        float inputs:intensity = 1
    }
''' % (24 * N, 24 * rows)
    # A flat grid of points on the front half would shade like the sphere; a UV sphere has the uvs the images need.
    nu, nv = 96, 48
    P, st, idx = [], [], []
    for j in range(nv + 1):
        for i in range(nu + 1):
            a, b = 2 * np.pi * i / nu, np.pi * j / nv
            P.append('(%.6f, %.6f, %.6f)' % (np.sin(b) * np.sin(a), -np.cos(b), np.sin(b) * np.cos(a)))
            st.append('(%.5f, %.5f)' % (4 * i / nu, 2 * j / nv))
    for j in range(nv):
        for i in range(nu):
            k = j * (nu + 1) + i
            idx += [k, k + 1, k + nu + 2, k + nu + 1]
    mesh = '''int[] faceVertexCounts = [%s]
            int[] faceVertexIndices = [%s]
            point3f[] points = [%s]
            normal3f[] normals = [%s] ( interpolation = "vertex" )
            texCoord2f[] primvars:st = [%s] ( interpolation = "vertex" )
            uniform token subdivisionScheme = "none"''' % (
        ', '.join(['4'] * (nu * nv)), ', '.join(map(str, idx)), ', '.join(P), ', '.join(P), ', '.join(st))
    for i, (name, nodes) in enumerate(CASES.items()):
        px, py = (i % N - (N - 1) / 2) * 2.4, ((rows - 1) / 2 - i // N) * 2.4
        kind = 'mtlx:surface'
        s += '''    def Material "m_%s" {
        token outputs:%s.connect = <s.outputs:out>
%s    }
    def Mesh "%s" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
            %s
            double3 xformOp:translate = (%g, %g, 0)
            uniform token[] xformOpOrder = ["xformOp:translate"]
            rel material:binding = </World/m_%s>
    }
''' % (name, kind, nodes.replace('<../', '</World/m_%s/' % name), name, mesh, px, py, name)
    s += '}\n'
    open(out + '/graphs.usda', 'w').write(s)
    open(out + '/cases.txt', 'w').write('\n'.join(CASES) + '\n')


if __name__ == '__main__':
    main(sys.argv[1])
