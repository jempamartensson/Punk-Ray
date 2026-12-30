# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# Live edits of materials rendered as layers (CLOSUREPLAN C6), and of the setting itself: after each edit the
# running session's image must equal a new session's of the same stage.
#
#   PUNKRAY_TMPDIR=<dir> hython live_edits.py <graphs.usda from graphs_scene.py> [key=value ...]
#
# EDITS="mix ior": these only. COLD=0 leaves the new sessions out (to record the edits: PUNKRAY_API_CAPTURE).
import glob, os, sys, time
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CoreProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdShade, UsdImagingGL, Gf, Sdf, CameraUtil, Tf
import numpy as np

W, H, TOL = 480, 400, float(os.environ.get('TOL', 0.002))
def parse(v):
    if v in ('true', 'false'): return v == 'true'
    for f in (int, float):
        try: return f(v)
        except ValueError: pass
    return v
settings = {'pbrt:pixelSamples': 16, 'pbrt:layering': 'exact', **{k: parse(v) for k, v in (a.split('=', 1) for a in sys.argv[2:])}}
stage = Usd.Stage.Open(sys.argv[1]); stage.SetEditTarget(stage.GetSessionLayer())
cold = os.environ.get('COLD', '1') != '0'

def engine():
    prm = UsdImagingGL.Engine.Parameters(); prm.rendererPluginId = 'HdPunkRayRendererPlugin'
    e = UsdImagingGL.Engine(prm)
    for k, v in settings.items(): e.SetRendererSetting(k, v)
    e.SetRenderBufferSize(Gf.Vec2i(W, H))
    e.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)), Gf.Rect2i(Gf.Vec2i(0), W, H)))
    e.SetCameraPath('/World/cam')
    return e
def image(e):
    start = time.time()
    while True:
        try: e.Render(stage.GetPseudoRoot(), UsdImagingGL.RenderParams())
        except Tf.ErrorException: pass
        if e.IsConverged(): break
        if time.time() - start > 300: sys.exit('no image after 300 s')
        time.sleep(.01)
    f = max(glob.glob(os.environ['PUNKRAY_TMPDIR'] + '/punkray-%d-*/render_*.pfm' % os.getpid()), key=os.path.getmtime)
    if os.path.getmtime(f) < start - 1: sys.exit('stale image file')
    with open(f, 'rb') as h:
        h.readline(); w, ht = map(int, h.readline().split()); h.readline()
        return np.frombuffer(h.read(), '<f4').reshape(ht, w, 3).astype(float), time.time() - start

def node(m, name): return UsdShade.Shader(stage.GetPrimAtPath('/World/m_%s/%s' % (m, name)))
F, C, S = Sdf.ValueTypeNames.Float, Sdf.ValueTypeNames.Color3f, Sdf.ValueTypeNames.String
def put(m, name, inp, v, t=F): node(m, name).CreateInput(inp, t).Set(v)
def e_color(): put('op_coat', 's', 'base_color', Gf.Vec3f(.1, .6, .2), C)
def e_coat_off(): put('op_coat', 's', 'coat_weight', 0.0)
def e_coat_on(): put('op_coat', 's', 'coat_weight', .6)
def e_skin(): put('op_skin', 's', 'subsurface_color', Gf.Vec3f(.3, .7, .4), C)
def e_glass(): put('op_glass', 's', 'transmission_color', Gf.Vec3f(.9, .3, .2), C)
def e_mix(): put('p_carpaint', 'm', 'mix', .8)
def e_mix_end(): put('p_carpaint', 'm', 'mix', 0.0)
def e_ior(): put('p_wet', 'water', 'ior', 1.8)
def e_mask_off(): node('p_wet', 'water').GetInput('weight').DisconnectSource()
def e_mask_on(): node('p_wet', 'water').GetInput('weight').ConnectToSource(node('p_wet', 'mask').GetOutput('out'))
def e_mask_image(): put('p_oxide', 'mask', 'default', .5); node('p_oxide', 'mask').GetInput('file').Set(Sdf.AssetPath(''))
def e_glow(): put('op_glow', 's', 'emission_color', Gf.Vec3f(.2, .4, 1), C)
def e_glow_off(): put('op_glow', 's', 'emission_luminance', 0.0)
def e_glow_on(): put('op_glow', 's', 'emission_luminance', 1.0)
def setting(v): settings['pbrt:layering'] = v; e.SetRendererSetting('pbrt:layering', v)
def e_to_albedo(): setting('albedo')
def e_to_standard(): setting('standard')
def e_own_choice(): put('p_skin', 'l', 'pbrt:layering', 'exact', S)
def e_to_exact(): setting('exact')

only = os.environ.get('EDITS', '').split()
e = engine()
last, _ = image(e)
bad = 0
for f in (e_color, e_coat_off, e_coat_on, e_skin, e_glass, e_mix, e_mix_end, e_ior, e_mask_off, e_mask_on, e_mask_image,
          e_glow, e_glow_off, e_glow_on, e_to_albedo, e_to_standard, e_own_choice, e_to_exact):
    if only and f.__name__[2:] not in only: continue
    f()
    a, dt = image(e)
    change, rel = abs(a - last).sum() / last.sum(), 0
    if cold:
        c = engine(); b, _ = image(c); del c
        rel = abs(a - b).sum() / b.sum()
    ok = rel <= TOL and change > 1e-5
    bad += not ok
    print('%-16s %.2f s  vs new session %.5f  changed %.5f  %s' % (f.__name__[2:], dt, rel, change, 'ok' if ok else 'FAIL'), flush=True)
    last = a
    if not ok and os.environ.get('SAVE'): np.savez(os.environ['SAVE'], a=a, b=b)
print('PASS' if not bad else '%d FAILED' % bad, flush=True)
os._exit(1 if bad else 0)  # (Houdini's exit can crash after Hydra)
