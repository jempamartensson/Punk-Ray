# Live edits of emissive Points (PERFPLAN P7): after each edit the running
# session's image must equal a new session's of the same stage.
#
#   PUNKRAY_TMPDIR=<dir> hython live_edits.py [key=value ...]   (renderer settings)
#
# Exits 1 when an edit differs (mean relative difference over TOL, default
# 0.002) or leaves the image unchanged. Lights added back to a kept world come
# in another order than in a new one, so their noise differs: "ok (noise)" when
# the means (0.2%) and the 16x16-pixel blocks (3%) still agree.
import glob, os, sys, time
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CoreProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdShade, UsdLux, UsdImagingGL, Gf, Sdf, Vt, CameraUtil, Tf
import numpy as np

W, H, TOL = 240, 160, float(os.environ.get('TOL', 0.002))
def parse(v):
    if v in ('true', 'false'): return v == 'true'
    for f in (int, float):
        try: return f(v)
        except ValueError: pass
    return v
settings = {'pbrt:pixelSamples': 16, **{k: parse(v) for k, v in (a.split('=', 1) for a in sys.argv[1:])}}

stage = Usd.Stage.CreateInMemory()
rng = np.random.default_rng(5)
N = 200
floor = UsdGeom.Mesh.Define(stage, '/World/floor')
floor.CreatePointsAttr([(-6, 0, -6), (6, 0, -6), (6, 0, 6), (-6, 0, 6)])
floor.CreateFaceVertexCountsAttr([4]); floor.CreateFaceVertexIndicesAttr([0, 3, 2, 1])
floor.CreateDisplayColorAttr([(.5, .5, .5)])
dim = UsdLux.DistantLight.Define(stage, '/World/dim'); dim.CreateIntensityAttr(3000)
def mtl(name, heat):
    m = UsdShade.Material.Define(stage, '/World/mtl/' + name)
    s = UsdShade.Shader.Define(stage, m.GetPath().AppendChild('s')); s.CreateIdAttr('ND_standard_surface_surfaceshader')
    s.CreateInput('base', Sdf.ValueTypeNames.Float).Set(0.8)
    s.CreateInput('specular', Sdf.ValueTypeNames.Float).Set(0.0)
    s.CreateInput('emission', Sdf.ValueTypeNames.Float).Set(10.0)
    c = UsdShade.Shader.Define(stage, m.GetPath().AppendChild('c'))
    if heat:
        c.CreateIdAttr('ND_blackbody')
        t = UsdShade.Shader.Define(stage, m.GetPath().AppendChild('t')); t.CreateIdAttr('ND_geompropvalue_float')
        t.CreateInput('geomprop', Sdf.ValueTypeNames.String).Set('temperature')
        c.CreateInput('temperature', Sdf.ValueTypeNames.Float).ConnectToSource(t.CreateOutput('out', Sdf.ValueTypeNames.Float))
    else:
        c.CreateIdAttr('ND_geompropvalue_color3')
        c.CreateInput('geomprop', Sdf.ValueTypeNames.String).Set('glow')
    s.CreateInput('emission_color', Sdf.ValueTypeNames.Color3f).ConnectToSource(c.CreateOutput('out', Sdf.ValueTypeNames.Color3f))
    m.CreateSurfaceOutput('mtlx').ConnectToSource(s.CreateOutput('out', Sdf.ValueTypeNames.Token))
    return m, s
glow, glowS = mtl('glow', False)
heat, _ = mtl('heat', True)
pts = UsdGeom.Points.Define(stage, '/World/pts')
UsdShade.MaterialBindingAPI.Apply(pts.GetPrim()).Bind(glow)
pv = UsdGeom.PrimvarsAPI(pts)
gl = pv.CreatePrimvar('glow', Sdf.ValueTypeNames.Color3fArray, 'vertex')
te = pv.CreatePrimvar('temperature', Sdf.ValueTypeNames.FloatArray, 'vertex')
def fill(n):
    P = np.c_[rng.uniform(-1.5, 1.5, n), rng.uniform(.1, 1.5, n), rng.uniform(-1.5, 1.5, n)]
    with Sdf.ChangeBlock():
        pts.GetPointsAttr().Set(Vt.Vec3fArray.FromNumpy(P.astype('f4')))
        pts.GetWidthsAttr().Set(Vt.FloatArray.FromNumpy(rng.uniform(.02, .06, n).astype('f4')))
        gl.Set(Vt.Vec3fArray.FromNumpy(rng.uniform(.1, 2, (n, 3)).astype('f4')))
        te.Set(Vt.FloatArray.FromNumpy(rng.uniform(1200, 8000, n).astype('f4')))
