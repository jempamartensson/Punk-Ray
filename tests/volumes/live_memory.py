# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V7: volumes straight from SOPs in a live session, and edits of them.
#   PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR=<dir> hython live_memory.py DIR
# The same volumes from Houdini's memory and from a .vdb must give the same picture, and an edit in SOPs must arrive. Exit 0 on pass.
import sys, os, time, glob, shutil
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CompatibilityProfile)
QSurfaceFormat.setDefaultFormat(fmt)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdRender, UsdImagingGL, Gf, Tf, CameraUtil, Plug
import hou, numpy as np
D = os.path.abspath(sys.argv[1]); os.makedirs(D, exist_ok=True); bad = 0
def check(text, ok):
    global bad
    bad += not ok; print('ok   ' if ok else 'WRONG', text, flush=True)
g = hou.node('/obj').createNode('geo', 'g')
def node(kind, *inputs, **parms):
    n = g.createNode(kind)
    for i, x in enumerate(inputs): n.setInput(i, x)
    for k, v in parms.items(): n.parm(k).set(v)
    return n
hou.hda.installFile(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'houdini', 'otls', 'punkray_sim_fields.hda'))
ball = node('vdbfrompolygons', node('sphere', scale=.5), voxelsize=.03, builddistance=0, buildfog=1, fogname='density')
ball.inputs()[0].parm('type').set('poly')
heat = node('volumewrangle', node('attribwrangle', ball, snippet='s@name = "temperature";'), snippet='f@temperature *= .75;')
heat.inputs()[0].parm('class').set('primitive')
points = node('attribwrangle', node('scatter', node('box'), npts=4000), snippet='f@pscale = .05; f@bubble = 0; f@foam = .3; f@spray = 0;')
tool = node('punkray::sim_fields', points, node('merge', ball, heat), heatscale=2000., sootamount=1e-7, foamamount=.01)
place = node('xform', tool)
imp = hou.node('/stage').createNode('sopimport', 'imp'); imp.parm('soppath').set(place.path())
head = hou.node('/stage').createNode('inlineusd', 'head') if hou.lopNodeTypeCategory().nodeType('inlineusd') else None
print('inline', bool(head), [p.name() for p in head.parms()] if head else '')
look = '''#usda 1.0
def Camera "cam" {
    float focalLength = 50
    float horizontalAperture = 20
    float verticalAperture = 20
    float2 clippingRange = (0.01, 1000)
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def DomeLight "sky" {
    float inputs:intensity = 100
}
'''
head.parm('usdsource').set(look); head.setInput(0, imp)
eng = UsdImagingGL.Engine(); eng.SetRendererPlugin('HdPunkRayRendererPlugin'); w = h = 96
for k, v in {'pbrt:workingSpace': 'lin_rec709', 'pbrt:pixelSamples': 32, 'pbrt:maxDepth': 20, 'pbrt:denoise': False}.items(): eng.SetRendererSetting(k, v)
eng.SetRenderBufferSize(Gf.Vec2i(w, h)); eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(w, h)), Gf.Rect2i(Gf.Vec2i(0), w, h))); eng.SetCameraPath('/cam')
tmp = os.path.join(os.environ['PUNKRAY_TMPDIR'], 'punkray-%d-*' % os.getpid()); last = None
def pfm(p):
    f = open(p, 'rb'); f.readline(); x, y = map(int, f.readline().split()); f.readline(); return np.fromfile(f, '<f4', x * y * 3).reshape(y, x, 3)[::-1].astype(float)
# (As Houdini's viewport: one stage, its content replaced. The fields' paths stay, their HoudiniDataId changes.)
from pxr import Sdf
root = Sdf.Layer.CreateAnonymous('live.usda'); live = Usd.Stage.Open(root)
def same():
    root.TransferContent(head.stage().Flatten()); return live
same()
def picture(stage, name):
    global last
    seen, t = {f: os.path.getmtime(f) for f in glob.glob(tmp + '/render_*.pfm')}, time.time(); how = 'rendered'
    while True:
        p = UsdImagingGL.RenderParams(); p.frame = Usd.TimeCode(1)
        try: eng.Render(stage.GetPseudoRoot(), p)
        except Tf.ErrorException: pass
        if eng.IsConverged():
            new = [f for f in glob.glob(tmp + '/render_*.pfm') if seen.get(f) != os.path.getmtime(f)]
            if new: last = max(new, key=os.path.getmtime); break
            if last and time.time() - t > 4: how = 'no new render'; break
        if time.time() - t > 30: print(name, 'no picture'); os._exit(1)
        time.sleep(.02)
    a = pfm(last); print(f'{name}: {how} in {time.time() - t:.2f} s, mean {a.mean((0, 1)).round(3)}, converted files {len(glob.glob(tmp + "/volume*.nvdb"))}', flush=True); return a
