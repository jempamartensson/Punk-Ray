# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Blur from velocities, through husk, at 24, 30 and 60 frames a second: a mesh and a point instancer.

  hython tests/diagnostics/velocity_fps.py DIR

60 units a second, shutter half a frame: the blur is 30 / fps units long. Exit 0 on pass."""
import os, subprocess, sys
import OpenImageIO as oiio
D = os.path.abspath(sys.argv[1]); os.makedirs(D, exist_ok=True); wrong = 0
QUAD = '''int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    uniform token subdivisionScheme = "none"
    point3f[] points'''
P = '[(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]'
for fps in (24, 30, 60):
    f = f'{D}/vel{fps}'
    open(f + '.usda', 'w').write(f'''#usda 1.0
( timeCodesPerSecond = {fps}
  framesPerSecond = {fps} )
def RenderSettings "rs" {{
    rel camera = </cam>
    int2 resolution = (240, 200)
    int pbrt:pixelSamples = 256
    bool pbrt:denoise = 0
}}
def Camera "cam" {{
    token projection = "orthographic"
    float horizontalAperture = 60
    float verticalAperture = 50
    float2 clippingRange = (1, 100)
    double shutter:open = -0.25
    double shutter:close = 0.25
    double3 xformOp:translate = (0, 0, 20)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
def DomeLight "sky" {{
    float inputs:intensity = 1
}}
def Mesh "mesh" {{
    {QUAD}.timeSamples = {{ 1: [(-1, .2, 0), (1, .2, 0), (1, 2.2, 0), (-1, 2.2, 0)] }}
    vector3f[] velocities.timeSamples = {{ 1: [(60, 0, 0), (60, 0, 0), (60, 0, 0), (60, 0, 0)] }}
}}
def PointInstancer "inst" {{
    rel prototypes = </inst/q>
    int[] protoIndices = [0]
    point3f[] positions.timeSamples = {{ 1: [(0, -1.2, 0)] }}
    vector3f[] velocities.timeSamples = {{ 1: [(60, 0, 0)] }}
    def Mesh "q" {{
    {QUAD} = {P}
    }}
}}
''')
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '-f', '1', '--headlight', 'none', '-o', f + '.exr', f + '.usda'], capture_output=True, text=True)
    if not os.path.exists(f + '.exr'): print('no picture', (r.stdout + r.stderr)[-800:]); sys.exit(1)
    im = oiio.ImageBuf(f + '.exr').get_pixels(oiio.FLOAT)[..., :3].mean(2).astype(float)
    for name, rows in (('mesh', im[30:80]), ('instancer', im[125:170])):
        c = rows.mean(0); c = (c[0] - c) / (c[0] - c[118:122].mean())  # coverage: two ramps as long as the blur
        got = 3 * (c * (1 - c)).sum() / 40; right = 30 / fps; bad = abs(got - right) > .04; wrong += bad
        print(f'{"WRONG" if bad else "ok"} {fps} fps, {name}: blurs over {got:.3f} units, right {right:.3f}')
print('PASS' if not wrong else f'{wrong} WRONG'); sys.exit(bool(wrong))
