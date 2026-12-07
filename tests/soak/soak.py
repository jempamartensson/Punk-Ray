# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
#
# P1 hardening: a long live session of mixed edits through Hydra (headless
# UsdImagingGL, as tests/restart/restart_timing.py), checked as it goes.
#
#   hython soak.py OUTDIR [key=value ...]        (renderer settings, e.g. pbrt:device=gpu)
#
# Environment:
#   SOAK_EDITS=n     edits (default 300); SOAK_HOURS=h stops after h hours instead
#   SOAK_SEED=s      the random sequence of edits (default 1)
#   SOAK_CHECK=k     every k edits the converged image is compared with a cold render
#                    of the same stage (a new hython process; default 25, 0: never)
#   SOAK_SPP=n       pbrt:pixelSamples (default 4)
#   SOAK_KINDS=a,b   only these edit kinds (light_intensity, deform, ...)
#   PUNKRAY_TMPDIR   must be set (the film images are read from there)
#
# The scene is built here (no assets): a ground, a deforming grid, spheres with
# four materials, a moving cube, 60 curves, a point instancer, a distant, a
# sphere, a rect and a dome light. Each edit is one of: light intensity, color
# or move; material color, roughness or binding; a transform; mesh, curve or
# instancer points; camera orbit; visibility; a prim added or removed; a
# render setting; and an "interrupt" (an edit while a render runs, then
# another). Each is rendered until converged.
#
# OUTDIR/soak.csv: per edit its kind, seconds to converge, pbrt's RSS (the
# punkray child, or this process with PUNKRAY_IN_PROCESS=1), the GPU's VRAM
# and GTT use (whole system), and pbrt's pid (a new one is a restart).
# OUTDIR/checks.csv: per check the mean relative difference, the share of
# pixels that differ by more than 10% and the largest difference. The script
# exits 1 when a check fails (SOAK_TOL, default 0.01 for the mean relative
# difference) or a render doesn't converge in 300 s.
import sys, os, time, math, random, json, glob, subprocess, csv, hashlib
from PySide6.QtGui import QGuiApplication, QOpenGLContext, QOffscreenSurface, QSurfaceFormat
app = QGuiApplication(sys.argv)
fmt = QSurfaceFormat(); fmt.setVersion(4, 6); fmt.setProfile(QSurfaceFormat.CoreProfile)
ctx = QOpenGLContext(); ctx.setFormat(fmt); assert ctx.create()
surf = QOffscreenSurface(); surf.setFormat(ctx.format()); surf.create(); assert ctx.makeCurrent(surf)
from pxr import Usd, UsdGeom, UsdLux, UsdShade, UsdImagingGL, Gf, Tf, Vt, Sdf, CameraUtil
import numpy as np

W, H = 320, 200


def parse(v):
    if v in ('true', 'false'): return v == 'true'
    for f in (int, float):
        try: return f(v)
        except ValueError: pass
    return v


def make_engine(settings):
    prm = UsdImagingGL.Engine.Parameters()
    prm.rendererPluginId = 'HdPunkRayRendererPlugin'
    eng = UsdImagingGL.Engine(prm)
    for k, v in settings.items():
        eng.SetRendererSetting(k, v)
    eng.SetRenderBufferSize(Gf.Vec2i(W, H))
    eng.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)),
                                      Gf.Rect2i(Gf.Vec2i(0), W, H)))
    return eng


def converge(eng, stage, timeout=300):
    params = UsdImagingGL.RenderParams()
    t = time.time()
    while True:
        try:
            eng.Render(stage.GetPseudoRoot(), params)
        except Tf.ErrorException:
            pass
        if eng.IsConverged():
            return time.time() - t
        if time.time() - t > timeout:
            return None
        time.sleep(0.01)


def newest_film():
    files = glob.glob(os.path.join(os.environ['PUNKRAY_TMPDIR'], 'punkray-%d-*' % os.getpid(), 'render_*.pfm'))
    return max(files, key=os.path.getmtime) if files else None


