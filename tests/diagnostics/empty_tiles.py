# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# FIX.md 2: tiles that are zero in a channel arrive in the delegate.
#
#   hython tests/diagnostics/empty_tiles.py [--out DIR] [--mode cpu|cpu-wf|gpu]
#
# pbrt streams the image in 128x128 tiles and left out the ones that were still
# all zero, while the delegate starts coverage, depth and the ids at other values.
# 640x480, so most tiles are empty:
# - a small ball in the middle: alpha and Af are 0 in the corners, 1 on the ball,
#   without a dome, and with one the camera doesn't see;
# - nothing in view: alpha and Af are 0 everywhere;
# - the ball behind an instanced wall that fills the image: alpha is 1, and instance
#   id 0 is in every pixel.
import argparse, os, subprocess, sys, tempfile
import numpy as np
import OpenImageIO as oiio
from pxr import Usd, UsdGeom, UsdLux, UsdRender, Gf, Sdf

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-empty-tiles-')
os.makedirs(out, exist_ok=True)
S, I = Sdf.ValueTypeNames.String, Sdf.ValueTypeNames.Int
VARS = {'C': ('color4f', 'C'), 'Af': ('float', 'Af'), 'instanceId': ('int', 'instanceId')}


def render(name, ball=True, dome=False, wall=False):
    path, exr = os.path.join(out, name + '.usda'), os.path.join(out, name + '.exr')
    for f in (path, exr):
        if os.path.exists(f):
            os.unlink(f)
    st = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(st, 'Y')
    if wall:
        inst = UsdGeom.PointInstancer.Define(st, '/World/walls')
        inst.CreatePrototypesRel().SetTargets(['/World/walls/wall'])
        inst.CreateProtoIndicesAttr([0])
        inst.CreatePositionsAttr([(0, 0, 0)])
        w = UsdGeom.Mesh.Define(st, '/World/walls/wall')
        w.CreatePointsAttr([(-9, -9, 2), (9, -9, 2), (9, 9, 2), (-9, 9, 2)])
        w.CreateFaceVertexCountsAttr([4])
        w.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
        w.CreateSubdivisionSchemeAttr('none')
    if ball:
        UsdGeom.Sphere.Define(st, '/World/ball').CreateRadiusAttr(0.4)
    else:
        UsdGeom.XformCommonAPI(UsdGeom.Sphere.Define(st, '/World/ball')).SetTranslate((0, 0, 40))
    UsdLux.DistantLight.Define(st, '/World/sun').CreateIntensityAttr(2)
    if dome:
        d = UsdLux.DomeLight.Define(st, '/World/dome')
        d.GetPrim().CreateAttribute('primvars:arnold:camera', I, custom=True).Set(0)
        d.GetPrim().CreateAttribute('karma:light:renderlightgeo', Sdf.ValueTypeNames.Bool).Set(False)
    cam = UsdGeom.Camera.Define(st, '/World/cam')
    cam.CreateFocalLengthAttr(35)
    cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 8))
    rs = UsdRender.Settings.Define(st, '/Render/settings')
    rs.GetCameraRel().SetTargets(['/World/cam'])
    rs.GetResolutionAttr().Set(Gf.Vec2i(640, 480))
    rs.GetPrim().CreateAttribute('pbrt:pixelSamples', I).Set(4)
    if args.mode == 'cpu-wf':
        rs.GetPrim().CreateAttribute('pbrt:integratorMode', S).Set('wavefront')
    if args.mode == 'gpu':
        rs.GetPrim().CreateAttribute('pbrt:device', S).Set('gpu')
    prod = UsdRender.Product.Define(st, '/Render/product')
    prod.GetProductNameAttr().Set(exr)
    rs.GetProductsRel().SetTargets([prod.GetPath()])
    for n, (dtype, source) in VARS.items():
        v = UsdRender.Var.Define(st, '/Render/vars/' + n)
        v.GetDataTypeAttr().Set(dtype)
        v.GetSourceNameAttr().Set(source)
        v.GetSourceTypeAttr().Set('raw')
        v.GetPrim().CreateAttribute('driver:parameters:aov:name', S, custom=True).Set(n)
        prod.GetOrderedVarsRel().AddTarget(v.GetPath())
    st.GetRootLayer().Save()
    r = subprocess.run(['husk', '-V1', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/settings',
                        path], capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(exr):
        sys.exit('husk failed:\n' + r.stdout + r.stderr)
    parts, inp, i = {}, oiio.ImageInput.open(exr), 0
    while inp.seek_subimage(i, 0):
        parts[inp.spec().getattribute('name')] = inp.read_image(oiio.FLOAT)
        i += 1
    inp.close()
    return parts['C'][..., 3], parts['Af'][..., 0], parts['instanceId'][..., 0]


fails = []


def check(what, ok, got):
    print('%-4s %s (%s)' % ('ok' if ok else 'FAIL', what, got))
    if not ok:
        fails.append(what)


far = np.ones((480, 640), bool)
far[160:320, 220:420] = False  # well outside the ball
for name, dome in (('ball', False), ('ball_dome', True)):
    a, af, ids = render(name, dome=dome)
    for what, x in (('alpha', a), ('Af', af)):
        check('%s: %s is 0 beside the ball, 1 on it' % (name, what),
              x[far].max() == 0 and x[235:245, 315:325].min() > 0.999,
              'largest beside it %.3g, smallest on it %.3g' % (x[far].max(), x[235:245, 315:325].min()))
a, af, ids = render('nothing', ball=False)
check('nothing in view: alpha and Af are 0', a.max() == 0 and af.max() == 0,
      'largest %.3g, %.3g' % (a.max(), af.max()))
a, af, ids = render('wall', wall=True)
check('wall: alpha and Af are 1', a.min() > 0.999 and af.min() > 0.999,
      'smallest %.3g, %.3g' % (a.min(), af.min()))
check('wall: instance id 0 everywhere', ids.min() == ids.max() == 0, 'ids %g to %g' % (ids.min(), ids.max()))
print('empty_tiles %s: %s' % (args.mode, '%d failed' % len(fails) if fails else 'all passed'))
sys.exit(1 if fails else 0)
