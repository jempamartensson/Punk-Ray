# CLOSUREPLAN C0b: pbrt:energyConservation switched in a live session.
#   PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR=<dir> hython live.py scene.usda out_prefix states [key=value ...]
# states: e.g. 1,0,1,0 (the setting for each render, one session) or "-" (the setting isn't sent).
# Writes out_prefix.<n>.pfm per state.
import sys, os, time, glob, shutil
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CompatibilityProfile)
QSurfaceFormat.setDefaultFormat(fmt)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdRender, UsdImagingGL, Gf, Tf, CameraUtil, Plug
scene, prefix, states = sys.argv[1:4]
stage = Usd.Stage.Open(scene)
settings = next(UsdRender.Settings(p) for p in stage.Traverse() if p.IsA(UsdRender.Settings))
cam = settings.GetCameraRel().GetTargets()[0]
w, h = (int(x) for x in settings.GetResolutionAttr().Get())
eng = UsdImagingGL.Engine(); eng.SetRendererPlugin('HdPunkRayRendererPlugin')
print('plugin', [os.path.realpath(p.path) for p in Plug.Registry().GetAllPlugins() if 'hdPunkRay' in p.name])
known = [s for s in eng.GetRendererSettingsList() if s.key == 'pbrt:energyConservation']
print('setting', [(s.name, s.defValue) for s in known])
def parse(v):
    if v in ('true', 'false'): return v == 'true'
    for f in (int, float):
        try: return f(v)
        except ValueError: pass
    return v
eng.SetRendererSetting('pbrt:workingSpace', 'lin_rec709')
for kv in sys.argv[4:]:
    k, v = kv.split('=', 1); eng.SetRendererSetting(k, parse(v))
eng.SetRenderBufferSize(Gf.Vec2i(w, h))
eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(w, h)), Gf.Rect2i(Gf.Vec2i(0), w, h)))
eng.SetCameraPath(cam)
tmp = os.path.join(os.environ['PUNKRAY_TMPDIR'], 'punkray-%d-*' % os.getpid(), 'render_*.pfm')
last = None
for n, s in enumerate(states.split(',')):
    if s != '-': eng.SetRendererSetting('pbrt:energyConservation', s == '1')
    seen, t = {f: os.path.getmtime(f) for f in glob.glob(tmp)}, time.time()
    while True:
        p = UsdImagingGL.RenderParams(); p.frame = Usd.TimeCode(1)
        try: eng.Render(stage.GetPseudoRoot(), p)
        except Tf.ErrorException: pass  # GL interop errors of the offscreen context
        if eng.IsConverged():
            new = [f for f in glob.glob(tmp) if seen.get(f) != os.path.getmtime(f)]
            if new: last = max(new, key=os.path.getmtime); how = 'rendered'; break
            if last and time.time() - t > 4: how = 'no new render'; break
        if time.time() - t > 240: print('no converged image'); os._exit(1)
        time.sleep(0.02)
    shutil.copy(last, '%s.%d.pfm' % (prefix, n))
    print('state %s: %s in %.1f s' % (s, how, time.time() - t), flush=True)
os._exit(0)