def read_pfm(path):
    with open(path, 'rb') as f:
        kind = f.readline().strip()
        w, h = map(int, f.readline().split())
        scale = float(f.readline())
        data = np.frombuffer(f.read(), dtype='<f4' if scale < 0 else '>f4')
    return data.reshape(h, w, 3 if kind == b'PF' else 1)


def camera(angle, c, r):
    a = math.radians(angle)
    eye = c + Gf.Vec3d(r * (0.5 * math.cos(a) - 0.8 * math.sin(a)), 0.45 * r,
                       r * (0.5 * math.sin(a) + 0.8 * math.cos(a)))
    view = Gf.Matrix4d().SetLookAt(eye, c, Gf.Vec3d(0, 1, 0))
    fr = Gf.Frustum(); fr.SetPerspective(40, W / H, 0.05, 500)
    return view, fr.ComputeProjectionMatrix()


# A cold render: `hython soak.py --cold stage.usda cam.json out.pfm`.
if len(sys.argv) > 1 and sys.argv[1] == '--cold':
    stage = Usd.Stage.Open(sys.argv[2])
    cfg = json.load(open(sys.argv[3]))
    eng = make_engine(cfg['settings'])
    eng.SetCameraState(Gf.Matrix4d(cfg['view']), Gf.Matrix4d(cfg['proj']))
    if converge(eng, stage) is None:
        sys.exit('cold render did not converge')
    import shutil
    shutil.copy(newest_film(), sys.argv[4])
    os._exit(0)  # (Houdini's exit can crash after Hydra; the image is written)


