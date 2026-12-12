#!/usr/bin/env python3
"""USD scenes for tests/particles/run_usd.sh: emissive Points through the
delegate against the same emitters as sphere meshes.

  python3 make_usd.py <out dir>

Cases: glow (MaterialX emission_color from a color primvar), heat (ND_blackbody
from a float primvar temperature), streak (glow with velocities, camera shutter
0..1), inst (glow inside a PointInstancer, rotated and scaled).
"""
import math, os, sys
import numpy as np
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
rng = np.random.default_rng(11)
N = 40
P = np.c_[rng.uniform(-1.5, 1.5, N), rng.uniform(0.15, 1.4, N), rng.uniform(-1.5, 1.5, N)]
R = rng.uniform(0.01, 0.04, N)
C = rng.uniform(0.1, 1.0, (N, 3)) * rng.uniform(5, 60, (N, 1))
T = rng.uniform(1200, 9000, N)
V = rng.uniform(-12, 12, (N, 3))  # per second, 24 fps: up to half a unit a frame

nu, nv = 32, 16
uu, vv = np.meshgrid(np.arange(nu) * 2 * np.pi / nu, np.linspace(0, np.pi, nv + 1))
S = np.c_[(np.sin(vv) * np.cos(uu)).ravel(), np.cos(vv).ravel(), (np.sin(vv) * np.sin(uu)).ravel()]
idx = []
for j in range(nv):
    for i in range(nu):
        a, b = j * nu + i, j * nu + (i + 1) % nu
        c, d = a + nu, b + nu
        if j > 0: idx += [a, b, c]
        if j < nv - 1: idx += [b, d, c]
tri = S[np.array(idx).reshape(-1, 3)]
S = S * math.sqrt(4 * math.pi / (np.linalg.norm(np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0]), axis=1).sum() / 2))

def v3(a):
    return '[' + ', '.join('(%.9g, %.9g, %.9g)' % tuple(x) for x in np.asarray(a).reshape(-1, 3)) + ']'
def f1(a):
    return '[' + ', '.join('%.9g' % x for x in np.ravel(a)) + ']'

def material(heat):
    if heat:
        nodes = '''
        def Shader "t" { uniform token info:id = "ND_geompropvalue_float"
            string inputs:geomprop = "temperature"
            float outputs:out }
        def Shader "c" { uniform token info:id = "ND_blackbody"
            float inputs:temperature.connect = </World/mtl/t.outputs:out>
            color3f outputs:out }'''
    else:
        nodes = '''
        def Shader "c" { uniform token info:id = "ND_geompropvalue_color3"
            string inputs:geomprop = "glow"
            color3f outputs:out }'''
    return '''    def Material "mtl"
    {
        token outputs:mtlx:surface.connect = </World/mtl/s.outputs:out>
        def Shader "s"
        {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            float inputs:base = 0
            float inputs:specular = 0
            float inputs:emission = %g
            color3f inputs:emission_color.connect = </World/mtl/c.outputs:out>
            token outputs:out
        }%s
    }
''' % (20 if heat else 1, nodes.replace('{ uniform', '\n        {\n            uniform').replace(' }', '\n        }'))

BIND = '(prepend apiSchemas = ["MaterialBindingAPI"])'

def points(name, heat, vel, p=P, xf=''):
    s = '''    def Points "%s" %s
    {
        rel material:binding = </World/mtl>
        point3f[] points = %s
        float[] widths = %s (interpolation = "vertex")
''' % (name, BIND, v3(p), f1(2 * R))
    s += ('        float[] primvars:temperature = %s (interpolation = "vertex")\n' % f1(T) if heat else
          '        color3f[] primvars:glow = %s (interpolation = "vertex")\n' % v3(C))
    if vel:
        s = s.replace('points = %s' % v3(p), 'points.timeSamples = { 1: %s }' % v3(p))
        s += '        vector3f[] velocities.timeSamples = { 1: %s }\n' % v3(V)
    return s + xf + '    }\n'

def meshes(heat, vel, M=np.eye(3), t=np.zeros(3), tag='m'):
    s = ''
    for i in range(N):
        q = (P[i] + R[i] * S) @ M.T + t
        s += '''    def Mesh "%s%d" %s
    {
        rel material:binding = </World/mtl>
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [%s]
        int[] faceVertexIndices = [%s]
''' % (tag, i, BIND, ', '.join(['3'] * (len(idx) // 3)), ', '.join(map(str, idx)))
        s += ('        point3f[] points.timeSamples = { 1: %s }\n        vector3f[] velocities.timeSamples = { 1: %s }\n'
              % (v3(q), v3(np.tile(V[i], (len(q), 1)))) if vel else '        point3f[] points = %s\n' % v3(q))
        s += ('        float primvars:temperature = %.9g\n' % T[i] if heat else
              '        color3f primvars:glow = (%.9g, %.9g, %.9g)\n' % tuple(C[i])) + '    }\n'
    return s

def scene(name, body, heat=False, vel=False):
    with open(os.path.join(out, name + '.usda'), 'w') as f:
        f.write('''#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 1
    timeCodesPerSecond = 24
    metersPerUnit = 1
    upAxis = "Y"
)
def Xform "World"
{
    def Camera "cam"
    {
        float focalLength = 24
        float horizontalAperture = 24
        float verticalAperture = 18
        float2 clippingRange = (0.01, 100)
        double shutter:open = 0
        double shutter:close = %d
        matrix4d xformOp:transform = ((1, 0, 0, 0), (0, 0.95105652, -0.30901699, 0), (0, 0.30901699, 0.95105652, 0), (0, 2.1, 5, 1))
        uniform token[] xformOpOrder = ["xformOp:transform"]
    }
    def DistantLight "dim"  # (without any light the delegate adds a white sky)
    {
        float inputs:intensity = 0.001
        float inputs:angle = 1
    }
    def Mesh "floor"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 3, 2, 1]
        point3f[] points = [(-6, 0, -6), (6, 0, -6), (6, 0, 6), (-6, 0, 6)]
        color3f[] primvars:displayColor = [(0.5, 0.5, 0.5)]
        uniform token subdivisionScheme = "none"
    }
''' % (1 if vel else 0))
        f.write(material(heat) + body + '}\n')

scene('glow_points', points('pts', False, False))
scene('glow_mesh', meshes(False, False))
scene('heat_points', points('pts', True, False), heat=True)
scene('heat_mesh', meshes(True, False), heat=True)
scene('streak_points', points('pts', False, True), vel=True)
scene('streak_mesh', meshes(False, True), vel=True)
h = math.sqrt(0.5)
inst = points('pts', False, False).replace('\n    ', '\n        ')
scene('inst_points', '''    def PointInstancer "pi"
    {
        rel prototypes = [</World/pi/pts>]
        int[] protoIndices = [0, 0]
        point3f[] positions = [(-0.8, 0.1, 0), (1, 0.2, -0.5)]
        quath[] orientations = [(1, 0, 0, 0), (%g, 0, %g, 0)]
        float3[] scales = [(0.6, 0.6, 0.6), (0.4, 0.4, 0.4)]
    %s
    }
''' % (h, h, inst))
ry = np.array([[0, 0, 1], [0, 1, 0], [-1, 0, 0]], float)
scene('inst_mesh', meshes(False, False, 0.6 * np.eye(3), np.array([-0.8, 0.1, 0]), 'a')
      + meshes(False, False, 0.4 * ry, np.array([1, 0.2, -0.5]), 'b'))
