# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""One scene for many tests: every shader ball of the Typhoon material scenes, and the objects of other test
scenes, each in a tray of its own.

hython make_grid.py <out dir> <material scene.usda> ... [--fit <scene.usda> ...]   ->  <out>/grid.usdc, <out>/grid.json

A material scene gives its shader ball. A scene after --fit gives everything in it but its lights and cameras,
scaled to fit the tray.

A tray is a floor and four walls that lean outwards, higher than the ball, open to an orthographic camera
straight above. One sun lights them all; there is no sky, so light that leaves a tray never comes back and no
tray lights another.
The walls lean so the camera sees them, and the light falling on them is part of the picture. grid.json names
each tray's pixel rectangle (compare_grid.py compares tray by tray).
"""
import json, math, os, sys
from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

out, args = sys.argv[1], sys.argv[2:]
nfit = len(args) - args.index('--fit') - 1 if '--fit' in args else 0
scenes = [a for a in args if a != '--fit']
nball = len(scenes) - nfit
os.makedirs(out, exist_ok=True)
FLOOR, TOP, HEIGHT = 7., 9., 14.   # half widths of the floor and of the walls' top edge; the walls' height
PITCH, TILE = 2 * TOP + 1, 128     # tray spacing (scene units), pixels per tray
cols = math.ceil(math.sqrt(len(scenes)))
rows = math.ceil(len(scenes) / cols)

stage = Usd.Stage.CreateNew(os.path.join(out, 'grid.usdc'))
UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
UsdGeom.SetStageMetersPerUnit(stage, .01)
layer = stage.GetRootLayer()
UsdGeom.Xform.Define(stage, '/Grid')
stage.SetDefaultPrim(stage.GetPrimAtPath('/Grid'))

# The trays' grey.
grey = UsdShade.Material.Define(stage, '/Grid/tray_grey')
sh = UsdShade.Shader.Define(stage, '/Grid/tray_grey/s')
sh.CreateIdAttr('UsdPreviewSurface')
sh.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(.5))
sh.CreateInput('roughness', Sdf.ValueTypeNames.Float).Set(1.)
grey.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), 'surface')


def remap(prim, table):
    """Paths that pointed into the copied scene's roots now point into the tray."""
    def move(p):
        for a, b in table:
            if p.HasPrefix(a):
                return p.ReplacePrefix(a, b)
        return p

    def arcs(path):  # references inside the scene (flattened instance prototypes)
        spec = layer.GetPrimAtPath(path) if path.IsPrimPath() else None
        if spec and spec.hasReferences:
            items = [Sdf.Reference(r.assetPath, move(r.primPath), r.layerOffset) if not r.assetPath and r.primPath else r
                     for r in spec.referenceList.GetAddedOrExplicitItems()]
            spec.referenceList.ClearEdits()
            spec.referenceList.explicitItems = items
    layer.Traverse(prim.GetPath(), arcs)
    for q in Usd.PrimRange(prim, Usd.TraverseInstanceProxies(Usd.PrimAllPrimsPredicate)):
        for rel in q.GetRelationships():
            t = rel.GetTargets()
            if t and [move(x) for x in t] != list(t):
                rel.SetTargets([move(x) for x in t])
        for attr in q.GetAttributes():
            c = attr.GetConnections()
            if c and [move(x) for x in c] != list(c):
                attr.SetConnections([move(x) for x in c])


