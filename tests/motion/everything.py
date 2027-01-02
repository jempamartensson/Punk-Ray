# Copyright 2027 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Everything that can move, through husk and the plugin's normal route: the blurred picture against the
average of still ones, for each kind of motion in a square of its own.

  hython tests/motion/everything.py DIR [--mode cpu|cpu-wf|gpu] [--sets things,lamps,cameras] [--shutter=-.25,.25]

KNOWN: what Punk Ray doesn't blur yet (docs/manual/geometry.md); shown, but not a failure.

The still pictures come from a stage of their own, with the true state of everything written out at each
step and the shutter closed: no velocities, no interpolation, no blur code. Exit 0 on pass."""
import argparse, math, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
ap.add_argument('--sets', default='things,lamps,cameras'); ap.add_argument('--shutter', default='-.25,.25'); ap.add_argument('--only', default='', help='regex'); ap.add_argument('--steps', type=int, default=32); ap.add_argument('--samples', type=float, default=1, help='times the usual')
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
T0, T1 = map(float, a.shutter.split(',')); FPS = 30; N = a.steps
env = dict(os.environ, PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu', PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
MID = [T0 + (k + .5) / N * (T1 - T0) for k in range(N)] + [0.]  # the still pictures' times, and the frame itself

def text(v):
    if isinstance(v, (list, tuple)): return ('[%s]' if isinstance(v, list) else '(%s)') % ', '.join(map(text, v))
    return f'{v:.9g}' if isinstance(v, (int, float)) else str(v)
class Stage:
    """Writes attributes that move: as an artist would (frames 0, 1, 2), or the true state of each still picture."""
    def __init__(self, still): self.still = still
    def move(self, attr, fn, fine=1):
        t = {k + 1: MID[k] for k in range(N + 1)} if self.still else {1 + k / fine: k / fine for k in range(-fine, fine + 1)}
        return f'{attr}.timeSamples = {{ ' + ', '.join(f'{k:.9g}: {text(fn(x))}' for k, x in t.items()) + ' }\n'
    def fly(self, attr, fn, vel, more='', name='velocities'):
        """A value at the frame and its velocity (per second)."""
        if self.still: return self.move(attr, fn)
        return f'{attr}.timeSamples = {{ 1: {text(fn(0))} }}\nvector3f[] {name}.timeSamples = {{ 1: {text(vel)} }}\n' + more
rot = lambda d: (math.cos(math.radians(d) / 2), 0, 0, math.sin(math.radians(d) / 2))
BLACK = 'color3f[] primvars:displayColor = [(0, 0, 0)]\n'
TRI = [(-.3, -.3, 0), (.3, -.3, 0), (-.3, .4, 0)]
def mesh(points, more='', name='m', counts=(3,), scheme='none', color=BLACK):
    idx = list(range(sum(counts)))
    return f'def Mesh "{name}" {{\n{points}int[] faceVertexCounts = {text(list(counts))}\nint[] faceVertexIndices = {text(idx)}\nuniform token subdivisionScheme = "{scheme}"\n{color}{more}}}\n'
tri = lambda more='', name='m': mesh(f'point3f[] points = {text(TRI)}\n', more, name)
def op(*ops): return ''.join(o + ('' if o.endswith('\n') else '\n') for o, _ in ops) + 'uniform token[] xformOpOrder = [%s]\n' % ', '.join(f'"xformOp:{n}"' for _, n in ops)
slide = lambda s, v=(1, 0, 0): (s.move('double3 xformOp:translate', lambda t: tuple(c * t for c in v)), 'translate')
spin = lambda s, d=60, fine=1, axis='Z': (s.move(f'double xformOp:rotate{axis}', lambda t: d * t, fine), f'rotate{axis}')
grow = lambda s, v=.8: (s.move('float3 xformOp:scale', lambda t: (1 + v * t,) * 3), 'scale')
ARC = 'int primvars:pbrt:xformSamples = 8\n'  # (two samples make straight streaks: the manual says so)
still = lambda x, y=0, z=0: (f'double3 xformOp:translate = ({x}, {y}, {z})', 'translate')
xf = lambda name, ops, inside: f'def Xform "{name}" {{\n{ops}{inside}}}\n'
def points_at(f): return lambda t: [f(p, t) for p in TRI]
bend = points_at(lambda p, t: (p[0] + (1.2 * t if p[1] > 0 else -.6 * t), p[1], 0))
line = [(-.5, -.3, 0), (-.2, .3, 0), (.2, -.3, 0), (.5, .3, 0)]
wave = lambda t: [(x, y + (k - 1) * .8 * t, 0) for k, (x, y, _) in enumerate(line)]
def curves(points, more='', type='cubic'): return f'def BasisCurves "c" {{\n{points}int[] curveVertexCounts = [4]\nfloat[] widths = [.12] ( interpolation = "constant" )\nuniform token type = "{type}"\nuniform token basis = "bspline"\n{BLACK}{more}}}\n'
dots = [(-.3, -.3, 0), (.3, -.2, 0), (0, .35, 0)]; dotv = [(1, 0, 0), (0, 1, 0), (-.8, -.5, 0)]
fly = lambda p, v: lambda t: [tuple(c + w * t for c, w in zip(q, u)) for q, u in zip(p, v)]
sec = lambda v, f=FPS: [tuple(c * f for c in u) for u in v]
def cloud(points, more=''): return f'def Points "p" {{\n{points}float[] widths = [.2, .3, .25] ( interpolation = "vertex" )\n{BLACK}{more}}}\n'
def inst(body, more='', proto=None, name='i', n=3): return f'def PointInstancer "{name}" {{\nrel prototypes = <%AT%/{name}/q>\nint[] protoIndices = {[0] * n}\n{body}{more}' + (proto or xf('q', op(('float3 xformOp:scale = (.4, .4, .4)', 'scale')), tri())) + '}\n'
big = xf('q', op(('float3 xformOp:scale = (.9, .9, .9)', 'scale')), tri(ARC))
def topology(s):
    # As a simulation: another number of points each frame, so only velocities can blur it.
    if s.still: return mesh(s.move('point3f[] points', points_at(lambda p, t: (p[0] + t, p[1], 0))))
    extra = [(.3, -.3, 0), (.3, .1, 0), (-.3, .4, 0)]
    P = {0: [(p[0] - 1, p[1], 0) for p in TRI], 1: TRI, 2: [(p[0] + 1, p[1], 0) for p in TRI + extra]}
    at = lambda f: '{ ' + ', '.join(f'{k}: {text(f(v))}' for k, v in P.items()) + ' }'
    return ('def Mesh "m" {\n' f'point3f[] points.timeSamples = {at(lambda v: v)}\nvector3f[] velocities.timeSamples = {at(lambda v: [(FPS, 0, 0)] * len(v))}\n'
            f'int[] faceVertexCounts.timeSamples = {at(lambda v: [3] * (len(v) // 3))}\nint[] faceVertexIndices.timeSamples = {at(lambda v: list(range(len(v))))}\nuniform token subdivisionScheme = "none"\n{BLACK}}}\n')
grav = (0, -4 * FPS * FPS, 0)  # 4 units a frame, per frame
things = {
    'mesh_moves': lambda s: tri(op(slide(s))), 'mesh_spins': lambda s: tri(op(spin(s))), 'mesh_grows': lambda s: tri(op(grow(s))),
    'mesh_mirrored': lambda s: tri(op(slide(s, (.5, .5, 0)), spin(s), ('float3 xformOp:scale = (-1, 1, 1)', 'scale'))),
    'parent_spins': lambda s: xf('x', op(spin(s)), tri(op(still(.5)) + ARC)), 'parent_and_child': lambda s: xf('x', op(slide(s, (0, 1, 0))), tri(op(slide(s)))),
    'half_turn_8_samples': lambda s: tri(op(spin(s, 360, 16)) + 'int primvars:pbrt:xformSamples = 8\n'),
    'mesh_bends': lambda s: mesh(s.move('point3f[] points', bend)), 'subdivision_bends': lambda s: mesh(s.move('point3f[] points', bend), scheme='catmullClark'),
    'bends_and_moves': lambda s: mesh(s.move('point3f[] points', bend), op(slide(s, (0, .8, 0)))),
    'mesh_velocities': lambda s: mesh(s.fly('point3f[] points', fly(TRI, dotv), sec(dotv))),
    'velocities_and_acceleration': lambda s: mesh(s.fly('point3f[] points', lambda t: [(x + t, y - 2 * t * t, 0) for x, y, _ in TRI], sec([(1, 0, 0)] * 3), f'vector3f[] accelerations.timeSamples = {{ 1: {text([grav] * 3)} }}\n'),
        'int primvars:pbrt:geoSamples = 8\nint motion:nonlinearSampleCount = 9\n').replace('"m" {', '"m" ( prepend apiSchemas = ["MotionAPI"] ) {'),
    'points_change_in_number': topology,
    'points_accelerate': lambda s: cloud(s.fly('point3f[] points', lambda t: [(x + t, y - 2 * t * t, 0) for x, y, _ in dots], sec([(1, 0, 0)] * 3), f'vector3f[] accelerations.timeSamples = {{ 1: {text([grav] * 3)} }}\n'), 'int primvars:pbrt:geoSamples = 8\n'),
    'instances_accelerate': lambda s: inst(s.fly('point3f[] positions', lambda t: [(x + t, y - 2 * t * t, 0) for x, y, _ in dots], sec([(1, 0, 0)] * 3), f'vector3f[] accelerations.timeSamples = {{ 1: {text([grav] * 3)} }}\n'), proto=xf('q', op(('float3 xformOp:scale = (.4, .4, .4)', 'scale')), tri(ARC))),
    'sphere_moves': lambda s: f'def Sphere "b" {{\ndouble radius = .35\n{op(slide(s))}{BLACK}}}\n',
    'squashed_sphere_spins': lambda s: f'def Sphere "b" {{\ndouble radius = .5\n{op(spin(s), ("float3 xformOp:scale = (1, .3, 1)", "scale"))}{BLACK}}}\n',
    'cube_spins': lambda s: f'def Cube "b" {{\ndouble size = .6\n{op(spin(s))}{BLACK}}}\n',
    'curves_move': lambda s: curves(f'point3f[] points = {text(line)}\n', op(slide(s, (0, 1, 0)))), 'curves_bend': lambda s: curves(s.move('point3f[] points', wave)),
    'curves_velocities': lambda s: curves(s.fly('point3f[] points', wave, sec([(0, (k - 1) * .8, 0) for k in range(4)]))),
    'points_move': lambda s: cloud(f'point3f[] points = {text(dots)}\n', op(spin(s)) + ARC), 'points_samples': lambda s: cloud(s.move('point3f[] points', fly(dots, dotv))),
    'points_colours': lambda s: cloud(s.fly('point3f[] points', fly(dots, dotv), sec(dotv))).replace(BLACK, 'color3f[] primvars:displayColor = [(0, 0, 0), (.3, .3, .3), (.05, .6, .05)] ( interpolation = "vertex" )\n'),
    'points_moving_parent': lambda s: xf('x', op(slide(s, (0, 1, 0))), cloud(s.fly('point3f[] points', fly(dots, dotv), sec(dotv)))),
    'points_velocities': lambda s: cloud(s.fly('point3f[] points', fly(dots, dotv), sec(dotv))),
    'instances_samples': lambda s: inst(s.move('point3f[] positions', fly(dots, dotv))), 'instances_velocities': lambda s: inst(s.fly('point3f[] positions', fly(dots, dotv), sec(dotv))),
    'instances_turn': lambda s: inst(f'point3f[] positions = {text(dots)}\n' + s.fly('quath[] orientations', lambda t: [rot(150 * t)] * 3, [(0, 0, 150 * FPS)] * 3, name='angularVelocities'), proto=big),
    'instances_grow': lambda s: inst(f'point3f[] positions = {text(dots)}\n' + s.move('float3[] scales', lambda t: [(1 + 2 * t,) * 3] * 3), proto=big),
    'instancer_spins': lambda s: inst(f'point3f[] positions = {text(dots)}\n', op(spin(s)), xf('q', op(('float3 xformOp:scale = (.4, .4, .4)', 'scale')), tri(ARC))),
    'prototype_spins': lambda s: inst(f'point3f[] positions = {text(dots)}\n', proto=xf('q', op(spin(s, 150), ('float3 xformOp:scale = (.9, .9, .9)', 'scale')), tri())),
    'nested_instancers': lambda s: inst(s.move('point3f[] positions', fly([(-.4, 0, 0), (.4, 0, 0)], [(0, 1, 0), (0, -1, 0)])), n=2, proto=inst(s.move('point3f[] positions', fly([(-.2, 0, 0), (.2, 0, 0)], [(1, 0, 0), (1, 0, 0)])), n=2, name='q').replace('%AT%', '%AT%/i')),
    'native_instance_moves': lambda s: f'def Xform "n" ( instanceable = true\nreferences = </Proto> ) {{\n{op(slide(s), spin(s))}}}\n',
}
FLOOR = 'def Mesh "floor" {\npoint3f[] points = [(-.95, -.95, 0), (.95, -.95, 0), (.95, .95, 0), (-.95, .95, 0)]\nint[] faceVertexCounts = [4]\nint[] faceVertexIndices = [0, 1, 2, 3]\nuniform token subdivisionScheme = "none"\ncolor3f[] primvars:displayColor = [(.5, .5, .5)]\n}\n'
def lamp(kind, ops, more='', power=1.): return f'def {kind} "l" ( prepend apiSchemas = ["CollectionAPI:lightLink", "ShapingAPI"] ) {{\nfloat inputs:intensity = {power}\nuniform bool collection:lightLink:includeRoot = 0\nrel collection:lightLink:includes = <%AT%/floor>\n{more}{ops}}}\n' + FLOOR
up = still(0, 0, .7)
lamps = {
    'sphere_lamp_moves': lambda s: lamp('SphereLight', op(up, (slide(s, (1.6, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b')), 'float inputs:radius = .05\n', 60),
    'rect_lamp_spins': lambda s: lamp('RectLight', op(still(0, 0, .25), spin(s, 120)), 'float inputs:width = 1.4\nfloat inputs:height = .1\n', 8),
    'rect_lamp_tilts': lambda s: lamp('RectLight', op(up, spin(s, 120, axis='Y')), 'float inputs:width = .3\nfloat inputs:height = .3\n', 15),
    'disk_lamp_moves': lambda s: lamp('DiskLight', op(up, (slide(s, (0, 1.6, 0))[0].replace('translate', 'translate:b'), 'translate:b')), 'float inputs:radius = .15\n', 15),
    'tube_lamp_spins': lambda s: lamp('CylinderLight', op(still(0, 0, .2), spin(s, 120)), 'float inputs:length = 1.2\nfloat inputs:radius = .03\n', 15),
    'spot_sweeps': lambda s: lamp('SphereLight', op(up, spin(s, 100, axis='Y')), 'float inputs:radius = .03\nfloat inputs:shaping:cone:angle = 20\nfloat inputs:shaping:cone:softness = .2\n', 200),
    'point_lamp_moves': lambda s: lamp('SphereLight', op(up, (slide(s, (1.6, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b')), 'bool treatAsPoint = 1\nfloat inputs:radius = .05\n', 60),
    'sun_turns': lambda s: lamp('DistantLight', op(spin(s, 200, axis='Y')), 'float inputs:angle = .5\nbool inputs:normalize = 1\n', 1),
    'lamps_parent_moves': lambda s: xf('x', op(slide(s, (1.6, 0, 0))), lamp('SphereLight', op(up), 'float inputs:radius = .05\n', 60).replace(FLOOR, '')) + FLOOR,
    'lamp_orbits': lambda s: lamp('SphereLight', op(spin(s, 200, 16), still(.6, 0, .5)), 'float inputs:radius = .05\nint pbrt:xformSamples = 8\n', 40),
    'lamp_grows': lambda s: lamp('SphereLight', op(still(0, 0, .6), grow(s, 1.9)), 'float inputs:radius = .15\n', 15),
    'lamp_squashed_spins': lambda s: lamp('DiskLight', op(still(0, 0, .25), spin(s, 150), ('float3 xformOp:scale = (1, .2, 1)', 'scale')), 'float inputs:radius = .5\n', 15),
    'spot_rect_tilts': lambda s: lamp('RectLight', op(up, spin(s, 100, axis='Y')), 'float inputs:width = .1\nfloat inputs:height = .1\nfloat inputs:shaping:cone:angle = 25\nfloat inputs:shaping:cone:softness = .2\n', 300),
    'spot_disk_tilts': lambda s: lamp('DiskLight', op(up, spin(s, 100, axis='X')), 'float inputs:radius = .06\nfloat inputs:shaping:cone:angle = 25\nfloat inputs:shaping:focus = 4\n', 300),
    'spot_tube_tilts': lambda s: lamp('CylinderLight', op(up, spin(s, 100, axis='Y')), 'float inputs:radius = .03\nfloat inputs:length = .1\nfloat inputs:shaping:cone:angle = 30\n', 300),
    'spot_point_sweeps': lambda s: lamp('SphereLight', op(up, spin(s, 100, axis='Y')), 'bool treatAsPoint = 1\nfloat inputs:radius = .05\nfloat inputs:shaping:cone:angle = 20\nfloat inputs:shaping:cone:softness = .2\n', 60),
    'picture_lamp_spins': lambda s: lamp('RectLight', op(still(0, 0, .2), spin(s, 150)), f'float inputs:width = .8\nfloat inputs:height = .8\nasset inputs:texture:file = @{D}/lamp.exr@\n', 6),
    'sky_turns': lambda s: lamp('DomeLight', op(spin(s, 240, axis='Y')), f'asset inputs:texture:file = @{D}/sky.exr@\n', 1),
    'seen_lamp_moves': lambda s: lamp('SphereLight', op(still(0, 0, .5), (slide(s, (1.2, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b')), 'float inputs:radius = .2\nbool primvars:arnold:camera = 1\nbool visibleInPrimaryRay = 1\n', .5),
    'seen_panel_spins': lambda s: lamp('RectLight', op(still(0, 0, .5), spin(s, 100), ('float xformOp:rotateX = 180', 'rotateX')), 'float inputs:width = 1.2\nfloat inputs:height = .2\nbool visibleInPrimaryRay = 1\n', .5),
    'own_blur_off': lambda s: lamp('SphereLight', op(up, *([] if s.still else [(slide(s, (1.6, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b')])), 'float inputs:radius = .05\nbool pbrt:motionBlur = 0\n', 60),
    'glowing_mesh_moves': lambda s: mesh(f'point3f[] points = {text([(x * .5, y * .5, 0) for x, y, _ in TRI])}\n', 'rel material:binding = </Glow>\n' + op(still(0, 0, .5), (slide(s, (1.2, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b')), color='').replace('"m" {', '"m" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {') + FLOOR,
    'shadow_moves': lambda s: tri(op(still(0, 0, .3), (slide(s, (1, 0, 0))[0].replace('translate', 'translate:b'), 'translate:b'))) + lamp('SphereLight', op(still(0, 0, .9)), 'float inputs:radius = .05\n', 60),
}
def head(s, cam, w, h, spp, more=''):
    spp = int(spp * a.samples)
    return f'''#usda 1.0
( timeCodesPerSecond = {FPS}
  framesPerSecond = {FPS}
  metersPerUnit = 1
  upAxis = "Y" )
def RenderSettings "rs" {{
rel camera = </cam>
int2 resolution = ({w}, {h})
int pbrt:pixelSamples = {spp}
bool pbrt:denoise = 0
{more}}}
def Camera "cam" {{
float2 clippingRange = (.01, 1000)
double shutter:open = {0 if s.still else T0}
double shutter:close = {0 if s.still else T1}
{cam}}}
class Xform "Proto" {{
{tri(ARC)}}}
def Material "Glow" {{
token outputs:surface.connect = </Glow/s.outputs:surface>
def Shader "s" {{
uniform token info:id = "UsdPreviewSurface"
color3f inputs:emissiveColor = (20, 20, 20)
color3f inputs:diffuseColor = (0, 0, 0)
token outputs:surface
}}
}}
'''
def husk(name, still):
    f = f'{D}/{name}_{a.mode}{"_still" if still else ""}'
    for k in range(1, N + 2):
        if os.path.exists(f'{f}.{k}.exr'): os.remove(f'{f}.{k}.exr')
    n = N + 1 if still else 1
    r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '-f', '1', '-n', str(n), '--headlight', 'none', '-o', f + '.$F.exr', f'{D}/{name}{"_still" if still else ""}.usda'], env=env, capture_output=True, text=True)
    open(f + '.log', 'w').write(r.stdout + r.stderr)
    try: p = [oiio.ImageBuf(f'{f}.{k}.exr').get_pixels(oiio.FLOAT)[..., :3].mean(2).astype(float) for k in range(1, n + 1)]
    except Exception: print(name, 'no picture', (r.stdout + r.stderr)[-1200:]); sys.exit(1)
    for l in sorted({l[:190] for l in (r.stdout + r.stderr).splitlines() if 'hdPunkRay' in l or 'Error in' in l}): print('  ', l)
    return p
KNOWN = re.compile('curves_(bend|velocities)')
STILL = re.compile('own_blur_off')  # stands still, whatever its transform does
def judge(name, blur, steps, frame, size, limit):
    B = lambda i: i[:i.shape[0] // size * size, :i.shape[1] // size * size].reshape(i.shape[0] // size, size, i.shape[1] // size, size).mean((1, 3))
    want = B(np.mean(steps, 0)); off = np.sqrt(((B(blur) - want) ** 2).mean()); motion = np.sqrt(((B(frame) - want) ** 2).mean()); level = want.mean()
    half = np.sqrt(((B(np.mean([x for k, x in enumerate(steps) if k % 4 in (0, 3)], 0)) - B(np.mean([x for k, x in enumerate(steps) if k % 4 in (1, 2)], 0))) ** 2).mean()) / 2  # the still pictures' own steps and noise
    bad = off > max(limit * motion, 2 * half) or not motion > 3 * half
    if STILL.match(name):
        print(f"{'WRONG' if off > .02 * level else 'ok   '} {name}: {off / level * 100:.2f}% of the light from a still one", flush=True); return off > .02 * level
    known = bool(KNOWN.match(name)); word = ('known' if bad else 'NOW OK') if known else 'WRONG' if bad else 'ok   '
    print(f'{word} {name}: {off / motion * 100:.0f}% of the blur is off ({off / level * 100:.2f}% of the light; without blur {motion / level * 100:.0f}%)' + (' TOO LITTLE MOTION TO TELL' if not motion > 3 * half else ''), flush=True); return bad and not known
def grid(name, cases, cols, spp, size, limit, extra):
    # (Each still picture is moved by some pixels: the noise has the same pattern in all, which a mean doesn't remove.)
    rows = -(-len(cases) // cols); px = 80; more = 32; W, H = px * cols + more, px * rows + more; shift = lambda k: (5 * (k % 6), 5 * (k // 6))
    for s in (Stage(False), Stage(True)):
        at = {k + 1: (W / px - 1 - shift(k)[0] * 2 / px, 1 - H / px + shift(k)[1] * 2 / px, 20) for k in range(N + 1 if s.still else 1)}
        cam = f'token projection = "orthographic"\nfloat horizontalAperture = {20 * W / px}\nfloat verticalAperture = {20 * H / px}\ndouble3 xformOp:translate.timeSamples = {{ ' + ', '.join(f'{k}: {text(v)}' for k, v in at.items()) + ' }\nuniform token[] xformOpOrder = ["xformOp:translate"]\n'
        t = head(s, cam, W, H, spp if not s.still else spp // N) + extra
        for i, (n, f) in enumerate(cases.items()):
            at = f'/{n}'; t += xf(n, op(still(2 * (i % cols), -2 * (i // cols))), f(s)).replace('%AT%', at)
        open(f'{D}/{name}{"_still" if s.still else ""}.usda', 'w').write(t)
    with ThreadPoolExecutor(1 if a.mode == 'gpu' else 2) as ex: (blur,), steps = ex.map(lambda q: husk(name, q), (False, True))
    def cut(i, k, n=0): (x, y) = shift(n); return i[y + px * (k // cols):y + px * (k // cols + 1), x + px * (k % cols):x + px * (k % cols + 1)]
    return sum(judge(n, cut(blur, k), [cut(i, k, j) for j, i in enumerate(steps[:N])], cut(steps[N], k, N), size, limit) for k, n in enumerate(cases))
SKY = 'def DomeLight "sky" {\nfloat inputs:intensity = 1\n}\n'
def room():  # something to look at, near and far
    return SKY + ''.join(f'def Mesh "q{k}" {{\npoint3f[] points = {text([(x + X * w, y + Y * w, z) for X, Y in ((0, 0), (1, 0), (1, 1), (0, 1))])}\nint[] faceVertexCounts = [4]\nint[] faceVertexIndices = [0, 1, 2, 3]\nuniform token subdivisionScheme = "none"\n{BLACK}}}\n'
                         for k, (x, y, z, w) in enumerate([(-1.5, -1, -2, .5), (.8, .5, -1, .4), (-.3, -.2, 0, .5), (.9, -1, -3, .8), (-1.2, .7, -.5, .3)]))
lens = 'float focalLength = 20\nfloat horizontalAperture = 20\nfloat verticalAperture = 20\n'
b = lambda o: (o[0].replace('translate', 'translate:b'), 'translate:b')
cameras = {
    'camera_moves': lambda s: lens + op(still(0, 0, 4), b(slide(s, (1, 0, 0)))), 'camera_moves_in': lambda s: lens + op(still(0, 0, 4), b(slide(s, (0, 0, -2)))),
    'camera_rolls': lambda s: lens + op(still(0, 0, 4), spin(s, 40)), 'camera_pans': lambda s: lens + op(still(0, 0, 4), spin(s, 30, axis='Y')),
    'flat_camera_moves': lambda s: 'token projection = "orthographic"\nfloat horizontalAperture = 40\nfloat verticalAperture = 40\n' + op(still(0, 0, 4), b(slide(s, (1, .5, 0)))),
}
wrong = 0; sets = a.sets.split(',')
things, lamps, cameras = ({k: f for k, f in c.items() if re.search(a.only, k)} for c in (things, lamps, cameras))
if 'things' in sets: wrong += grid('things', things, 6, 1024, 4, .05, SKY)
if 'lamps' in sets:  # (the pictures of picture_lamp_spins and sky_turns: a few bright patches)
    y, x = np.mgrid[:64, :64] / 64.; p = np.stack([.05 + 3. * ((x < .3) & (y < .5)), .05 + 2. * ((x > .6) & (y > .6)), np.full_like(x, .05)], -1).astype(np.float32)
    y, x = np.mgrid[:128, :256]; q = np.full((128, 256, 3), .05, np.float32); q[(abs(x - 128) < 10) & (abs(y - 50) < 10)] = (30, 25, 20); q[(abs(x - 60) < 14) & (abs(y - 64) < 14)] = (4, 8, 12)
    for n, i in (('lamp', p), ('sky', q)):
        o = oiio.ImageBuf(oiio.ImageSpec(i.shape[1], i.shape[0], 3, oiio.FLOAT)); o.set_pixels(oiio.ROI(), i); o.write(f'{D}/{n}.exr')
if 'lamps' in sets:  # (few to a picture: each takes samples from the others)
    parts = [dict(list(lamps.items())[k::6]) for k in range(6)]
    with ThreadPoolExecutor(1 if a.mode == 'gpu' else 3) as ex: wrong += sum(ex.map(lambda k: grid(f'lamps{k}', parts[k], 2, 4096, 10, .05, '') if parts[k] else 0, range(6)))
if 'cameras' in sets:
    def one(c):
        for s in (Stage(False), Stage(True)): open(f'{D}/{c}{"_still" if s.still else ""}.usda', 'w').write(head(s, cameras[c](s), 120, 120, 1024 // N if s.still else 1024) + room())
        return husk(c, False), husk(c, True)
    with ThreadPoolExecutor(1 if a.mode == 'gpu' else 3) as ex: got = dict(zip(cameras, ex.map(one, cameras)))
    wrong += sum(judge(c, g[0][0], g[1][:N], g[1][N], 4, .05) for c, g in got.items())
print('PASS' if not wrong else f'{wrong} WRONG'); sys.exit(bool(wrong))