def build(stage):
    UsdGeom.Xform.Define(stage, '/World')
    mats = []
    for i, (col, rough, metal) in enumerate([((0.8, 0.2, 0.1), 0.4, 0.0), ((0.2, 0.5, 0.8), 0.2, 0.0),
                                             ((0.9, 0.8, 0.5), 0.3, 1.0), ((0.6, 0.6, 0.6), 0.8, 0.0)]):
        m = UsdShade.Material.Define(stage, '/World/mtl/m%d' % i)
        s = UsdShade.Shader.Define(stage, '/World/mtl/m%d/surf' % i)
        s.CreateIdAttr('UsdPreviewSurface')
        s.CreateInput('diffuseColor', Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*col))
        s.CreateInput('roughness', Sdf.ValueTypeNames.Float).Set(rough)
        s.CreateInput('metallic', Sdf.ValueTypeNames.Float).Set(metal)
        m.CreateSurfaceOutput().ConnectToSource(s.ConnectableAPI(), 'surface')
        mats.append(m)
    def quad(path, size, y):
        g = UsdGeom.Mesh.Define(stage, path)
        s = size
        g.CreatePointsAttr([(-s, y, -s), (s, y, -s), (s, y, s), (-s, y, s)])
        g.CreateFaceVertexCountsAttr([4]); g.CreateFaceVertexIndicesAttr([0, 3, 2, 1])
        g.CreateExtentAttr([(-s, y, -s), (s, y, s)])
        return g
    UsdShade.MaterialBindingAPI.Apply(quad('/World/ground', 6, 0).GetPrim()).Bind(mats[3])
    # A grid to deform: 24 x 24 quads.
    n = 24
    g = UsdGeom.Mesh.Define(stage, '/World/grid')
    pts = [(-2.5 + 1.5 * i / n, 0.5 + 1.5 * j / n, -1.0) for j in range(n + 1) for i in range(n + 1)]
    g.CreatePointsAttr(pts)
    g.CreateFaceVertexCountsAttr([4] * n * n)
    g.CreateFaceVertexIndicesAttr([j * (n + 1) + i + d for j in range(n) for i in range(n)
                                   for d in (0, 1, n + 2, n + 1)])
    g.CreateExtentAttr([(-2.5, 0.4, -1.6), (-1.0, 2.1, -0.4)])
    UsdShade.MaterialBindingAPI.Apply(g.GetPrim()).Bind(mats[1])
    for i in range(4):
        s = UsdGeom.Sphere.Define(stage, '/World/ball%d' % i)
        s.CreateRadiusAttr(0.4)
        UsdGeom.Xformable(s).AddTranslateOp().Set(Gf.Vec3d(-1 + 0.9 * i, 0.4, 1.0))
        UsdShade.MaterialBindingAPI.Apply(s.GetPrim()).Bind(mats[i % 3])
    c = UsdGeom.Cube.Define(stage, '/World/mover')
    c.CreateSizeAttr(0.6)
    x = UsdGeom.Xformable(c)
    x.AddTranslateOp().Set(Gf.Vec3d(1.8, 0.3, -0.5)); x.AddRotateYOp().Set(20.0)
    UsdShade.MaterialBindingAPI.Apply(c.GetPrim()).Bind(mats[0])
    cv = UsdGeom.BasisCurves.Define(stage, '/World/hair')
    cv.CreateTypeAttr('linear')
    cpts = []
    for k in range(60):
        bx, bz = 0.5 + 0.08 * (k % 10), -1.2 + 0.08 * (k // 10)
        cpts += [(bx, 0, bz), (bx + 0.02, 0.3, bz), (bx - 0.02, 0.6, bz + 0.03), (bx, 0.9, bz)]
    cv.CreatePointsAttr(cpts); cv.CreateCurveVertexCountsAttr([4] * 60)
    cv.CreateWidthsAttr([0.02]); cv.SetWidthsInterpolation('constant')
    cv.CreateExtentAttr([(0.4, 0, -1.3), (1.4, 1.0, -0.6)])
    inst = UsdGeom.PointInstancer.Define(stage, '/World/inst')
    proto = UsdGeom.Cube.Define(stage, '/World/inst/protos/box')
    proto.CreateSizeAttr(0.15)
    inst.CreatePrototypesRel().AddTarget(proto.GetPath())
    inst.CreateProtoIndicesAttr([0] * 30)
    inst.CreatePositionsAttr([(-2.5 + 0.17 * k, 0.08, 2.2) for k in range(30)])
    sun = UsdLux.DistantLight.Define(stage, '/World/lights/sun')
    sun.CreateIntensityAttr(2.0); sun.CreateAngleAttr(1.0)
    UsdGeom.Xformable(sun).AddRotateXYZOp().Set(Gf.Vec3f(-50, 30, 0))
    b = UsdLux.SphereLight.Define(stage, '/World/lights/bulb')
    b.CreateIntensityAttr(30.0); b.CreateRadiusAttr(0.15); b.CreateColorAttr(Gf.Vec3f(1, 0.8, 0.6))
    UsdGeom.Xformable(b).AddTranslateOp().Set(Gf.Vec3d(0.5, 1.6, 0.5))
    p = UsdLux.RectLight.Define(stage, '/World/lights/panel')
    p.CreateIntensityAttr(8.0); p.CreateWidthAttr(1.0); p.CreateHeightAttr(0.5)
    UsdGeom.Xformable(p).AddTranslateOp().Set(Gf.Vec3d(-1.5, 2.5, 1.5))
    UsdGeom.Xformable(p).AddRotateXOp().Set(-70.0)
    d = UsdLux.DomeLight.Define(stage, '/World/lights/dome')
    d.CreateIntensityAttr(0.3); d.CreateColorAttr(Gf.Vec3f(0.7, 0.8, 1.0))
    return mats


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    assert os.environ.get('PUNKRAY_TMPDIR'), 'set PUNKRAY_TMPDIR'
    rng = random.Random(int(os.environ.get('SOAK_SEED', '1')))
    edits = int(os.environ.get('SOAK_EDITS', '300'))
    hours = float(os.environ.get('SOAK_HOURS', '0'))
    every = int(os.environ.get('SOAK_CHECK', '25'))
    tol = float(os.environ.get('SOAK_TOL', '0.01'))
    settings = {'pbrt:pixelSamples': int(os.environ.get('SOAK_SPP', '4'))}
    for kv in sys.argv[2:]:
        k, v = kv.split('=', 1)
        settings[k] = parse(v)
    inproc = os.environ.get('PUNKRAY_IN_PROCESS', '0') not in ('', '0')

    stage = Usd.Stage.CreateInMemory()
    mats = build(stage)
    eng = make_engine(settings)
    c, r = Gf.Vec3d(0, 0.6, 0), 6.0
    cam = {'angle': 0.0}
    eng.SetCameraState(*camera(0, c, r))

    exe_name = os.path.basename(os.environ.get('PUNKRAY_EXECUTABLE', 'punkray-hip' if
                                str(settings.get('pbrt:device', os.environ.get('PUNKRAY_DEVICE', ''))) == 'gpu'
                                else 'punkray'))[:15]

    def pbrt_pid():
        if inproc: return os.getpid()
        p = subprocess.run(['pgrep', '-n', '-P', str(os.getpid()), '-x', exe_name],
                           capture_output=True, text=True).stdout.split()
        return int(p[0]) if p else -1

    def rss(pid):
        try:
            for l in open('/proc/%d/status' % pid):
                if l.startswith('VmRSS'): return int(l.split()[1]) // 1024
        except OSError:
            pass
        return -1

    def gpu_mem():
        def rd(n):
            v = glob.glob('/sys/class/drm/card*/device/' + n)
            try: return int(open(v[0]).read()) // (1 << 20) if v else -1
            except OSError: return -1
        return rd('mem_info_vram_used'), rd('mem_info_gtt_used')

    S = lambda path: stage.GetPrimAtPath(path)
    lights = ['/World/lights/sun', '/World/lights/bulb', '/World/lights/panel', '/World/lights/dome']
    grid = UsdGeom.Mesh(S('/World/grid')).GetPointsAttr()
    grid0 = grid.Get()
    hair = UsdGeom.BasisCurves(S('/World/hair')).GetPointsAttr()
    hair0 = hair.Get()
    ipos = UsdGeom.PointInstancer(S('/World/inst')).GetPositionsAttr()
    ipos0 = ipos.Get()
    extras = []
    state = {'n_extra': 0}

    def e_light_intensity():
        a = UsdLux.LightAPI(S(rng.choice(lights))).GetIntensityAttr()
        a.Set(max(0.05, min(100.0, a.Get() * rng.uniform(0.6, 1.6))))
    def e_light_color():
        UsdLux.LightAPI(S(rng.choice(lights))).GetColorAttr().Set(
            Gf.Vec3f(rng.uniform(0.5, 1), rng.uniform(0.5, 1), rng.uniform(0.5, 1)))
    def e_light_move():
        p = S(rng.choice(lights[1:3]))
        op = UsdGeom.Xformable(p).GetOrderedXformOps()[0]
        op.Set(Gf.Vec3d(rng.uniform(-2, 2), rng.uniform(1.2, 3), rng.uniform(-1, 2)))
    def e_mtl_color():
        s = UsdShade.Shader(S(rng.choice(mats).GetPath().AppendChild('surf')))
        s.GetInput('diffuseColor').Set(Gf.Vec3f(rng.random(), rng.random(), rng.random()))
    def e_mtl_rough():
        s = UsdShade.Shader(S(rng.choice(mats).GetPath().AppendChild('surf')))
        s.GetInput('roughness').Set(rng.uniform(0.05, 0.9))
    def e_mtl_bind():
        UsdShade.MaterialBindingAPI(S('/World/ball%d' % rng.randrange(4))).Bind(rng.choice(mats))
    def e_xform():
        ops = UsdGeom.Xformable(S('/World/mover')).GetOrderedXformOps()
        ops[0].Set(Gf.Vec3d(rng.uniform(1.2, 2.4), 0.3, rng.uniform(-1.2, 0.5)))
        ops[1].Set(rng.uniform(0, 90))
    def e_deform():
        ph = rng.uniform(0, 6.3)
        grid.Set(Vt.Vec3fArray([Gf.Vec3f(p[0], p[1], p[2] + 0.15 * math.sin(3 * p[0] + 2 * p[1] + ph))
                                for p in grid0]))
    def e_curves():
        a = rng.uniform(-0.1, 0.1)
        hair.Set(Vt.Vec3fArray([Gf.Vec3f(p[0] + a * p[1] * p[1], p[1], p[2]) for p in hair0]))
    def e_instancer():
        ipos.Set(Vt.Vec3fArray([Gf.Vec3f(p[0], p[1], p[2] + rng.uniform(-0.2, 0.2)) for p in ipos0]))
    def e_camera():
        cam['angle'] += rng.uniform(-25, 25)
        eng.SetCameraState(*camera(cam['angle'], c, r))
    def e_visibility():
        im = UsdGeom.Imageable(S('/World/ball%d' % rng.randrange(4)))
        v = im.GetVisibilityAttr()
        v.Set('invisible' if v.Get() != 'invisible' else 'inherited')
    def e_add_remove():
        if extras and rng.random() < 0.5:
            stage.RemovePrim(extras.pop(rng.randrange(len(extras))))
        else:
            state['n_extra'] += 1
            path = '/World/extra%d' % state['n_extra']
            s = UsdGeom.Sphere.Define(stage, path)
            s.CreateRadiusAttr(rng.uniform(0.1, 0.3))
            UsdGeom.Xformable(s).AddTranslateOp().Set(
                Gf.Vec3d(rng.uniform(-2, 2), 0.3, rng.uniform(-1, 2)))
            UsdShade.MaterialBindingAPI.Apply(s.GetPrim()).Bind(rng.choice(mats))
            extras.append(path)
    def e_setting():
        k = rng.choice(['pbrt:maxDepth', 'pbrt:pixelSamples'])
        if k == 'pbrt:maxDepth':
            settings[k] = rng.choice([3, 5, 8])
        else:
            settings[k] = rng.choice([2, 4])
        eng.SetRendererSetting(k, settings[k])
    kinds = [e_light_intensity, e_light_color, e_light_move, e_mtl_color, e_mtl_rough,
             e_mtl_bind, e_xform, e_deform, e_curves, e_instancer, e_camera, e_visibility,
             e_add_remove, e_setting]
    def e_interrupt():
        rng.choice(kinds[:-1])()
        try:
            eng.Render(stage.GetPseudoRoot(), UsdImagingGL.RenderParams())
        except Tf.ErrorException:
            pass
        time.sleep(rng.uniform(0, 0.2))
        rng.choice(kinds[:-1])()
    kinds.append(e_interrupt)
    if os.environ.get('SOAK_KINDS'):  # only these (names without "e_", comma-separated)
        want = os.environ['SOAK_KINDS'].split(',')
        kinds = [k for k in kinds if k.__name__[2:] in want]
        assert kinds, 'no such kinds: ' + os.environ['SOAK_KINDS']

    log = open(os.path.join(out, 'soak.csv'), 'w', newline='')
    lw = csv.writer(log)
    lw.writerow(['edit', 'kind', 'seconds', 'rss_mib', 'vram_mib', 'gtt_mib', 'pid', 'elapsed_s',
                 'film'])
    chk = open(os.path.join(out, 'checks.csv'), 'w', newline='')
    cw = csv.writer(chk)
    cw.writerow(['edit', 'mean_rel_diff', 'share_over_10pct', 'max_abs_diff', 'ok'])
    t0 = time.time()
    failures = 0
    pids = set()
    films = set()  # distinct images (the edits change the picture)
    secs = converge(eng, stage)
    if secs is None:
        sys.exit('first render did not converge')
    i = 0
    while True:
        i += 1
        if hours > 0 and time.time() - t0 > hours * 3600:
            break
        if hours <= 0 and i > edits:
            break
        kind = rng.choice(kinds)
        kind()
        secs = converge(eng, stage)
        pid = pbrt_pid()
        pids.add(pid)
        vram, gtt = gpu_mem()
        film = newest_film()
        digest = hashlib.sha1(open(film, 'rb').read()).hexdigest()[:10] if film else ''
        films.add(digest)
        lw.writerow([i, kind.__name__[2:], '%.3f' % secs if secs is not None else 'TIMEOUT',
                     rss(pid), vram, gtt, pid, int(time.time() - t0), digest])
        log.flush()
        if secs is None:
            print('edit %d (%s): no image after 300 s' % (i, kind.__name__), flush=True)
            failures += 1
            break
        if every and i % every == 0:
            film = newest_film()
            usd = os.path.join(out, 'check.usda')
            stage.Export(usd)
            if os.environ.get('SOAK_SABOTAGE'):
                # Checks the check: the cold render's stage differs (must fail).
                layer = Sdf.Layer.FindOrOpen(usd)
                layer.Reload(True)  # (an earlier check's layer may still be open)
                bad = Usd.Stage.Open(layer)
                UsdShade.Shader(bad.GetPrimAtPath('/World/mtl/m3/surf')).GetInput(
                    'diffuseColor').Set(Gf.Vec3f(0.1, 0.9, 0.1))
                bad.GetRootLayer().Save()
            view, proj = camera(cam['angle'], c, r)
            json.dump({'settings': settings, 'view': [list(view.GetRow(k)) for k in range(4)],
                       'proj': [list(proj.GetRow(k)) for k in range(4)]},
                      open(os.path.join(out, 'check.json'), 'w'))
            cold = os.path.join(out, 'cold.pfm')
            if os.path.exists(cold): os.remove(cold)
            rc = subprocess.run([os.environ.get('HYTHON', 'hython'), os.path.abspath(__file__),
                                 '--cold', usd, os.path.join(out, 'check.json'), cold],
                                capture_output=True, text=True)
            if rc.returncode != 0 or not os.path.exists(cold) or not film:
                print('edit %d: cold render failed: %s' % (i, rc.stderr[-2000:]), flush=True)
                failures += 1
                cw.writerow([i, '', '', '', 'cold failed'])
                continue
            a, b = read_pfm(film).astype(np.float64), read_pfm(cold).astype(np.float64)
            if a.shape != b.shape:
                cw.writerow([i, '', '', '', 'shape %s vs %s' % (a.shape, b.shape)])
                failures += 1
                continue
            d = np.abs(a - b)
            rel = d.sum() / max(b.sum(), 1e-9)
            over = float(np.mean(d.max(axis=2) > 0.1 * np.maximum(b.max(axis=2), 0.05)))
            ok = rel <= tol
            cw.writerow([i, '%.6f' % rel, '%.4f' % over, '%.4g' % d.max(), 'ok' if ok else 'FAIL'])
            chk.flush()
            if not ok:
                failures += 1
                import shutil
                shutil.copy(film, os.path.join(out, 'fail_%d_kept.pfm' % i))
                shutil.copy(cold, os.path.join(out, 'fail_%d_cold.pfm' % i))
                shutil.copy(usd, os.path.join(out, 'fail_%d.usda' % i))
            print('edit %d: check rel %.5f over10 %.4f %s' % (i, rel, over, 'ok' if ok else 'FAIL'),
                  flush=True)
    print('soak: %d edits in %.0f s, %d failures, %d pbrt processes, %d distinct images' %
          (i - 1, time.time() - t0, failures, len(pids), len(films)), flush=True)
    log.close(); chk.close()
    os._exit(1 if failures else 0)


main()
