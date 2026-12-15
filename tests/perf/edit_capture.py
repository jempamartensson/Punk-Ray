# PERFPLAN P9b step 0: record the scene API stream of a sequence of edits.
#
#   PUNKRAY_API_CAPTURE=<out>.prapi hython edit_capture.py <scene.usda> <out>.steps [WxH]
#
# Renders the stage at 1 spp through the delegate (CPU, persistent API session),
# then applies one edit at a time and renders again after each. <out>.steps
# lists the steps in order, one per Commit the stream should hold.
# edit_timing.py replays the stream per device. Edits a scene has nothing for
# are skipped. Before the first render one material gets an image on its base
# colour (tests/checker.png), so texture edits exist in every scene with a material.
import sys, os, time, shutil
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CoreProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdShade, UsdLux, UsdImagingGL, Gf, Sdf, Tf, Vt, CameraUtil

here = os.path.dirname(os.path.abspath(__file__))
stage = Usd.Stage.Open(sys.argv[1])
steps_path = sys.argv[2]
w, h = (int(x) for x in (sys.argv[3] if len(sys.argv) > 3 else '1280x720').split('x'))
stage.SetEditTarget(stage.GetSessionLayer())
checker = os.path.join(here, '..', 'checker.png')
# The same image under another name, next to the output (the stream names it).
checker2 = os.path.join(os.path.dirname(os.path.abspath(steps_path)), 'checker2.png')
shutil.copy(checker, checker2)

prims = list(stage.Traverse())
def first(pred):
    return next((p for p in prims if pred(p)), None)

# Camera: the RenderSettings' camera, else the first one.
cam = None
for p in prims:
    if p.GetTypeName() == 'RenderSettings':
        t = p.GetRelationship('camera').GetTargets()
        if t:
            cam = stage.GetPrimAtPath(t[0])
            break
cam = cam or first(lambda p: p.IsA(UsdGeom.Camera))
if not cam:
    sys.exit('no camera')
light = first(lambda p: p.HasAPI(UsdLux.LightAPI) and p.GetAttribute('inputs:intensity'))
meshes = [p for p in prims if p.IsA(UsdGeom.Mesh) and p.GetAttribute('points').Get()]
meshes.sort(key=lambda p: -len(p.GetAttribute('points').Get()))
big = meshes[0] if meshes else None
small = meshes[-1] if meshes else None
volume = first(lambda p: p.GetTypeName() == 'Volume')
# A surface shader with a constant colour input to edit, and one to texture.
SURF = ('ND_open_pbr_surface_surfaceshader', 'ND_standard_surface_surfaceshader',
        'UsdPreviewSurface')
COLOR = ('inputs:base_color', 'inputs:diffuseColor')
surfaces = []
for p in prims:
    if p.IsA(UsdShade.Shader):
        sid = UsdShade.Shader(p).GetIdAttr().Get()
        if sid in SURF:
            surfaces.append(p)
pyro = first(lambda p: p.IsA(UsdShade.Shader) and p.GetAttribute('inputs:densityscale'))


def color_input(p):
    for n in COLOR:
        a = p.GetAttribute(n)
        if a and not UsdShade.Input(a).HasConnectedSource():
            return n
    sid = UsdShade.Shader(p).GetIdAttr().Get()
    return COLOR[1] if sid == 'UsdPreviewSurface' else COLOR[0]


tex = None
if surfaces and not os.environ.get('EDIT_NO_TEXTURE'):  # setup: an image on the last surface's base colour
    s = UsdShade.Shader(surfaces[-1])
    mtlx = s.GetIdAttr().Get().startswith('ND_')
    mat_path = surfaces[-1].GetParent().GetPath()
    if mtlx:
        tc = UsdShade.Shader.Define(stage, mat_path.AppendChild('editTexCoord'))
        tc.CreateIdAttr('ND_texcoord_vector2')
        tc.CreateOutput('out', Sdf.ValueTypeNames.Float2)
        img = UsdShade.Shader.Define(stage, mat_path.AppendChild('editImage'))
        img.CreateIdAttr('ND_image_color3')
        img.CreateInput('texcoord', Sdf.ValueTypeNames.Float2).ConnectToSource(
            tc.ConnectableAPI(), 'out')
        out = img.CreateOutput('out', Sdf.ValueTypeNames.Color3f)
    else:
        img = UsdShade.Shader.Define(stage, mat_path.AppendChild('editImage'))
        img.CreateIdAttr('UsdUVTexture')
        out = img.CreateOutput('rgb', Sdf.ValueTypeNames.Float3)
    img.CreateInput('file', Sdf.ValueTypeNames.Asset).Set(checker)
    s.CreateInput(color_input(surfaces[-1]).split(':', 1)[1],
                  Sdf.ValueTypeNames.Color3f).ConnectToSource(out)
    tex = img.GetPrim()
    color_shader = surfaces[0] if len(surfaces) > 1 else None
