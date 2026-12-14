# Motion blur per object changed in a live session, as in the viewport (called by run.sh):
#   hython live.py motion_scene.usda
# Every step's exported scene is checked as in check.py.
import os, re, sys, time
from PySide6.QtGui import QGuiApplication, QOffscreenSurface, QOpenGLContext, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 5); fmt.setProfile(QSurfaceFormat.CompatibilityProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import CameraUtil, Gf, Sdf, Tf, Usd, UsdImagingGL
stage = Usd.Stage.Open(sys.argv[1])
stage.SetEditTarget(stage.GetSessionLayer())
prm = UsdImagingGL.Engine.Parameters(); prm.rendererPluginId = 'HdPunkRayRendererPlugin'
eng = UsdImagingGL.Engine(prm)
export = os.path.abspath('live.pbrt')
eng.SetRendererSetting('pbrt:pixelSamples', 4)
eng.SetRendererSetting('pbrt:exportPath', export)
eng.SetRenderBufferSize(Gf.Vec2i(160, 100))
eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(160, 100)),
                                  Gf.Rect2i(Gf.Vec2i(0), 160, 100)))
eng.SetCameraPath('/World/cam')
p = UsdImagingGL.RenderParams(); p.frame = Usd.TimeCode(1)
fail = 0


def step(what, red, flag, shutter):
    global fail
    if os.path.exists(export):
        os.remove(export)
    t = time.time()
    while time.time() - t < 60:
        try:
            eng.Render(stage.GetPseudoRoot(), p)
        except Tf.ErrorException:
            pass  # GL interop of the offscreen context
        if eng.IsConverged() and os.path.exists(export):
            break
        time.sleep(0.02)
    s = open(export).read() if os.path.exists(export) else ''
    def part(n):
        m = re.search(r'^# /World/%s\n(.*?)(?=^# |\Z)' % n, s, re.S | re.M)
        return m.group(1) if m else ''
    got = ('StartTime' in part('red'), 'motiontimes' in part('flag'), 'shutterclose' in s)
    ok = bool(s) and got == (red, flag, shutter)
    print(('PASS  ' if ok else 'FAIL  ') + 'live: ' + what, got if s else 'no scene written')
    fail |= not ok


def blur(prim, v):
    stage.GetPrimAtPath('/World/' + prim).CreateAttribute(
        'primvars:pbrt:motionBlur', Sdf.ValueTypeNames.Bool).Set(v)


step('start', True, True, True)
blur('red', False); step('ball off', False, True, True)
blur('red', True); step('ball on again', True, True, True)
eng.SetRendererSetting('pbrt:motionBlur', False); step('render setting off, the ball still on', True, False, True)
blur('flag', True); step('the mesh on too', True, True, True)
blur('red', False); blur('flag', False); step('both off: shutter closed', False, False, False)
blur('red', True); step('ball on', True, False, True)
stage.GetPrimAtPath('/World/red').SetActive(False); step('ball deleted: shutter closed', False, False, False)
sys.stdout.flush()
os._exit(fail)
