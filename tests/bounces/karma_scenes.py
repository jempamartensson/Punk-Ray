# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Stages for karma.sh: the same limits (PERFPLAN P13) for Karma and Punk Ray.

  karma_scenes.py <output dir> <samples per pixel>"""
import math
import os
import sys

out, spp = sys.argv[1], int(sys.argv[2])
MESH = '''def Mesh "%s" (prepend apiSchemas=["MaterialBindingAPI"]){
rel material:binding=</W/m>
uniform token subdivisionScheme="none"
bool doubleSided=%d
int[] faceVertexCounts=%s
int[] faceVertexIndices=%s
point3f[] points=%s
%s
}
'''


def sphere(extra='', n=48, m=96, r=2.0):
    p = [(round(r * math.sin(math.pi * i / n) * math.cos(2 * math.pi * j / m), 5),
          round(r * math.cos(math.pi * i / n), 5),
          round(r * math.sin(math.pi * i / n) * math.sin(2 * math.pi * j / m), 5))
         for i in range(n + 1) for j in range(m)]
    f = [k for i in range(n) for j in range(m)
         for k in (i * m + j, i * m + (j + 1) % m, (i + 1) * m + (j + 1) % m, (i + 1) * m + j)]
    return MESH % ('s', 1, [4] * (n * m), f, p, extra)


def slab(name, z0, z1, h=3):
    p = [(x, y, z) for z in (z0, z1) for y in (-h, h) for x in (-h, h)]
    f = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]
    return MESH % (name, 0, [4] * 6, f, p, '')


DIFFUSE = 'float inputs:base = 1\ncolor3f inputs:base_color = (0.5,0.5,0.5)\nfloat inputs:specular = 0'
METAL = ('float inputs:base = 1\ncolor3f inputs:base_color = (0.5,0.5,0.5)\nfloat inputs:metalness = 1\n'
         'float inputs:specular_roughness = 0.5')
SKIN = ('float inputs:base = 0\nfloat inputs:specular = 0\nfloat inputs:subsurface = 1\n'
        'color3f inputs:subsurface_color = (0.8,0.8,0.8)\ncolor3f inputs:subsurface_radius = (1,1,1)\n'
        'float inputs:subsurface_scale = 0.05')
SETTINGS = '''int karma:global:samplesperpixel=%d
int karma:global:pathtracedsamples=%d
token karma:global:convergence_mode="Path Traced"
string karma:global:engine="cpu"
int pbrt:pixelSamples=%d
''' % (spp, spp, spp)


def stage(name, material, geometry, limits=None, use=True, more=''):
    """limits: Karma's, by property; None leaves them all unset."""
    text = SETTINGS + more + ('bool pbrt:useKarmaLimits=1\n' if use else '')
    text += ''.join('float karma:object:%slimit=%g\n' % kv for kv in (limits or {}).items())
    with open(os.path.join(out, name + '.usda'), 'w') as f:
        f.write('''#usda 1.0
(
upAxis="Y"
)
def Xform "W"{
%s
def SphereLight "l"{
float inputs:radius=0.05
float inputs:intensity=400
}
def Material "m"{
token outputs:mtlx:surface.connect=</W/m/s.outputs:out>
def Shader "s"{
uniform token info:id="ND_standard_surface_surfaceshader"
%s
token outputs:out
}
}
def Camera "c"{
float horizontalAperture=10
float verticalAperture=10
float focalLength=20
float2 clippingRange=(0.01,100)
double3 xformOp:translate=(0,0,1)
uniform token[] xformOpOrder=["xformOp:translate"]
}
}
def Scope "Render"{
def RenderSettings "r"{
rel camera=</W/c>
int2 resolution=(32,32)
rel products=</Render/p>
%s}
def RenderProduct "p"{
rel orderedVars=[</Render/C>]
token productName="%s.exr"
}
def RenderVar "C"{
token dataType="color3f"
string sourceName="C.*[LO]"
string driver:parameters:aov:name="C"
token driver:parameters:aov:format="color3f"
token sourceType="lpe"
}
}
''' % (geometry, material, text, name))


for d in (0, 1, 1.5, 2):
    stage('diffuse_%g' % d, DIFFUSE, sphere(), dict(diffuse=d))
for r in (0, 2):
    stage('metal_%d' % r, METAL, sphere(), dict(reflect=r))
for s in (0, 1, 3):
    stage('sss_%d' % s, SKIN, slab('a', -3, -2) + slab('b', 2, 3), dict(sss=s))
stage('default', DIFFUSE, sphere())  # Karma's own defaults
# Punk Ray's settings and messages (karma.sh looks in the logs)
ONE = dict(diffuse=1)
stage('off', DIFFUSE, sphere(), ONE, use=False)
stage('own', DIFFUSE, sphere(), ONE, more='float pbrt:maxDiffuse=0\n')
stage('object', DIFFUSE, sphere('float primvars:karma:object:diffuselimit=3'), ONE)
stage('same', DIFFUSE, sphere('float primvars:karma:object:diffuselimit=1'), ONE)
stage('own_object', DIFFUSE, sphere('float primvars:pbrt:maxDiffuse=2'), ONE, use=False)
stage('own_both', DIFFUSE, sphere('float primvars:pbrt:maxDiffuse=2\n'
                                  'float primvars:karma:object:diffuselimit=0'), ONE)
stage('off_object', DIFFUSE, sphere('float primvars:karma:object:diffuselimit=0'), ONE, use=False)
stage('color', DIFFUSE, sphere(), ONE, more='color3f karma:object:limitcolor=(0.3,0.3,0.3)\n')
