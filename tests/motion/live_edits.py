# Copyright 2027 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Motion edited in a running session, as in the viewport: after every edit (speed, direction, shutter, camera, samples,
frame, velocities) the picture must be the one that a session started fresh gives, and must differ from the one before.

  PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR=<dir> hython tests/motion/live_edits.py [--only REGEX]

Needs Houdini (the smoke). PUNKRAY_DEVICE and PUNKRAY_INTEGRATOR_MODE choose the mode. Exit 0 on pass."""
import glob, os, re, sys, time
from PySide6.QtGui import QGuiApplication, QOffscreenSurface, QOpenGLContext, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CompatibilityProfile); QSurfaceFormat.setDefaultFormat(fmt)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import CameraUtil, Gf, Sdf, Tf, Usd, UsdGeom, UsdImagingGL, UsdVol
import hou, numpy as np
TMP = os.environ['PUNKRAY_TMPDIR']; only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else ''
g = hou.node('/obj').createNode('geo', 'g')
def node(kind, *inputs, **parms):
    n = g.createNode(kind)
    for i, x in enumerate(inputs): n.setInput(i, x)
    for k, v in parms.items(): n.parm(k).set(v)
    return n
ball = node('sphere', scale=.35); ball.parm('type').set('poly')
smoke = node('vdbfrompolygons', ball, voxelsize=.04, builddistance=0, buildfog=1, fogname='density')
parts = [smoke]
for k, v in enumerate((20., 0., 0.)):
    w = node('volume', name=f'vel.{"xyz"[k]}', samplediv=12, initialval1=v); parts.append(node('convertvdb', w)); parts[-1].parm('conversion').set('vdb')
geo = node('merge', *parts).geometry(); geo.saveToFile(f'{TMP}/smoke.vdb')
print('fields', [p.attribValue('name') for p in geo.prims()])

stage = Usd.Stage.CreateInMemory(); stage.SetTimeCodesPerSecond(24); stage.SetFramesPerSecond(24)
SCENE = '''#usda 1.0
( timeCodesPerSecond = 24 )
def Camera "cam" {
    float focalLength = 20
    float horizontalAperture = 20
    float verticalAperture = 20
    float2 clippingRange = (.01, 1000)
    double shutter:open = -.25
    double shutter:close = .25
    double3 xformOp:translate = (0, 0, 6)
    double3 xformOp:translate:move = (0, 0, 0)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:translate:move"]
}
def DomeLight "sky" {
    float inputs:intensity = 1
}
def Mesh "slides" {
    point3f[] points = [(-.4, -.4, 0), (.4, -.4, 0), (-.4, .5, 0)]
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0, 1, 2]
    color3f[] primvars:displayColor = [(.05, .05, .05)]
    double3 xformOp:translate:move.timeSamples = { 0: (-.8, 0, 0), 1: (0, 0, 0), 2: (.8, 0, 0) }
    double3 xformOp:translate = (-1.5, 1.2, 0)
    double xformOp:rotateZ = 0
    double3 xformOp:translate:arm = (.6, 0, 0)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:translate:move", "xformOp:rotateZ", "xformOp:translate:arm"]
}
def Mesh "bends" {
    point3f[] points.timeSamples = { 0: [(-1.2, -.4, 0), (-.4, -.4, 0), (-1.2, .5, 0)], 1: [(-.4, -.4, 0), (.4, -.4, 0), (-.4, .5, 0)], 2: [(.4, -.4, 0), (1.2, -.4, 0), (.4, .5, 0)] }
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0, 1, 2]
    color3f[] primvars:displayColor = [(.05, .05, .4)]
    double3 xformOp:translate = (1.3, 1.2, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def Mesh "flies" {
    point3f[] points = [(-.4, -.4, 0), (.4, -.4, 0), (-.4, .5, 0)]
    vector3f[] velocities = [(0, 20, 0), (0, 20, 0), (0, 20, 0)]
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0, 1, 2]
    color3f[] primvars:displayColor = [(.05, .4, .05)]
    double3 xformOp:translate = (-1.5, -1.2, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def PointInstancer "many" {
    rel prototypes = </many/dot>
    int[] protoIndices = [0, 0, 0]
    point3f[] positions = [(0, -1, 0), (.6, -1.4, 0), (.2, -1.9, 0)]
    vector3f[] velocities = [(15, 0, 0), (0, 15, 0), (-15, 0, 0)]
    def Sphere "dot" {
        double radius = .2
        color3f[] primvars:displayColor = [(.5, .1, .05)]
    }
}
def Volume "smoke" {
    rel field:density = </smoke/density>
    rel field:vel_x = </smoke/vel_x>
    rel field:vel_y = </smoke/vel_y>
    rel field:vel_z = </smoke/vel_z>
    double3 xformOp:translate = (1.6, -1, 0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
%s}
''' % ''.join(f'    def OpenVDBAsset "{n.replace(".", "_")}" {{\n        asset filePath = @{TMP}/smoke.vdb@\n        token fieldName = "{n}"\n    }}\n' for n in ('density', 'vel.x', 'vel.y', 'vel.z'))
stage.GetRootLayer().ImportFromString(SCENE)
attr = lambda p: stage.GetAttributeAtPath(p)
W = 128; frame = 1; settings = {'pbrt:workingSpace': 'lin_rec709', 'pbrt:pixelSamples': 64, 'pbrt:denoise': False, 'pbrt:volumeDensity': 8., 'pbrt:volumeAlbedo': .2}
def engine():
    e = UsdImagingGL.Engine(); e.SetRendererPlugin('HdPunkRayRendererPlugin')
    for k, v in settings.items(): e.SetRendererSetting(k, v)
    e.SetRenderBufferSize(Gf.Vec2i(W, W)); e.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, W)), Gf.Rect2i(Gf.Vec2i(0), W, W))); e.SetCameraPath('/cam'); return e
def pfm(p):
    f = open(p, 'rb'); f.readline(); x, y = map(int, f.readline().split()); f.readline(); return np.fromfile(f, '<f4', x * y * 3).reshape(y, x, 3).astype(float)
def picture(e, last):
    files = lambda: {f: os.stat(f).st_mtime_ns for f in glob.glob(TMP + '/punkray-*/render_*.pfm')}
    seen, t, quiet = files(), time.time(), None
    while True:
        p = UsdImagingGL.RenderParams(); p.frame = Usd.TimeCode(frame)
        try: e.Render(stage.GetPseudoRoot(), p)
        except Tf.ErrorException: pass
        if e.IsConverged():
            new = [f for f, m in files().items() if seen.get(f) != m]
            if new: return pfm(max(new, key=lambda f: os.stat(f).st_mtime_ns)), True
            if last is not None and time.time() - t > 4: return last, False
        if time.time() - t > 40: print('WRONG no picture'); os._exit(1)
        time.sleep(.01)
def box(a): return a.reshape(W // 4, 4, W // 4, 4, 3).mean((1, 3))
far = lambda a, b: abs(box(a) - box(b)).max() / a.mean()
live = engine(); last = None; bad = 0
def step(what, edit, same=False, known=False):  # known: a gap we know of; shown, not a failure
    global last, bad
    if only and last is not None and not re.search(only, what): return
    edit(); t = time.time(); now, rendered = picture(live, last); t = time.time() - t
    cold = engine(); fresh, _ = picture(cold, None); del cold
    off, changed = far(fresh, now), last is None or far(last, now) > .05
    ok = off < .02 and changed != same; bad += not ok and not known
    print(f'{("NOW OK" if known else "ok   ") if ok else "known" if known else "WRONG"} {what}: {100 * off:.2f}% from a fresh session' + ('' if changed != same else ', BUT THE PICTURE ' + ('CHANGED' if same else "DIDN'T CHANGE")) + ('' if rendered else ' (no new render)') + f' ({t:.2f} s)', flush=True); last = now
def keys(path, v): a = attr(path); a.Clear(); [a.Set(x, t) for t, x in v.items()]
V3 = Gf.Vec3d; slide = '/slides.xformOp:translate:move'; cam = '/cam.xformOp:translate:move'
def setting(k, v): settings[k] = v; live.SetRendererSetting(k, v)
def primvar(p, n, t, v): UsdGeom.PrimvarsAPI(stage.GetPrimAtPath(p)).CreatePrimvar(n, t, 'constant').Set(v)
def shutter(a, b): attr('/cam.shutter:open').Set(a); attr('/cam.shutter:close').Set(b)
step('start', lambda: None)
step('the object faster', lambda: keys(slide, {0: V3(-1.6, 0, 0), 1: V3(0), 2: V3(1.6, 0, 0)}))
step('another direction', lambda: keys(slide, {0: V3(0, -1, 0), 1: V3(0), 2: V3(0, 1, 0)}))
step('it stops', lambda: attr(slide).Clear() or attr(slide).Set(V3(0)))
step('it spins instead', lambda: keys('/slides.xformOp:rotateZ', {0: -150., 1: 0., 2: 150.}))
step('more samples for the spin', lambda: primvar('/slides', 'pbrt:xformSamples', Sdf.ValueTypeNames.Int, 9))
step('the bending mesh the other way', lambda: keys('/bends.points', {k: [(x, y + (k - 1) * .9, 0) for x, y in ((-.4, -.4), (.4, -.4), (-.4, .5))] for k in (0, 1, 2)}))
step('the bending mesh still', lambda: keys('/bends.points', {1: [(-.4, -.4, 0), (.4, -.4, 0), (-.4, .5, 0)]}))
step('it bends again', lambda: keys('/bends.points', {k: [(x + (k - 1) * .9 * (y > 0), y, 0) for x, y in ((-.4, -.4), (.4, -.4), (-.4, .5))] for k in (0, 1, 2)}))
step('other velocities', lambda: attr('/flies.velocities').Set([(25, 0, 0)] * 3))
step('other velocities for the instances', lambda: attr('/many.velocities').Set([(0, 25, 0)] * 3))
step('the smoke slower', lambda: primvar('/smoke', 'pbrt:velocityBlurScale', Sdf.ValueTypeNames.Float, .25))
step('the smoke faster', lambda: primvar('/smoke', 'pbrt:velocityBlurScale', Sdf.ValueTypeNames.Float, 1.5))
step('a longer shutter', lambda: shutter(-.5, .5))
step('a shutter after the frame', lambda: shutter(0, .5))
step('the shutter closed', lambda: shutter(0, 0))
step('open again', lambda: shutter(-.25, .25))
step('the camera moves', lambda: keys(cam, {0: V3(-1, 0, 0), 1: V3(0), 2: V3(1, 0, 0)}))
step('the camera faster', lambda: keys(cam, {0: V3(-2, 0, 0), 1: V3(0), 2: V3(2, 0, 0)}))
step('the camera still', lambda: attr(cam).Clear() or attr(cam).Set(V3(0)))
step('one object without blur', lambda: primvar('/slides', 'pbrt:motionBlur', Sdf.ValueTypeNames.Bool, False))
step('blur off for all', lambda: setting('pbrt:motionBlur', False))
step('blur on for all', lambda: setting('pbrt:motionBlur', True))
def frame2(): global frame; frame = 2
step('another frame', frame2)
def more(): stage.DefinePrim('/more').GetReferences().AddInternalReference('/bends'); UsdGeom.Xformable(stage.GetPrimAtPath('/more')).GetOrderedXformOps()[0].Set(V3(-.2, 0, .5))
step('a moving object added', more)
step('and taken away', lambda: stage.RemovePrim('/more'))
# Lamps, on a wall behind it all. (A lamp that moves is written another way than one that stands still.)
def lights():
    attr('/sky.inputs:intensity').Set(.1)
    l = Sdf.Layer.CreateAnonymous('.usda'); l.ImportFromString('''#usda 1.0
def Mesh "wall" {
    point3f[] points = [(-4, -4, -.7), (4, -4, -.7), (4, 4, -.7), (-4, 4, -.7)]
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    color3f[] primvars:displayColor = [(.5, .5, .5)]
}
def SphereLight "lamp" {
    float inputs:intensity = 40
    float inputs:radius = .1
    double3 xformOp:translate = (0, 0, .4)
    double3 xformOp:translate:move = (0, 0, 0)
    float3 xformOp:scale = (1, 1, 1)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:translate:move", "xformOp:scale"]
}
def DistantLight "sun" {
    float inputs:intensity = .3
    bool inputs:normalize = 1
    double xformOp:rotateY = 30
    uniform token[] xformOpOrder = ["xformOp:rotateY"]
}
''')
    for n in ('/wall', '/lamp', '/sun'): Sdf.CopySpec(l, n, stage.GetRootLayer(), n)
lamp = '/lamp.xformOp:translate:move'; sun = '/sun.xformOp:rotateY'
go = lambda d: keys(lamp, {1: V3(-d, 0, 0), 2: V3(0), 3: V3(d, 0, 0)})
step('a wall and lamps', lights)
step('the lamp larger by its scale', lambda: attr('/lamp.xformOp:scale').Set(Gf.Vec3f(1.5)))
step('the lamp moves', lambda: go(1.5)); step('the lamp faster', lambda: go(3))
step('the moving lamp brighter', lambda: attr('/lamp.inputs:intensity').Set(70.)); step('the moving lamp larger', lambda: attr('/lamp.inputs:radius').Set(.14))
# (USD tells a running session of changes to a light's inputs, not to our own settings on it: they come with the next edit.)
own = lambda n, t, v: stage.GetPrimAtPath('/lamp').CreateAttribute(n, t).Set(v)
bright = lambda v: attr('/lamp.inputs:intensity').Set(v)
step('the lamp without blur', lambda: own('pbrt:motionBlur', Sdf.ValueTypeNames.Bool, False), known=True); step('and brighter', lambda: bright(90.))
step('the lamp with blur, and darker', lambda: own('pbrt:motionBlur', Sdf.ValueTypeNames.Bool, True) and bright(70.))
step('blur of the render off', lambda: setting('pbrt:motionBlur', False)); step('and on', lambda: setting('pbrt:motionBlur', True))
step('the sun turns', lambda: keys(sun, {1: -60., 2: 30., 3: 120.})); step('the turning sun brighter', lambda: attr('/sun.inputs:intensity').Set(.6))
step('a shorter shutter for the lamps', lambda: shutter(-.1, .1)); step('the sun stops', lambda: attr(sun).Clear() or attr(sun).Set(30.))
step('the lamp stops', lambda: attr(lamp).Clear() or attr(lamp).Set(V3(0))); step('the lamp goes', lambda: stage.RemovePrim('/lamp'))
step('nothing', lambda: None, same=True)
print('PASS' if not bad else f'{bad} WRONG', flush=True); os._exit(bool(bad))
