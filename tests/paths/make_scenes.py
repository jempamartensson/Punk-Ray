# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Scenes for run.sh: for each name a normal render (<name>.pbrt) and a path
recording (<name>_rec.pbrt) of the same scene. Only rig's and fog's recordings
keep the lights, to show that they don't matter."""
import sys

out = sys.argv[1]
spp = int(sys.argv[2]) if len(sys.argv) > 2 else 1024

HEAD = '''LookAt 0 1.6 -5  0 0.9 0  0 1 0
Camera "perspective" "float fov" 40
Sampler "independent" "integer pixelsamples" %d "integer seed" %d
PixelFilter "gaussian"
Film "rgb" "integer xresolution" 64 "integer yresolution" 48 "string filename" "%s.pfm"
  "bool punkraykeepcolorspace" true
Integrator "volpath" "integer maxdepth" %d%s
WorldBegin
'''
SPHERE = '''AttributeBegin
Material "interface"
Translate -1.2 2.4 -0.5
AreaLightSource "diffuse" "rgb L" [12 12 12]
Shape "sphere" "float radius" 0.5
AttributeEnd
'''
QUAD = '''AttributeBegin
Material "interface"
AreaLightSource "diffuse" "blackbody L" 3000 "float scale" 6
Shape "trianglemesh" "point3 P" [0.6 2.8 -1  2.2 2.8 -1  2.2 2.8 1  0.6 2.8 1] "integer indices" [0 1 2 0 2 3]
AttributeEnd
'''
DOME = 'LightSource "infinite" "rgb L" [0.5 0.5 0.5]\n'
GROUND = '''Material "diffuse" "rgb reflectance" [0.6 0.5 0.4]
Shape "trianglemesh" "point3 P" [-6 0 -6  6 0 -6  6 0 6  -6 0 6] "integer indices" [0 2 1 0 3 2]
'''
OBJECTS = GROUND + '''AttributeBegin
Material "conductor" "float roughness" 0.2
Translate -0.9 0.6 0
Shape "sphere" "float radius" 0.6
AttributeEnd
AttributeBegin
Material "dielectric" "float eta" 1.5
Translate 0.9 0.6 0
Shape "sphere" "float radius" 0.6
AttributeEnd
AttributeBegin
Material "coateddiffuse" "rgb reflectance" [0.1 0.3 0.7] "float roughness" 0.3
Translate 0 0.5 -1.1
Shape "sphere" "float radius" 0.4
AttributeEnd
'''


def medium(kind):
    return '''MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [0.05 0.3 0.9] "rgb sigma_s" [1.2 0.7 0.3] "float g" 0.3
AttributeBegin
Material "interface"
MediumInterface "fog" ""
Translate 0 1.2 0
Shape "sphere" "float radius" 1.1
AttributeEnd
''' if kind == 'fog' else '''AttributeBegin
Translate -1.2 0.1 -1
Scale 2.4 2.2 2
MakeNamedMedium "grid" "string type" "rgbgrid" "integer nx" 2 "integer ny" 2 "integer nz" 2
  "rgb sigma_a" [%s] "rgb sigma_s" [%s] "float scale" 1.5
Material "interface"
MediumInterface "grid" ""
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 1 1 0 0 1 0  0 0 1 1 0 1 1 1 1 0 1 1]
  "integer indices" [0 2 1 0 3 2  4 5 6 4 6 7  0 1 5 0 5 4  3 7 6 3 6 2  0 4 7 0 7 3  1 2 6 1 6 5]
AttributeEnd
''' % (' '.join(['0.1 0.6 1.2', '0.5 0.1 0.1'] * 4), ' '.join(['1.5 0.8 0.2', '0.2 0.9 1.4'] * 4))


# Light linking: the conductor and the ground are in collection 0 only, the
# coated ball in 1 only; the sphere lights 0, the quad 1.
LINKED = GROUND.replace('"integer indices"', '"integer punkraylinks" [0] "integer indices"') + \
    '''AttributeBegin
Material "diffuse" "rgb reflectance" [0.7 0.7 0.7]
Translate -0.9 0.6 0
Shape "sphere" "float radius" 0.6 "integer punkraylinks" [0]
AttributeEnd
AttributeBegin
Material "diffuse" "rgb reflectance" [0.7 0.7 0.7]
Translate 0.9 0.6 0
Shape "sphere" "float radius" 0.6 "integer punkraylinks" [1]
AttributeEnd
'''


def link(light, bit):
    return light.replace('AreaLightSource "diffuse"',
                         'AreaLightSource "diffuse" "integer punkraylightlink" %d' % bit)


DISPERSE = GROUND + '''AttributeBegin
Material "dielectric" "spectrum eta" "glass-F11"
Translate 0 0.9 0
Shape "sphere" "float radius" 0.8
AttributeEnd
'''
WALK = GROUND + '''MakeNamedMedium "skin" "string type" "homogeneous" "rgb sigma_a" [0.3 1 3] "rgb sigma_s" [20 18 12] "bool punkraysss" true
AttributeBegin
Material "punkraylayered" "rgb reflectance" [0.8 0.5 0.3] "float subsurface" 0.8 "float roughness" 0.3
MediumInterface "skin" ""
Translate 0 0.9 0
Shape "sphere" "float radius" 0.8
AttributeEnd
AttributeBegin
Material "punkraylayered" "rgb reflectance" [0.2 0.4 0.2] "rgb transmittance" [0.8 0.5 0.3]
Shape "trianglemesh" "point3 P" [-1.6 0 -1.2 -0.4 0 -1.6 -0.4 1.2 -1.6 -1.6 1.2 -1.2] "integer indices" [0 1 2 0 2 3]
AttributeEnd
'''

SCENES = {
    'sphere': (SPHERE, OBJECTS), 'quad': (QUAD, OBJECTS), 'dome': (DOME, OBJECTS),
    'rig': (DOME + SPHERE + QUAD, OBJECTS),
    'fog': (DOME + SPHERE + QUAD, GROUND + medium('fog')),
    'grid': (DOME + SPHERE + QUAD, GROUND + medium('grid')),
    'overlap': (DOME + SPHERE + QUAD, GROUND + medium('fog') + medium('grid')),  # CLOSUREPLAN V1
    'link': (link(SPHERE, 0) + link(QUAD, 1), LINKED),
    'disperse': (DOME + SPHERE, DISPERSE),
    'walk': (DOME + SPHERE + QUAD, WALK),
}
for name, (lights, world) in SCENES.items():
    with open('%s/%s.pbrt' % (out, name), 'w') as f:
        f.write(HEAD % (spp, 1, name, 8, '') + lights + world)
    rec = '\n  "bool punkrayrecordpaths" true "string punkrayrecordfile" "%s.prpaths"' % name
    if name == 'link':  # (the other caches don't name their lights)
        rec += (' "string punkrayrecordlights" ["/rig/key \\"a\\"" "/rig/rect" "/rig/dome"]'
                ' "integer punkrayrecordlightlinks" [0 1 -1]')
    with open('%s/%s_rec.pbrt' % (out, name), 'w') as f:
        f.write(HEAD % (spp, 2, name + '_rec', 8, rec) + (lights if name in ('rig', 'fog') else '')
                + world)
