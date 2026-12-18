# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# GPUPLAN L11.3: problems are reported, not fatal. Three spheres whose
# UsdPreviewSurface reads a missing texture, an unsupported format (.tif) and
# a UDIM path without tiles must render to the end (before, the missing file stopped pbrt)
# and be listed in the render stats (problems, problem_count, the stage line).
# A fourth has node graphs and a normal map on its inputs, some of which the
# delegate drops (warned).
#
#   hython tests/diagnostics/problems.py
import os, sys, tempfile, time
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv[:1])
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CompatibilityProfile)
QSurfaceFormat.setDefaultFormat(fmt)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdLux, UsdShade, UsdImagingGL, Gf, Sdf, Tf, CameraUtil

tmp = tempfile.mkdtemp(prefix='punkray-problems-')
open(os.path.join(tmp, 'present.tif'), 'wb').write(b'II*\0')  # exists, unsupported format
files = {'missing': os.path.join(tmp, 'missing.png'),
         'tif': os.path.join(tmp, 'present.tif'),
         'udim': os.path.join(tmp, 'tiles.<UDIM>.exr')}
st = Usd.Stage.CreateInMemory()
UsdLux.DomeLight.Define(st, '/World/dome')
for i, (name, path) in enumerate(files.items()):
    ball = UsdGeom.Sphere.Define(st, '/World/%s' % name)
    ball.AddTranslateOp().Set(Gf.Vec3d(2.5 * (i - 1), 0, 0))
    mat = UsdShade.Material.Define(st, '/World/mat_%s' % name)
    pbr = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('pbr'))
    pbr.CreateIdAttr('UsdPreviewSurface')
    tex = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('tex'))
    tex.CreateIdAttr('UsdUVTexture')
    tex.CreateInput('file', Sdf.ValueTypeNames.Asset).Set(path)
    pbr.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f).ConnectToSource(
        tex.ConnectableAPI(), 'rgb')
    mat.CreateSurfaceOutput().ConnectToSource(pbr.ConnectableAPI(), 'surface')
    UsdShade.MaterialBindingAPI.Apply(ball.GetPrim()).Bind(mat)
# Node graphs on surface inputs: a ramp on the colour and a constant node on an
# input taken as a constant work (GPUPLAN L17); the ramp on the opacity of this
# emitting surface and one on an input taken as a constant fall back to the
# inputs' values and say so.
ball = UsdGeom.Sphere.Define(st, '/World/graph')
ball.AddTranslateOp().Set(Gf.Vec3d(0, 2.5, 0))
mat = UsdShade.Material.Define(st, '/World/mat_graph')
ss = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('ss'))
ss.CreateIdAttr('ND_standard_surface_surfaceshader')
ramp = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('ramp'))
ramp.CreateIdAttr('ND_ramplr_color3')
ramp.CreateInput('valuer', Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(1, 0, 0))
ss.CreateInput('base_color', Sdf.ValueTypeNames.Color3f).ConnectToSource(
    ramp.CreateOutput('out', Sdf.ValueTypeNames.Color3f))
ss.CreateInput('opacity', Sdf.ValueTypeNames.Color3f).ConnectToSource(
    ramp.GetOutput('out'))
ss.CreateInput('emission', Sdf.ValueTypeNames.Float).Set(.2)  # (opacity graphs don't go with emission)
framp = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('framp'))
framp.CreateIdAttr('ND_ramplr_float')
ss.CreateInput('thin_film_IOR', Sdf.ValueTypeNames.Float).ConnectToSource(
    framp.CreateOutput('out', Sdf.ValueTypeNames.Float))
const = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('film'))
const.CreateIdAttr('ND_constant_float')
const.CreateInput('value', Sdf.ValueTypeNames.Float).Set(500)
ss.CreateInput('thin_film_thickness', Sdf.ValueTypeNames.Float).ConnectToSource(
    const.CreateOutput('out', Sdf.ValueTypeNames.Float))
nmap = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('nmap'))
nmap.CreateIdAttr('ND_normalmap_float')
nmap.CreateInput('in', Sdf.ValueTypeNames.Vector3f).Set(Gf.Vec3f(0.5, 0.5, 1))
ss.CreateInput('normal', Sdf.ValueTypeNames.Vector3f).ConnectToSource(
    nmap.CreateOutput('out', Sdf.ValueTypeNames.Vector3f))
# The geometry's own normal isn't a normal map, but another one than the base's.
ss.CreateInput('coat', Sdf.ValueTypeNames.Float).Set(.5)
geo = UsdShade.Shader.Define(st, mat.GetPath().AppendChild('geo'))
geo.CreateIdAttr('ND_normal_vector3')
ss.CreateInput('coat_normal', Sdf.ValueTypeNames.Vector3f).ConnectToSource(
    geo.CreateOutput('out', Sdf.ValueTypeNames.Vector3f))
mat.CreateSurfaceOutput('mtlx').ConnectToSource(ss.CreateOutput('out', Sdf.ValueTypeNames.Token))
UsdShade.MaterialBindingAPI.Apply(ball.GetPrim()).Bind(mat)
cam = UsdGeom.Camera.Define(st, '/World/cam')
cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 10))

W, H = 192, 96
eng = UsdImagingGL.Engine()
eng.SetRendererPlugin('HdPunkRayRendererPlugin')
eng.SetRendererSetting('pbrt:pixelSamples', 16)
eng.SetRenderBufferSize(Gf.Vec2i(W, H))
eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)),
                                  Gf.Rect2i(Gf.Vec2i(0), W, H)))
eng.SetCameraPath(cam.GetPath())
p = UsdImagingGL.RenderParams()
t0 = time.time()
while time.time() - t0 < 120:
    try:
        eng.Render(st.GetPseudoRoot(), p)
    except Tf.ErrorException:
        pass
    if eng.IsConverged():
        break
    time.sleep(0.05)
s = eng.GetRenderStats()
problems = list(s.get('problems', []))
print('stage: %s' % s.get('rendererStage'))
for pr in problems:
    print('  ' + pr)
fails = []
if s.get('render_stage_label') != 'Done':
    fails.append('render didn\'t finish: %s' % s.get('render_stage_label'))
for want in ('texture file not found: ' + files['missing'],
             files['tif'] + ': unsupported image format',
             'texture file not found: ' + files['udim'],
             "the node graph on input opacity can't be used on a surface that emits light",
             'thin_film_IOR (ND_ramplr_float)',
             "the material's layers have different normals"):
    if not any(want in pr for pr in problems):
        fails.append('missing problem: %s' % want)
for unwanted in ('base_color', 'thin_film_thickness', 'normal maps:'):
    if any(unwanted in pr for pr in problems):
        fails.append('reported though it works: %s' % unwanted)
if s.get('problem_count', 0) < 6:
    fails.append('problem_count %s' % s.get('problem_count'))
if 'problems, see console' not in s.get('rendererStage', ''):
    fails.append('stage line %r' % s.get('rendererStage'))
for f in fails:
    print('FAIL ' + f)
print('PASS' if not fails else 'FAIL')
sys.exit(1 if fails else 0)
