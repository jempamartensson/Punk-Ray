# python3 tests/usdlux_karma/make_scenes.py <outdir>
# UsdLux spot (ShapingAPI) and distant lights over a grey floor, seen from
# above, for Punk Ray vs Karma (PERFPLAN P7, UsdLux conformance check):
#   spot_hard     sphere light r 0.05 at 3 m, cone 30 deg
#   spot_soft     cone 30 deg, softness 0.5
#   spot_focus    focus 4 (cone unauthored: ShapingAPI's fallback 90)
#   spot_tint     focus 4, focusTint (0.1, 0.3, 1)
#   distant_0/10/200   distant light, angle 0 / 10 / 200 deg, normalize on,
#                 30 deg off vertical
import os, sys

out = os.path.abspath(sys.argv[1])
os.makedirs(out, exist_ok=True)

HEAD = '''#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)
def Xform "World"
{
    def Camera "cam"
    {
        float focalLength = 18
        float horizontalAperture = 24
        float verticalAperture = 24
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 8, 0)
        float xformOp:rotateX = -90
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"]
    }
    def Mesh "floor" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-10, 0, 10), (10, 0, 10), (10, 0, -10), (-10, 0, -10)]
        normal3f[] normals = [(0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0)] (interpolation = "vertex")
        float3[] extent = [(-10, 0, -10), (10, 0, 10)]
        rel material:binding = </World/grey>
    }
    def Material "grey"
    {
        token outputs:surface.connect = </World/grey/s.outputs:surface>
        def Shader "s"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            float inputs:roughness = 1
            float inputs:specular = 0
            int inputs:useSpecularWorkflow = 1
            color3f inputs:specularColor = (0, 0, 0)
            token outputs:surface
        }
    }
'''


def spot(shaping):
    return '''    def SphereLight "light" (prepend apiSchemas = ["ShapingAPI"])
    {
        float inputs:radius = 0.05
        float inputs:intensity = 2000
        bool inputs:normalize = 0
%s        double3 xformOp:translate = (0, 3, 0)
        float xformOp:rotateX = -90
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX"]
    }
}
''' % ''.join('        %s\n' % s for s in shaping)


def distant(angle):
    return '''    def DistantLight "light"
    {
        float inputs:angle = %g
        float inputs:intensity = 1
        bool inputs:normalize = 1
        float xformOp:rotateX = -60
        uniform token[] xformOpOrder = ["xformOp:rotateX"]
    }
}
''' % angle


scenes = {
    'spot_hard': spot(['float inputs:shaping:cone:angle = 30']),
    'spot_soft': spot(['float inputs:shaping:cone:angle = 30',
                       'float inputs:shaping:cone:softness = 0.5']),
    'spot_focus': spot(['float inputs:shaping:focus = 4']),
    'spot_tint': spot(['float inputs:shaping:focus = 4',
                       'color3f inputs:shaping:focusTint = (0.1, 0.3, 1)']),
    'distant_0': distant(0),
    'distant_10': distant(10),
    'distant_200': distant(200),
}
for n, body in scenes.items():
    open(os.path.join(out, n + '.usda'), 'w').write(HEAD + body)
