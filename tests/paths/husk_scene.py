# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Stages for husk.sh: ref.usda (the normal render), rec-<mode>.usda (the
recordings) and odd.usda. Frame 2 moves the camera and a light, frame 3 an
object too. Light linking: the sphere light doesn't light the cube, the rect
light not the ball."""
import sys

out, spp = sys.argv[1], int(sys.argv[2])

SCENE = '''#usda 1.0
(
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 3
)
def "World"
{
    def Mesh "ground" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/grey>
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 3, 2, 1]
        point3f[] points = [(-6, 0, -6), (6, 0, -6), (6, 0, 6), (-6, 0, 6)]
    }
    def Sphere "ball" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/blue>
        double radius = 0.6
        double3 xformOp:translate.timeSamples = { 2: (-0.9, 0.6, 0), 3: (-1.4, 0.6, 0.5) }
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def Cube "cube" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/grey>
        double size = 1
        double3 xformOp:translate = (0.9, 0.5, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def Material "grey"
    {
        token outputs:surface.connect = </World/grey/s.outputs:surface>
        def Shader "s"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.6, 0.5, 0.4)
            float inputs:roughness = 0.6
            token outputs:surface
        }
    }
    def Material "blue"
    {
        token outputs:surface.connect = </World/blue/s.outputs:surface>
        def Shader "s"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.1, 0.3, 0.7)
            float inputs:roughness = 0.3
            token outputs:surface
        }
    }
    def SphereLight "sphere" (prepend apiSchemas = ["CollectionAPI:lightLink"])
    {
        float inputs:radius = 0.5
        float inputs:intensity.timeSamples = { 1: 12, 2: 18 }
        double3 xformOp:translate.timeSamples = { 1: (-1.2, 2.4, -0.5), 2: (-0.4, 2.6, 0.5) }
        uniform token[] xformOpOrder = ["xformOp:translate"]
        uniform bool collection:lightLink:includeRoot = 1
        rel collection:lightLink:excludes = </World/cube>
    }
    def RectLight "rect" (prepend apiSchemas = ["CollectionAPI:lightLink"])
    {
        uniform bool collection:lightLink:includeRoot = 1
        rel collection:lightLink:excludes = </World/ball>
        float inputs:width = 1.6
        float inputs:height = 2
        float inputs:intensity = 6
        double3 xformOp:translate = (1.4, 2.8, 0)
        float xformOp:rotateX = -90
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"]
    }
    def DomeLight "dome"
    {
        float inputs:intensity = 0.4
    }
    def Camera "cam"
    {
        float exposure = 0.5
        float xformOp:rotateX = -8
        double3 xformOp:translate.timeSamples = { 1: (0, 1.8, 7), 2: (0.8, 1.8, 6.5) }
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"]
    }
}
def Scope "Render"
{
    def RenderSettings "r"
    {
        rel camera = </World/cam>
        int2 resolution = (64, 48)
        rel products = </Render/p>
        int pbrt:pixelSamples = %d
        int pbrt:maxDepth = 5
%s    }
    def RenderProduct "p"
    {
        rel orderedVars = [</Render/C>, </Render/z>]
        token productName.timeSamples = { %s }
    }
    def RenderVar "C"
    {
        token dataType = "color3f"
        string sourceName = "C.*"
        token sourceType = "lpe"
        string driver:parameters:aov:name = "C"
    }
    def RenderVar "z"
    {
        token dataType = "float"
        string sourceName = "depth"
        string driver:parameters:aov:name = "z"
    }
}
'''


def write(name, samples=spp, **settings):
    text = ''.join('        string pbrt:%s = "%s"\n' % kv for kv in settings.items())
    with open('%s/%s.usda' % (out, name), 'w') as f:
        f.write(SCENE % (samples, text, ', '.join(
            '%d: "%s/%s.%04d.exr"' % (i, out, name, i) for i in (1, 2, 3))))


write('ref', exportPath=out + '/ref.pbrt')
for mode, settings in {'cpu': {}, 'cpu-wf': {'integratorMode': 'wavefront'},
                       'gpu': {'device': 'gpu'}}.items():
    write('rec-' + mode, recordPaths='%s/rec-%s.$F4.prpaths' % (out, mode), **settings)
write('odd', 4, recordPaths='sub/odd.prpaths', checkpoint=out + '/odd.$F4.prc', integrator='path')
write('bad', 4, recordPaths=out + '/blocked/bad.$F4.prpaths')  # (blocked is a file)
