# Live-viewport edits test (P1 hardening; run from a 123.py startup script as
# vp_test.py, see docs/BUILD_NOTES.md and CLAUDE.md "Live-viewport test").
# Builds a scene whose time samples hold one edit kind per range of frames:
#   1-12 the sun turns (a light drag), 13-24 a material's color changes,
#   25-36 a cube moves, 37-48 a mesh deforms (points),
# switches the viewer to $VPT_RENDERER at frame $VPE_START (default 1), waits
# $VPT_WAIT seconds, then steps one frame every $VPE_STEP ms (default 300: most
# renders are interrupted) up to frame 48, waits $VPT_WAIT again and
# flipbooks frame 48 to $VPT_OUT. With VPE_START=48 there is no scrubbing:
# compare that flipbook (a cold render of frame 48) with the scrubbed one.
# Logs to $VPT_OUT.log: each step's frame and the pbrt processes (children of
# Houdini) seen, and at the end "pbrt pids: ..." (one, plus the GPU's spare).
import hou, os, subprocess
from PySide6 import QtCore

OUT = os.environ["VPT_OUT"]
RENDERER = os.environ.get("VPT_RENDERER", "Punk Ray")
WAIT = int(os.environ.get("VPT_WAIT", "30"))
START = int(os.environ.get("VPE_START", "1"))
STEP = int(os.environ.get("VPE_STEP", "300"))
pids = set()


def log(*a):
    with open(OUT + ".log", "a") as f:
        f.write(" ".join(str(x) for x in a) + "\n")


SCENE = """
import math
from pxr import UsdGeom, UsdLux, UsdShade, Sdf, Gf, Vt
stage = hou.pwd().editableStage()
def mtl(path, col):
    m = UsdShade.Material.Define(stage, path)
    s = UsdShade.Shader.Define(stage, path + '/surf'); s.CreateIdAttr('UsdPreviewSurface')
    m.CreateSurfaceOutput().ConnectToSource(s.ConnectableAPI(), 'surface')
    s.CreateInput('roughness', Sdf.ValueTypeNames.Float).Set(0.4)
    c = s.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f)
    c.Set(Gf.Vec3f(*col))
    return m, c
red, redColor = mtl('/mtl/red', (0.8, 0.1, 0.1))
grey, _ = mtl('/mtl/grey', (0.5, 0.5, 0.5))
for f in range(13, 25):
    t = (f - 13) / 11.0
    redColor.Set(Gf.Vec3f(0.8 - 0.7 * t, 0.1 + 0.6 * t, 0.1 + 0.3 * t), f)
s = UsdGeom.Sphere.Define(stage, '/geo/sphere'); s.CreateRadiusAttr(0.8)
UsdShade.MaterialBindingAPI.Apply(s.GetPrim()).Bind(red)
g = UsdGeom.Cube.Define(stage, '/geo/ground'); g.CreateSizeAttr(1.0)
x = UsdGeom.Xformable(g); x.AddTranslateOp().Set(Gf.Vec3d(0, -0.85, 0)); x.AddScaleOp().Set(Gf.Vec3f(8, 0.1, 8))
UsdShade.MaterialBindingAPI.Apply(g.GetPrim()).Bind(grey)
c = UsdGeom.Cube.Define(stage, '/geo/mover'); c.CreateSizeAttr(0.5)
t = UsdGeom.Xformable(c).AddTranslateOp()
for f in range(25, 37):
    t.Set(Gf.Vec3d(1.6, -0.55, -0.5 + 1.2 * (f - 25) / 11.0), f)
UsdShade.MaterialBindingAPI.Apply(c.GetPrim()).Bind(red)
n = 16
m = UsdGeom.Mesh.Define(stage, '/geo/flag')
m.CreateFaceVertexCountsAttr([4] * n * n)
m.CreateFaceVertexIndicesAttr([j * (n + 1) + i + d for j in range(n) for i in range(n) for d in (0, 1, n + 2, n + 1)])
pa = m.CreatePointsAttr()
base = [(-2.6 + 1.2 * i / n, -0.7 + 1.4 * j / n, -1.0) for j in range(n + 1) for i in range(n + 1)]
for f in range(37, 49):
    ph = 0.5 * (f - 37)
    pa.Set(Vt.Vec3fArray([Gf.Vec3f(p[0], p[1], p[2] + 0.2 * math.sin(3 * p[0] + ph)) for p in base]), f)
m.CreateExtentAttr([(-2.6, -0.7, -1.3), (-1.4, 0.7, -0.7)])
UsdShade.MaterialBindingAPI.Apply(m.GetPrim()).Bind(grey)
l = UsdLux.DistantLight.Define(stage, '/lights/sun'); l.CreateIntensityAttr(3.0)
r = UsdGeom.Xformable(l).AddRotateXYZOp()
for f in range(1, 13):
    r.Set(Gf.Vec3f(-50, 30 + 8 * (f - 1), 0), f)
d = UsdLux.DomeLight.Define(stage, '/lights/dome'); d.CreateIntensityAttr(0.3)
"""


def children():
    me = str(os.getpid())
    out = subprocess.run(["pgrep", "-a", "-P", me], capture_output=True, text=True).stdout
    return [l.split()[0] for l in out.splitlines() if "punkray" in l]


def setup():
    try:
        stage = hou.node("/stage")
        py = stage.createNode("pythonscript", "scene")
        py.parm("python").set(SCENE)
        py.setDisplayFlag(True)
        try:
            py.cook(force=True)
        except hou.OperationFailed:
            pass
        if py.errors():  # (a failed scene LOP left the viewport empty)
            log("scene LOP failed:", py.errors())
            hou.exit(1, suppress_save_prompt=True)
        hou.playbar.setFrameRange(1, 48)
        hou.playbar.setPlaybackRange(1, 48)
        hou.setFrame(START)
        desk = hou.ui.desktop("Solaris")
        if desk:
            desk.setAsCurrent()
        sv = hou.ui.paneTabOfType(hou.paneTabType.SceneViewer)
        sv.setPwd(stage)
        sv.setHydraRenderer(RENDERER)
        log("current", sv.currentHydraRenderer())
        sv.curViewport().frameAll()
        QtCore.QTimer.singleShot(WAIT * 1000, step)
    except Exception:
        import traceback
        log(traceback.format_exc())
        hou.exit(1, suppress_save_prompt=True)


def step():
    try:
        f = int(hou.frame())
        kids = children()
        pids.update(kids)
        log("frame", f, "pbrt", ",".join(kids))
        if f < 48:
            hou.setFrame(f + 1)
            QtCore.QTimer.singleShot(STEP, step)
        else:
            QtCore.QTimer.singleShot(WAIT * 1000, grab)
    except Exception:
        import traceback
        log(traceback.format_exc())
        hou.exit(1, suppress_save_prompt=True)


def grab():
    try:
        pids.update(children())
        log("pbrt pids:", " ".join(sorted(pids)))
        sv = hou.ui.paneTabOfType(hou.paneTabType.SceneViewer)
        s = sv.flipbookSettings().stash()
        s.output(OUT)
        s.frameRange((48, 48))
        s.outputToMPlay(False)
        sv.flipbook(sv.curViewport(), s)
        log("flipbook done")
    except Exception:
        import traceback
        log(traceback.format_exc())
    hou.exit(0, suppress_save_prompt=True)


QtCore.QTimer.singleShot(5000, setup)