fill(N)
xf = pts.AddTranslateOp(); xf.Set(Gf.Vec3d(0, 0, 0))

def engine():
    prm = UsdImagingGL.Engine.Parameters(); prm.rendererPluginId = 'HdPunkRayRendererPlugin'
    e = UsdImagingGL.Engine(prm)
    for k, v in settings.items(): e.SetRendererSetting(k, v)
    e.SetRenderBufferSize(Gf.Vec2i(W, H))
    e.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)), Gf.Rect2i(Gf.Vec2i(0), W, H)))
    fr = Gf.Frustum(); fr.SetPerspective(40, W / H, .05, 500)
    e.SetCameraState(Gf.Matrix4d().SetLookAt(Gf.Vec3d(0, 2.2, 5.5), Gf.Vec3d(0, .6, 0), Gf.Vec3d(0, 1, 0)), fr.ComputeProjectionMatrix())
    return e
def image(e):
    t = time.time(); start = t
    while True:
        try: e.Render(stage.GetPseudoRoot(), UsdImagingGL.RenderParams())
        except Tf.ErrorException: pass
        if e.IsConverged(): break
        if time.time() - t > 120: sys.exit('no image after 120 s')
        time.sleep(.01)
    f = max(glob.glob(os.environ['PUNKRAY_TMPDIR'] + '/punkray-%d-*/render_*.pfm' % os.getpid()), key=os.path.getmtime)
    if os.path.getmtime(f) < start - 1: sys.exit('stale image file')
    with open(f, 'rb') as h:
        h.readline(); w, ht = map(int, h.readline().split()); h.readline()
        return np.frombuffer(h.read(), '<f4').reshape(ht, w, 3).astype(float), time.time() - start

def e_move():
    p = np.array(pts.GetPointsAttr().Get()); p[:, 0] += .4; p[::2, 1] += .3
    pts.GetPointsAttr().Set(Vt.Vec3fArray.FromNumpy(p.astype('f4')))
def e_widths(): pts.GetWidthsAttr().Set(Vt.FloatArray.FromNumpy((np.array(pts.GetWidthsAttr().Get()) * 1.7).astype('f4')))
def e_recolor(): gl.Set(Vt.Vec3fArray.FromNumpy(np.array(gl.Get())[:, ::-1].copy() * np.array([2, .5, 1], 'f4')))
def e_count(): fill(350)
def e_xform(): xf.Set(Gf.Vec3d(.5, .2, -.4))
def e_heat(): UsdShade.MaterialBindingAPI(pts.GetPrim()).Bind(heat)
def e_temperature(): te.Set(Vt.FloatArray.FromNumpy(np.array(te.Get())[::-1].copy()))
def e_back(): UsdShade.MaterialBindingAPI(pts.GetPrim()).Bind(glow)
def e_intensity(): glowS.GetInput('emission').Set(25.0)
def e_off():  # no emission: ordinary spheres
    glowS.GetInput('emission').Set(0.0)
def e_off_move(): e_move()
def e_on(): glowS.GetInput('emission').Set(10.0)

e = engine()
last, _ = image(e)
bad = 0
for f in (e_move, e_widths, e_recolor, e_count, e_xform, e_heat, e_temperature, e_back, e_intensity, e_off, e_off_move, e_on):
    f()
    a, dt = image(e)
    c = engine(); b, _ = image(c); del c
    rel, change = abs(a - b).sum() / b.sum(), abs(a - last).sum() / max(last.sum(), 1e-9)
    ok = rel <= TOL and change > 1e-3
    blocks = lambda x: x.reshape(H // 16, 16, W // 16, 16, 3).mean((1, 3))
    noise = not ok and change > 1e-3 and abs(a.sum() / b.sum() - 1) < 0.002 and \
        abs(blocks(a) - blocks(b)).sum() / blocks(b).sum() < 0.03
    bad += not (ok or noise)
    print('%-14s %.2f s  vs new session %.5f  changed %.3f  %s' % (f.__name__[2:], dt, rel, change, 'ok' if ok else 'ok (noise)' if noise else 'FAIL'), flush=True)
    last = a
sys.stdout.flush()
os._exit(1 if bad else 0)  # (Houdini's exit can crash after Hydra)