far = lambda a, b: abs(a - b).mean() / a.mean()
first = picture(live, 'from memory'); check('there is fire', first.max() > 50)
tool.parm('sootamount').set(3e-7); more = picture(same(), 'more soot'); check(f'more soot arrives: {100 * far(first, more):.0f}% different', far(first, more) > .1)
n = len(glob.glob(tmp + '/volume*.nvdb')); place.parm('tx').set(.3); moved = picture(same(), 'moved'); check(f'a move arrives: {100 * far(more, moved):.0f}%', far(more, moved) > .1)
n = len(glob.glob(tmp + '/volume*.nvdb')); head.parm('usdsource').set(look.replace('= 100', '= 50')); picture(same(), 'dimmer sky'); check('another edit converts nothing again', len(glob.glob(tmp + '/volume*.nvdb')) == n)
place.parm('tx').set(0); tool.parm('sootamount').set(1e-7); head.parm('usdsource').set(look); back = picture(same(), 'back'); check(f'back to the first picture: {100 * far(first, back):.2f}%', far(first, back) < 1e-3)
own = node('convertvdb', place, conversion='volume'); imp.parm('soppath').set(own.path()); print('now', {p.type().name() for p in own.geometry().prims()})
vol = picture(same(), "Houdini's own volumes"); check(f'the same fire as Houdini volumes: {100 * (vol.mean() / first.mean() - 1):+.2f}%', abs(vol.mean() / first.mean() - 1) < .01)
imp.parm('soppath').set(place.path())
# Velocities, from memory: a vector VDB, Houdini's own three volumes, and (below) a file.
# They go through the tool, which gives each kind its own. (The first line of the fire's fields: merge, with them.)
blank = node('volume', samplediv=12); blank.parm('rank').set('vector'); blank.parm('name').set('vel'); blank.parmTuple('size').set((1.6, 1.6, 1.6))
wind = node('volumewrangle', blank, snippet='v@vel = set(12, 3, 0);')
vel = node('vdbvectormerge', node('convertvdb', wind, conversion='vdb'), xgroup='@name=vel.x', ygroup='@name=vel.y', zgroup='@name=vel.z', merge_name='vel')
head.parm('usdsource').set(look.replace('    float focalLength', '    double shutter:open = -0.25\n    double shutter:close = 0.25\n    float focalLength'))
open_ = picture(same(), 'shutter open, no velocities'); check(f'nothing moves without velocities: {100 * far(first, open_):.2f}%', far(first, open_) < 1e-3)
pyro = node('merge', ball, heat, vel); tool.setInput(1, pyro); print('now', [(p.attribValue('name'), p.attribValue('usdvolumepath')) for p in place.geometry().prims()], tool.errors())
blur = picture(same(), 'with velocities'); check(f'velocities arrive: {100 * far(first, blur):.0f}%', far(first, blur) > .1)
wind.parm('snippet').set('v@vel = set(0, 12, 0);'); up = picture(same(), 'upwards'); check(f'an edit of the velocities arrives: {100 * far(blur, up):.0f}%', far(blur, up) > .1)
wind.parm('snippet').set('v@vel = set(12, 3, 0);')
pyro.setInput(2, wind); print('now', [p.attribValue('name') for p in place.geometry().prims()])
split = picture(same(), 'three volumes'); check(f'the same as one vector field: {100 * far(blur, split):.2f}%', far(blur, split) < .01)
pyro.setInput(2, vel)
points.parm('snippet').set(points.parm('snippet').eval() + ' v@v = set(0, -12, 0);'); foam = picture(same(), 'particles that fall'); check(f'the particles\' own velocities arrive: {100 * far(blur, foam):.2f}%', far(blur, foam) > .001)
first = foam
place.geometry().saveToFile(D + '/same.vdb')
layer = head.stage().Flatten(); flat = Usd.Stage.Open(layer)
for p in flat.Traverse():
    if p.GetTypeName() == 'OpenVDBAsset': p.GetAttribute('filePath').Set(D + '/same.vdb')
eng = None; eng = UsdImagingGL.Engine(); eng.SetRendererPlugin('HdPunkRayRendererPlugin')
for k, v in {'pbrt:workingSpace': 'lin_rec709', 'pbrt:pixelSamples': 32, 'pbrt:maxDepth': 20, 'pbrt:denoise': False}.items(): eng.SetRendererSetting(k, v)
eng.SetRenderBufferSize(Gf.Vec2i(w, h)); eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(w, h)), Gf.Rect2i(Gf.Vec2i(0), w, h))); eng.SetCameraPath('/cam')
disk = picture(flat, 'from a .vdb'); check(f'memory and disk agree: {100 * far(first, disk):.3f}%', far(first, disk) < 1e-3)
sys.stdout.flush(); os._exit(bad > 0)
