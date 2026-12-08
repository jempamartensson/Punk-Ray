# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# Dicing camera and frozen dicing (pbrt:dicingCamera, karma:global:dicingcamera,
# pbrt:freezeDicing), in the viewport's persistent session and through husk.
#
#   hython tests/displacement/dicing_camera.py [--out DIR] [--mode cpu|cpu-wf|gpu] [--no-husk]
#
# A displaced grid (UsdPreviewSurface displacement from an image) seen by a
# render camera; a second camera (/World/dicecam) looks at it from above.
# Each step renders and reads the dicing parameters the delegate wrote
# (pbrt:exportPath): the dicing camera's world position, view, window and
# pixel size (world-space dicing). Checks:
#  - no dicing camera: the grid dices from the render camera and follows a
#    large camera move;
#  - pbrt:dicingCamera: it dices from that camera, and moving the render
#    camera changes nothing in the dicing;
#  - Karma's karma:global:dicingcamera does the same when pbrt's is empty;
#  - the render camera named as dicing camera dices exactly as no dicing
#    camera (same window and pixel size);
#  - pbrt:freezeDicing keeps the dicing through a large move; turned off, the
#    grid dices from the current camera again;
#  - a dicing camera that doesn't exist: the render camera (and a warning);
#  - husk with pbrt:dicingCamera, and with Karma's attribute, on the
#    RenderSettings prim dices from that camera.
# Exit 0 on pass.
import argparse, os, re, shutil, struct, subprocess, sys, tempfile, time
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv[:1])
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CompatibilityProfile)
QSurfaceFormat.setDefaultFormat(fmt)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Gf, Sdf, Tf, Usd, UsdGeom, UsdLux, UsdRender, UsdShade, UsdImagingGL, CameraUtil, Plug

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
ap.add_argument('--no-husk', action='store_true')
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-dicecam-')
os.makedirs(out, exist_ok=True)
W, H = 160, 120
CAM = Gf.Vec3d(0, 1.5, 4)
CAM_FAR = Gf.Vec3d(4, 1.5, 0)   # a quarter orbit: past any tolerance
DICECAM = Gf.Vec3d(0, 3, 0.5)
plugin = Plug.Registry().GetPluginWithName('hdPunkRay')
plugin_dir = os.path.dirname(plugin.path) if plugin else ''
imgtool = os.path.join(plugin_dir, 'punkray-imgtool')