tiles = []
for i, f in enumerate(scenes):
    fit = i >= nball
    name = os.path.splitext(os.path.basename(f))[0]
    if not fit:
        name = '%s--%s' % (os.path.basename(os.path.dirname(f)), name)
    col, row = i % cols, i // cols
    cell = '/Grid/c%02d' % i
    x, z = (col - (cols - 1) / 2) * PITCH, (row - (rows - 1) / 2) * PITCH
    UsdGeom.Xform.Define(stage, cell).AddTranslateOp().Set(Gf.Vec3d(x, 0, z))
    stage.GetPrimAtPath(cell).SetCustomDataByKey('scene', name)
    opened = Usd.Stage.Open(f)
    src = opened.Flatten()
    inside = cell
    if fit:
        # What there is to see, without lights and cameras, brought into the tray: just above the floor (on it,
        # two surfaces in one place, the renderers disagree about which is hit), in the middle. The size goes by
        # the objects; a ground plane wider than the tray's floor is left out below, the floor takes its place.
        box, grounds = Gf.Range3d(), []
        cache = UsdGeom.BBoxCache(Usd.TimeCode(1), ['default', 'render'])
        for q in opened.Traverse():
            if q.IsA(UsdGeom.Boundable) and not q.HasAPI(UsdLux.LightAPI) and not q.IsA(UsdGeom.Camera):
                b = cache.ComputeWorldBound(q).ComputeAlignedRange()
                if b.IsEmpty():
                    continue
                if b.GetSize()[1] < 1e-3 * max(b.GetSize()[0], b.GetSize()[2]):
                    grounds.append((q.GetPath(), b))
                else:
                    box.UnionWith(b)
        if box.IsEmpty():
            for _, b in grounds:
                box.UnionWith(b)
            grounds = []
        size, mid = box.GetSize(), box.GetMidpoint()
        k = min(1.5 * FLOOR / max(size[0], size[2], 1e-6), .7 * HEIGHT / max(size[1], 1e-6))
        wide = [q for q, b in grounds if k * max(abs(b.GetMin()[0] - mid[0]), abs(b.GetMax()[0] - mid[0]),
                                                 abs(b.GetMin()[2] - mid[2]), abs(b.GetMax()[2] - mid[2])) > .95 * FLOOR]
        inside = cell + '/fit'
        xf = UsdGeom.Xform.Define(stage, inside)
        xf.AddTranslateOp(opSuffix='lift').Set(Gf.Vec3d(0, .05, 0))
        xf.AddScaleOp().Set(Gf.Vec3f(k))
        xf.AddTranslateOp().Set(Gf.Vec3d(-mid[0], -box.GetMin()[1], -mid[2]))
    table = []
    for root in src.rootPrims:
        if root.name == 'Render':
            continue
        dst = Sdf.Path(inside).AppendChild(root.name)
        Sdf.CopySpec(src, root.path, layer, dst)
        table.append((root.path, dst))
    remap(stage.GetPrimAtPath(cell), table)
    if fit:
        for q in wide:
            stage.GetPrimAtPath(inside + q.pathString).SetActive(False)
        for q in list(Usd.PrimRange(stage.GetPrimAtPath(inside))):
            if q.HasAPI(UsdLux.LightAPI) or q.IsA(UsdGeom.Camera) or q.GetTypeName().startswith('Render'):
                q.SetActive(False)
    else:
        # Only the ball stays: the scene's own room, lights and camera go.
        scene = stage.GetPrimAtPath(cell + '/standard_shader_ball_scene')
        for child in scene.GetChildren():
            if child.GetName() not in ('shader_ball', 'materials'):
                child.SetActive(False)
    # The tray: floor and four leaning walls, facing inwards and up.
    f0, t0, h = FLOOR, TOP, HEIGHT
    pts = [(-f0, 0, -f0), (f0, 0, -f0), (f0, 0, f0), (-f0, 0, f0), (-t0, h, -t0), (t0, h, -t0), (t0, h, t0), (-t0, h, t0)]
    tray = UsdGeom.Mesh.Define(stage, cell + '/tray')
    tray.CreatePointsAttr([Gf.Vec3f(*p) for p in pts])
    tray.CreateFaceVertexCountsAttr([4] * 5)
    tray.CreateFaceVertexIndicesAttr([0, 3, 2, 1, 0, 1, 5, 4, 1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7])
    tray.CreateSubdivisionSchemeAttr('none')
    tray.CreateDoubleSidedAttr(True)
    UsdShade.MaterialBindingAPI.Apply(tray.GetPrim()).Bind(grey)
    tiles.append(dict(name=name, x=col * TILE, y=row * TILE, w=TILE, h=TILE))

# One sun for all trays, leaning so the walls shade part of each floor. (A light per tray made the picture
# noisy: every point has to find its own among them.)
sun = UsdLux.DistantLight.Define(stage, '/Grid/sun')
sun.CreateIntensityAttr(3)
sun.CreateNormalizeAttr(True)  # (the light arriving doesn't depend on the angle)
sun.CreateAngleAttr(20)        # (wide: sharp sun through glass is noise, not a test)
xf = UsdGeom.Xformable(sun)
xf.AddRotateYOp().Set(35)
xf.AddRotateXOp().Set(-65)

# The camera: straight down, one TILE of pixels per tray.
W, H = cols * PITCH, rows * PITCH
cam = UsdGeom.Camera.Define(stage, '/cameras/camera1')
cam.CreateProjectionAttr('orthographic')
cam.CreateHorizontalApertureAttr(W * 10)  # (tenths of a scene unit)
cam.CreateVerticalApertureAttr(H * 10)
cam.CreateClippingRangeAttr(Gf.Vec2f(1, 1000))
cam.CreateShutterOpenAttr(0)   # (open for a frame: the trays with moving things are blurred, as in their scenes)
cam.CreateShutterCloseAttr(1)
xf = UsdGeom.Xformable(cam)
xf.AddTranslateOp().Set(Gf.Vec3d(0, 200, 0))
xf.AddRotateXOp().Set(-90)
rs = stage.DefinePrim('/Render/RenderSettings', 'RenderSettings')
rs.CreateAttribute('resolution', Sdf.ValueTypeNames.Int2).Set(Gf.Vec2i(cols * TILE, rows * TILE))
rs.CreateRelationship('camera').SetTargets(['/cameras/camera1'])
layer.Save()
json.dump(dict(cols=cols, rows=rows, tile=TILE, tiles=tiles), open(os.path.join(out, 'grid.json'), 'w'), indent=1)
print('%d trays, %d x %d, %d x %d pixels' % (len(tiles), cols, rows, cols * TILE, rows * TILE))
