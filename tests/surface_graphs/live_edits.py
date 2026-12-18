# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# Live edits of node graphs on surface inputs (GPUPLAN L17): after each edit the
# running session's image must equal a new session's of the same stage.
#
#   PUNKRAY_TMPDIR=<dir> hython live_edits.py <graphs.usda from make_usd.py> [key=value ...]
#
# COLD=0 leaves the new sessions out (to record the edits: PUNKRAY_API_CAPTURE).
import glob, os, sys, time
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CoreProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdShade, UsdImagingGL, Gf, Sdf, CameraUtil, Tf
import numpy as np

W, H, TOL = 500, 500, float(os.environ.get('TOL', 0.002))
def parse(v):
    if v in ('true', 'false'): return v == 'true'
    for f in (int, float):
        try: return f(v)
        except ValueError: pass
    return v
settings = {'pbrt:pixelSamples': 16, **{k: parse(v) for k, v in (a.split('=', 1) for a in sys.argv[2:])}}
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

def node(card, name): return UsdShade.Shader(stage.GetPrimAtPath('/World/%s/mat/%s' % (card, name)))
def put(card, name, inp, v): node(card, name).GetInput(inp).Set(v)
def e_ramp(): put('ramp', 'r', 'valuel', Gf.Vec3f(.1, .7, .1))
def e_noise_scale(): put('noise_mix', 'p2', 'in2', 6.0)
def e_tint(): put('tint', 'm', 'in2', Gf.Vec3f(.2, .9, .3))
def e_rotate(): put('rotate', 'pl', 'rotate', 75.0)
def e_place(): put('place', 'pl', 'offset', Gf.Vec2f(.45, .3))
def e_place_to_graph(): node('place', 'pl').CreateInput('rotate', Sdf.ValueTypeNames.Float).Set(20.0)
def e_wrap(): put('clamp', 'img', 'uaddressmode', 'mirror')
def e_constant(): put('constant', 'm', 'in2', 3.0)
def e_roughness(): put('rough', 'r', 'valuer', .2)
def e_node_type(): node('ramp', 'r').SetShaderId('ND_ramptb_color3')
def e_move_graph_card(): UsdGeom.XformCommonAPI(stage.GetPrimAtPath('/World/noise_mix/card')).SetTranslate((.2, .1, .5))
def e_move_again(): UsdGeom.XformCommonAPI(stage.GetPrimAtPath('/World/noise_mix/card')).SetTranslate((-.1, .2, 1))
def e_edit_after_move(): put('noise_mix', 'p2', 'in2', 4.0)
def e_disconnect(): node('checker', 'surf').GetInput('base_color').DisconnectSource()
def e_emit_ramp(): put('emit', 'r', 'valuel', Gf.Vec3f(.2, 2, .2))
def e_emit_noise(): put('emit', 'p2', 'in2', 9.0)
def e_emit_move(): UsdGeom.XformCommonAPI(stage.GetPrimAtPath('/World/emit/card')).SetTranslate((.3, -.2, .6))
def e_emit_after_move(): put('emit', 'n', 'amplitude', .8)
def e_emit_off(): node('emit', 'surf').GetInput('emission_color').DisconnectSource()
def e_emit_on(): node('emit', 'surf').GetInput('emission_color').ConnectToSource(node('emit', 'r').GetOutput('out'))
# (A graph on the emission of a card that had none.)
def e_emit_new():
    node('ramp', 'r').SetShaderId('ND_ramplr_color3')  # (e_node_type's top-bottom ramp has no colours: black)
    surf = node('ramp', 'surf')
    surf.CreateInput('emission', Sdf.ValueTypeNames.Float).Set(1.0)
    surf.CreateInput('emission_color', Sdf.ValueTypeNames.Color3f).ConnectToSource(node('ramp', 'r').GetOutput('out'))
def e_bump_scale(): put('bump_noise', 'b', 'scale', 2.0)
def e_bump_noise(): put('bump_metal', 'p2', 'in2', 7.0)
def e_bump_move(): UsdGeom.XformCommonAPI(stage.GetPrimAtPath('/World/bump_metal/card')).SetTranslate((.2, .1, .5))
def e_bump_move_again(): UsdGeom.XformCommonAPI(stage.GetPrimAtPath('/World/bump_metal/card')).SetTranslate((-.1, .2, 1))
def e_bump_after_move(): put('bump_metal', 'n', 'amplitude', .1)
def e_bump_off(): node('bump_half', 'surf').GetInput('normal').DisconnectSource()
def e_bump_on(): node('bump_half', 'surf').GetInput('normal').ConnectToSource(node('bump_half', 'b').GetOutput('out'))

e = engine()
last, _ = image(e)
bad = 0
for f in (e_ramp, e_noise_scale, e_tint, e_rotate, e_place, e_place_to_graph, e_wrap, e_constant, e_roughness,
          e_node_type, e_move_graph_card, e_move_again, e_edit_after_move, e_disconnect,
          e_bump_scale, e_bump_noise, e_bump_move, e_bump_move_again, e_bump_after_move, e_bump_off, e_bump_on,
          e_emit_ramp, e_emit_noise, e_emit_move, e_emit_after_move, e_emit_off, e_emit_on, e_emit_new):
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
print('PASS' if not bad else '%d FAILED' % bad, flush=True)
os._exit(1 if bad else 0)  # (Houdini's exit can crash after Hydra)