# A bumpy height map for the grid.
N = 64
pfm = os.path.join(out, 'height.pfm')
with open(pfm, 'wb') as f:
    f.write(b'Pf\n%d %d\n-1\n' % (N, N))
    for y in range(N):
        f.write(struct.pack('<%df' % N, *[((x // 8 + y // 8) % 2) * 1.0 for x in range(N)]))
height = os.path.join(out, 'height.exr')
subprocess.run([imgtool, 'convert', pfm, '--outfile', height], check=True)


def look_at(xf, eye, target=Gf.Vec3d(0, 0, 0)):
    m = Gf.Matrix4d().SetLookAt(eye, target, Gf.Vec3d(0, 1, 0)).GetInverse()
    xf.ClearXformOpOrder()
    xf.AddTransformOp().Set(m)


def make_stage(path=None):
    st = Usd.Stage.CreateNew(path) if path else Usd.Stage.CreateInMemory()
    UsdGeom.SetStageUpAxis(st, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(st, '/World')
    for name, eye in (('cam', CAM), ('dicecam', DICECAM)):
        c = UsdGeom.Camera.Define(st, '/World/' + name)
        c.CreateFocalLengthAttr(35); c.CreateHorizontalApertureAttr(36)
        c.CreateVerticalApertureAttr(27)
        look_at(c, eye)
    UsdLux.DomeLight.Define(st, '/World/dome').CreateIntensityAttr(1.0)
    mesh = UsdGeom.Mesh.Define(st, '/World/grid')
    n = 4
    pts, uvs, counts, idx = [], [], [], []
    for j in range(n + 1):
        for i in range(n + 1):
            pts.append(Gf.Vec3f(-1 + 2 * i / n, 0, -1 + 2 * j / n))
            uvs.append(Gf.Vec2f(i / n, j / n))
    for j in range(n):
        for i in range(n):
            a = j * (n + 1) + i
            counts.append(4); idx += [a, a + n + 1, a + n + 2, a + 1]
    mesh.CreatePointsAttr(pts); mesh.CreateFaceVertexCountsAttr(counts)
    mesh.CreateFaceVertexIndicesAttr(idx); mesh.CreateSubdivisionSchemeAttr('none')
    mesh.CreateExtentAttr([Gf.Vec3f(-1, -0.2, -1), Gf.Vec3f(1, 0.2, 1)])
    UsdGeom.PrimvarsAPI(mesh).CreatePrimvar('st', Sdf.ValueTypeNames.TexCoord2fArray,
                                            UsdGeom.Tokens.vertex).Set(uvs)
    mat = UsdShade.Material.Define(st, '/World/mtl')
    s = UsdShade.Shader.Define(st, '/World/mtl/s'); s.CreateIdAttr('UsdPreviewSurface')
    s.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(0.6))
    rd = UsdShade.Shader.Define(st, '/World/mtl/st'); rd.CreateIdAttr('UsdPrimvarReader_float2')
    rd.CreateInput('varname', Sdf.ValueTypeNames.Token).Set('st')
    tx = UsdShade.Shader.Define(st, '/World/mtl/tex'); tx.CreateIdAttr('UsdUVTexture')
    tx.CreateInput('file', Sdf.ValueTypeNames.Asset).Set(height)
    tx.CreateInput('sourceColorSpace', Sdf.ValueTypeNames.Token).Set('raw')
    tx.CreateInput('scale', Sdf.ValueTypeNames.Float4).Set(Gf.Vec4f(0.1))
    tx.CreateInput('st', Sdf.ValueTypeNames.Float2).ConnectToSource(rd.ConnectableAPI(), 'result')
    tx.CreateOutput('r', Sdf.ValueTypeNames.Float)
    s.CreateInput('displacement', Sdf.ValueTypeNames.Float).ConnectToSource(
        tx.ConnectableAPI(), 'r')
    mat.CreateSurfaceOutput().ConnectToSource(s.ConnectableAPI(), 'surface')
    mat.CreateDisplacementOutput().ConnectToSource(s.ConnectableAPI(), 'displacement')
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)
    return st


NUM = r'[-+0-9.eE]+'


def dicing(path):
    """The grid's dicing parameters from an exported scene, or None."""
    text = open(path).read()
    line = next((l for l in text.splitlines() if 'punkraydiceposition' in l), None)
    if line is None:
        return None
    def arr(name):
        m = re.search(r'"float %s" \[([^\]]*)\]' % name, line)
        return [float(x) for x in m.group(1).split()] if m else None
    px = re.search(r'"float punkraydicepixel" (%s)' % NUM, line)
    return {'pos': arr('punkraydiceposition'), 'view': arr('punkraydiceview'),
            'window': arr('punkraydicewindow'), 'pixel': float(px.group(1)) if px else None,
            'xform': arr('punkraydicexform')}


def close(a, b, tol=1e-5):
    return all(abs(x - y) <= tol * max(1.0, abs(x), abs(y)) for x, y in zip(a, b)) and \
        len(a) == len(b)


def same_dicing(a, b, tol=1e-6):
    return a and b and all(close(a[k], b[k], tol) for k in ('pos', 'view', 'window')) and \
        abs(a['pixel'] - b['pixel']) <= tol * a['pixel']


problems = []


def expect(ok, what):
    print('  %-62s %s' % (what, 'ok' if ok else 'FAIL'))
    if not ok:
        problems.append(what)


# --- the viewport's persistent session ---------------------------------------
st = make_stage()
eng = UsdImagingGL.Engine()
eng.SetRendererPlugin('HdPunkRayRendererPlugin')
eng.SetRendererSetting('pbrt:pixelSamples', 2)
if args.mode == 'cpu-wf':
    eng.SetRendererSetting('pbrt:integratorMode', 'wavefront')
if args.mode == 'gpu':
    eng.SetRendererSetting('pbrt:device', 'gpu')
eng.SetRenderBufferSize(Gf.Vec2i(W, H))
eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)),
                                  Gf.Rect2i(Gf.Vec2i(0), W, H)))
cam = UsdGeom.Camera(st.GetPrimAtPath('/World/cam'))
eng.SetCameraPath(cam.GetPath())
step = [0]


