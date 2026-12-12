# python3 tests/textured_lights/make_scenes.py <outdir>
# Textured emitters (PERFPLAN P7, pbrt patch 157): a 2x2 quad (two triangles)
# with an emission texture over a floor, beside 16 small plain lamps. All
# emitters are two-sided and hidden from the camera (the texture's own
# aliasing would otherwise dominate the noise).
#   ramp     the texture is u^8 (mean 1/9)
#   sparse   a few bright 3x3-texel spots on black (a sign)
#   isparse  the sparse quad as an object instance (mesh-mode emitter)
#   image    the sparse image as the light's own "filename" (a USD rect
#            light's texture), not an emission texture
# Each has <name>.pbrt (64 spp) and <name>_ref.pbrt (16384 spp).
import os, re, sys
import numpy as np

out = os.path.abspath(sys.argv[1])
os.makedirs(out, exist_ok=True)


def pfm(name, img):
    h, w = img.shape[:2]
    with open(os.path.join(out, name), 'wb') as f:
        f.write(b'PF\n%d %d\n-1\n' % (w, h))
        f.write(np.ascontiguousarray(img[::-1], dtype='<f4').tobytes())


u = (np.arange(256) + 0.5) / 256
pfm('tex_ramp.pfm', np.repeat(np.repeat((u ** 8)[None, :, None], 256, 0), 3, 2))
sp = np.zeros((64, 64, 3))
rng = np.random.default_rng(1)
for y, x in rng.integers(4, 60, (6, 2)):
    sp[y - 1:y + 2, x - 1:x + 2] = 40.0
pfm('tex_sparse.pfm', sp)

QUAD = ('Shape "trianglemesh" "point3 P" [-1 0.8 -1.5 1 0.8 -1.5 1 2.8 -1.5 -1 2.8 -1.5] '
        '"point2 uv" [0 0 1 0 1 1 0 1] "integer indices" [0 1 2 0 2 3]\n')
HIDE = '"bool punkraycamera" false "bool twosided" true'


def scene(name, spp, light):
    s = ('LookAt 0 3 5  0 0.5 0  0 1 0\nCamera "perspective" "float fov" 55\n'
         'Sampler "zsobol" "integer pixelsamples" %d\n'
         'Integrator "volpath" "integer maxdepth" 3\n'
         'Film "rgb" "integer xresolution" 200 "integer yresolution" 150 '
         '"string filename" "%s.pfm"\nWorldBegin\n' % (spp, name))
    s += ('AttributeBegin\nMaterial "diffuse" "rgb reflectance" [0.5 0.5 0.5]\n'
          'Shape "bilinearmesh" "point3 P" [-4 0 -4 4 0 -4 -4 0 4 4 0 4] '
          '"integer indices" [0 1 2 3]\nAttributeEnd\n')
    for i in range(16):
        a = 2 * np.pi * i / 16
        x, z = 2.5 * np.cos(a), 2.5 * np.sin(a)
        s += ('AttributeBegin\nAreaLightSource "diffuse" "rgb L" [3 3 3] %s\n'
              'Material "diffuse" "rgb reflectance" [0 0 0]\n'
              'Shape "trianglemesh" "point3 P" [%g 1.5 %g %g 1.5 %g %g 1.5 %g %g 1.5 %g] '
              '"integer indices" [0 2 1 0 3 2]\nAttributeEnd\n'
              % (HIDE, x - .1, z - .1, x + .1, z - .1, x + .1, z + .1, x - .1, z + .1))
    s += light
    open(os.path.join(out, name + '.pbrt'), 'w').write(s)


def textured(tex, scale):
    return ('Texture "em" "spectrum" "imagemap" "string filename" "tex_%s.pfm"\n'
            'AreaLightSource "diffuse" "rgb L" [1 1 1] "string punkrayltexture" "em" '
            '"float scale" %g %s\nMaterial "diffuse" "rgb reflectance" [0 0 0]\n'
            % (tex, scale, HIDE))


lights = {
    'ramp': 'AttributeBegin\n' + textured('ramp', 4) + QUAD + 'AttributeEnd\n',
    'sparse': 'AttributeBegin\n' + textured('sparse', 1) + QUAD + 'AttributeEnd\n',
    'isparse': ('ObjectBegin "sign"\n' + textured('sparse', 1) + QUAD + 'ObjectEnd\n'
                'AttributeBegin\nObjectInstance "sign"\nAttributeEnd\n'),
    'image': ('AttributeBegin\nAreaLightSource "diffuse" "string filename" "tex_sparse.pfm" %s\n'
              'Material "diffuse" "rgb reflectance" [0 0 0]\n' % HIDE + QUAD + 'AttributeEnd\n'),
}
for name, light in lights.items():
    scene(name, 64, light)
    scene(name + '_ref', 16384, light)
