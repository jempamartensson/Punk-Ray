# Writes cubes.usda: N x N unit cubes (default 5000 as 71 x 71, cut at 5000), each its own
# mesh prim with its own transform, a ground plane and a distant light. The many-prims case
# for build timings (PERFPLAN P10.0); plain USD, runs in hython or any USD Python.
import sys
from pxr import Usd, UsdGeom, UsdLux, UsdRender, Gf, Sdf
out = sys.argv[1] if len(sys.argv) > 1 else 'cubes.usda'
n = int(sys.argv[2]) if len(sys.argv) > 2 else 5000
stage = Usd.Stage.CreateNew(out)
UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
side = int(n ** 0.5) + 1
pts = [(-.4, 0, -.4), (.4, 0, -.4), (.4, 0, .4), (-.4, 0, .4),
       (-.4, .8, -.4), (.4, .8, -.4), (.4, .8, .4), (-.4, .8, .4)]
faces = [0, 1, 2, 3, 4, 7, 6, 5, 0, 4, 5, 1, 1, 5, 6, 2, 2, 6, 7, 3, 3, 7, 4, 0]
for i in range(n):
    x, z = i % side, i // side
    m = UsdGeom.Mesh.Define(stage, f'/World/cubes/c{i}')
    m.CreatePointsAttr(pts)
    m.CreateFaceVertexCountsAttr([4] * 6)
    m.CreateFaceVertexIndicesAttr(faces)
    m.CreateSubdivisionSchemeAttr('none')
    UsdGeom.Xformable(m).AddTranslateOp().Set(Gf.Vec3d(x - side / 2, 0, z - side / 2))
g = UsdGeom.Mesh.Define(stage, '/World/ground')
s = side
g.CreatePointsAttr([(-s, 0, -s), (s, 0, -s), (s, 0, s), (-s, 0, s)])
g.CreateFaceVertexCountsAttr([4]); g.CreateFaceVertexIndicesAttr([0, 3, 2, 1])
g.CreateSubdivisionSchemeAttr('none')
l = UsdLux.DistantLight.Define(stage, '/World/sun')
l.CreateIntensityAttr(3)
UsdGeom.Xformable(l).AddRotateXYZOp().Set(Gf.Vec3f(-50, 30, 0))
UsdLux.DomeLight.Define(stage, '/World/sky').CreateIntensityAttr(0.3)
cam = UsdGeom.Camera.Define(stage, '/World/cam')
UsdGeom.Xformable(cam).AddTranslateOp().Set(Gf.Vec3d(0, side * 0.6, side * 0.9))
UsdGeom.Xformable(cam).AddRotateXYZOp().Set(Gf.Vec3f(-35, 0, 0))
rs = UsdRender.Settings.Define(stage, '/Render/cubes')
rs.CreateCameraRel().SetTargets(['/World/cam'])
rs.CreateResolutionAttr(Gf.Vec2i(640, 360))
stage.GetRootLayer().Save()