else:
    color_shader = None

prm = UsdImagingGL.Engine.Parameters(); prm.rendererPluginId = 'HdPunkRayRendererPlugin'
eng = UsdImagingGL.Engine(prm)
eng.SetRendererSetting('pbrt:pixelSamples', 1)
eng.SetRenderBufferSize(Gf.Vec2i(w, h))
eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(w, h)), Gf.Rect2i(Gf.Vec2i(0), w, h)))
eng.SetCameraPath(cam.GetPath())
params = UsdImagingGL.RenderParams()
root = stage.GetPseudoRoot()
steps = []


# EDIT_ONLY="open,camera,...": only these steps (bisecting a failure); a step's
# name is matched up to its first " (".
only = set(filter(None, os.environ.get('EDIT_ONLY', '').split(',')))


def want(name):
    return not only or name.split(' (')[0] in only


def render(name):
    if not want(name):
        return
    t = time.time()
    while True:
        try:
            eng.Render(root, params)
        except Tf.ErrorException:
            pass
        if eng.IsConverged():
            break
        if time.time() - t > 600:
            sys.exit(f'{name}: no image after 600 s')
        time.sleep(0.005)
    steps.append(name)
    print(f'{name}: {time.time() - t:.2f} s (delegate, CPU)', flush=True)
    time.sleep(0.3)


def translate(p, d):
    x = UsdGeom.Xformable(p)
    op = next((o for o in x.GetOrderedXformOps() if o.GetOpName() == 'xformOp:translate:edit'), None)
    if not op:
        op = x.AddTranslateOp(UsdGeom.XformOp.PrecisionDouble, 'edit')
        op.Set(Gf.Vec3d(0))
    op.Set(op.Get() + d)


bbox = UsdGeom.BBoxCache(Usd.TimeCode.Default(), ['default', 'render']).ComputeWorldBound(root)
size = max(bbox.ComputeAlignedRange().GetSize())
print('largest mesh:', big.GetPath() if big else None, 'smallest:', small.GetPath() if small else None, flush=True)
render('open')
if want('camera'):
    translate(cam, Gf.Vec3d(0.01 * size, 0, 0)); render('camera')
if light and want('light'):
    a = light.GetAttribute('inputs:intensity'); a.Set(a.Get() * 1.2); render('light')
if color_shader and want('material'):
    n = color_input(color_shader)
    a = color_shader.GetAttribute(n) or UsdShade.Shader(color_shader).CreateInput(
        n.split(':', 1)[1], Sdf.ValueTypeNames.Color3f).GetAttr()
    a.Set(Gf.Vec3f(0.8, 0.3, 0.2)); render('material')
if pyro and want('volume material'):
    a = pyro.GetAttribute('inputs:densityscale'); a.Set((a.Get() or 1.0) * 1.2); render('volume material')
if tex and want('texture file'):
    tex.GetAttribute('inputs:file').Set(checker2); render('texture file')
if tex and want('texture removed'):
    s = UsdShade.Shader(surfaces[-1])
    s.GetInput(color_input(surfaces[-1]).split(':', 1)[1]).DisconnectSource()
    render('texture removed')
if big and want('rigid move'):
    translate(big, Gf.Vec3d(0, 0.005 * size, 0)); render('rigid move')
if big and want('deformation'):
    a = big.GetAttribute('points'); pts = a.Get()
    c = sum((Gf.Vec3d(p) for p in pts), Gf.Vec3d(0)) / len(pts)
    a.Set(Vt.Vec3fArray([Gf.Vec3f(c + (Gf.Vec3d(p) - c) * 1.01) for p in pts]))
    render(f'deformation ({len(pts)} points)')
if small and want('topology'):
    m = UsdGeom.Mesh(small)
    cnt = list(m.GetFaceVertexCountsAttr().Get()); idx = list(m.GetFaceVertexIndicesAttr().Get())
    if len(cnt) > 1:
        k = cnt.pop(); del idx[len(idx) - k:]
        m.GetFaceVertexCountsAttr().Set(cnt); m.GetFaceVertexIndicesAttr().Set(idx)
        render('topology')
if want('prim added'):
    c = bbox.ComputeAlignedRange().GetMidpoint()
    cube = UsdGeom.Cube.Define(stage, '/editAddedCube'); cube.CreateSizeAttr(0.05 * size)
    UsdGeom.XformCommonAPI(cube).SetTranslate(c); render('prim added')
if small and want('prim removed'):
    small.SetActive(False); render('prim removed')
if volume and want('volume move'):
    translate(volume, Gf.Vec3d(0, 0.005 * size, 0)); render('volume move')

with open(steps_path, 'w') as f:
    f.write('\n'.join(steps) + '\n')
del eng