def render(**settings):
    for k, v in settings.items():
        eng.SetRendererSetting(k, v)
    step[0] += 1
    path = os.path.join(out, 'step%02d.pbrt' % step[0])
    eng.SetRendererSetting('pbrt:exportPath', path)
    p = UsdImagingGL.RenderParams()
    t0 = time.time()
    while time.time() - t0 < 120:
        try:
            eng.Render(st.GetPseudoRoot(), p)
        except Tf.ErrorException:
            pass
        if eng.IsConverged() and os.path.exists(path):
            break
        time.sleep(0.05)
    return dicing(path) if os.path.exists(path) else None


print('viewport (%s)' % args.mode)
d0 = render()
expect(d0 is not None and close(d0['pos'], CAM), 'no dicing camera: dices from the render camera')
expect(d0 is not None and d0['xform'] is not None, 'world from object written (world-space dicing)')
look_at(cam, CAM_FAR)
d1 = render()
expect(d1 is not None and close(d1['pos'], CAM_FAR), 'a large camera move dices again from it')
dc = render(**{'pbrt:dicingCamera': '/World/dicecam'})
expect(dc is not None and close(dc['pos'], DICECAM), 'pbrt:dicingCamera dices from that camera')
look_at(cam, CAM)
d2 = render()
expect(same_dicing(dc, d2, 0), 'render camera moved: dicing unchanged')
d3 = render(**{'pbrt:dicingCamera': '', 'karma:global:dicingcamera': '/World/dicecam'})
expect(same_dicing(dc, d3, 0), "Karma's dicing camera when pbrt's is empty")
d4 = render(**{'karma:global:dicingcamera': '', 'pbrt:dicingCamera': '/World/cam'})
d5 = render(**{'pbrt:dicingCamera': ''})
expect(same_dicing(d4, d5), 'the render camera as dicing camera = no dicing camera')
d6 = render(**{'pbrt:freezeDicing': True})
look_at(cam, CAM_FAR)
d7 = render()
expect(same_dicing(d6, d7, 0) and close(d7['pos'], CAM), 'frozen: a large move keeps the dicing')
d8 = render(**{'pbrt:freezeDicing': False})
expect(d8 is not None and close(d8['pos'], CAM_FAR), 'unfrozen: dices from the current camera')
d9 = render(**{'pbrt:dicingCamera': '/World/missing'})
expect(d9 is not None and close(d9['pos'], CAM_FAR), 'missing dicing camera: the render camera')
del eng

# --- husk ----------------------------------------------------------------------
if not args.no_husk:
    print('husk')
    husk = os.path.join(os.environ.get('HFS', '/opt/hfs22.0.508'), 'bin', 'husk')
    for attr in ('pbrt:dicingCamera', 'karma:global:dicingcamera'):
        tag = attr.split(':')[0]
        usd = os.path.join(out, 'husk_%s.usda' % tag)
        hst = make_stage(usd)
        rs = UsdRender.Settings.Define(hst, '/Render/settings')
        rs.CreateCameraRel().SetTargets(['/World/cam'])
        rs.CreateResolutionAttr(Gf.Vec2i(W, H))
        prim = rs.GetPrim()
        prim.CreateAttribute(attr, Sdf.ValueTypeNames.String).Set('/World/dicecam')
        export = os.path.join(out, 'husk_%s.pbrt' % tag)
        prim.CreateAttribute('pbrt:exportPath', Sdf.ValueTypeNames.String).Set(export)
        prim.CreateAttribute('pbrt:pixelSamples', Sdf.ValueTypeNames.Int).Set(2)
        hst.Save()
        env = dict(os.environ)
        if args.mode == 'gpu':
            prim.CreateAttribute('pbrt:device', Sdf.ValueTypeNames.String).Set('gpu')
            hst.Save()
        r = subprocess.run([husk, '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/settings',
                            '-o', os.path.join(out, 'husk_%s.exr' % tag), usd],
                           capture_output=True, text=True, env=env, timeout=600)
        d = dicing(export) if os.path.exists(export) else None
        expect(r.returncode == 0 and d is not None and close(d['pos'], DICECAM),
               'husk, %s: dices from that camera' % attr)
        if r.returncode != 0:
            print(r.stdout[-2000:], r.stderr[-2000:])

print('PASS' if not problems else 'FAIL: ' + '; '.join(problems))
sys.exit(1 if problems else 0)
