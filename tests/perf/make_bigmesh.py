# Writes bigmesh.usda: one wavy grid of 2 x N x N triangles (default N 2000: 8M triangles),
# a distant light and a dome. The big-single-mesh case for build timings (PERFPLAN P10.0).
import math, sys
from pxr import Usd, UsdGeom, UsdLux, UsdRender, Gf, Vt
out = sys.argv[1] if len(sys.argv) > 1 else 'bigmesh.usda'
n = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
stage = Usd.Stage.CreateNew(out)
UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
pts = Vt.Vec3fArray((n + 1) * (n + 1))
for j in range(n + 1):
    for i in range(n + 1):
        x, z = i / n * 20 - 10, j / n * 20 - 10
        pts[j * (n + 1) + i] = Gf.Vec3f(x, 0.3 * math.sin(3 * x) * math.cos(2 * z), z)
idx = Vt.IntArray(4 * n * n)
k = 0
for j in range(n):
    for i in range(n):
        a = j * (n + 1) + i
        idx[k:k + 4] = [a, a + n + 1, a + n + 2, a + 1]
        k += 4
m = UsdGeom.Mesh.Define(stage, '/World/grid')
m.CreatePointsAttr(pts)
m.CreateFaceVertexCountsAttr(Vt.IntArray(n * n, 4))
m.CreateFaceVertexIndicesAttr(idx)
m.CreateSubdivisionSchemeAttr('none')
l = UsdLux.DistantLight.Define(stage, '/World/sun')
l.CreateIntensityAttr(3)
UsdGeom.Xformable(l).AddRotateXYZOp().Set(Gf.Vec3f(-50, 30, 0))
UsdLux.DomeLight.Define(stage, '/World/sky').CreateIntensityAttr(0.3)
cam = UsdGeom.Camera.Define(stage, '/World/cam')
UsdGeom.Xformable(cam).AddTranslateOp().Set(Gf.Vec3d(0, 8, 14))
UsdGeom.Xformable(cam).AddRotateXYZOp().Set(Gf.Vec3f(-30, 0, 0))
rs = UsdRender.Settings.Define(stage, '/Render/bigmesh')
rs.CreateCameraRel().SetTargets(['/World/cam'])
rs.CreateResolutionAttr(Gf.Vec2i(640, 360))
stage.GetRootLayer().Save()
