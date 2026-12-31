# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# GPUPLAN L15: render vars through husk.
#
#   hython tests/diagnostics/aovs.py [--out DIR] [--mode cpu|cpu-wf|gpu]
#
# A unit sphere at the origin under a dome light, camera at z = 6, rendered
# with husk and a render product whose beauty is the render var "C"
# (sourceName C, the way Solaris writes it) plus first-hit AOVs. Checks: the
# beauty isn't black (it used to be: only a binding named "color" started
# pbrt); on pixels fully on the sphere |P| = 1, N = Ng = P, Pz = 6 - P.z,
# albedo = 0.18 (UsdPreviewSurface's default), uv in [0, 1]; vars Punk Ray
# can't fill are listed as problems. L15.2 diagnostics: every bounce off the
# convex sphere escapes, so the path depth is 1 on it and 0 on the dome; the
# sample count is the spp; no NaN samples; on the dome (the same expected value
# everywhere, noisy only from the sampled wavelengths) the variance AOV's mean
# matches the spread of the beauty's pixel luminance; time > 0 on the CPU (0
# and a problem otherwise).
# Exit 0 on pass.
import argparse, os, subprocess, sys, tempfile
import OpenImageIO as oiio
from pxr import Usd, UsdGeom, UsdLux, UsdRender, Gf, Sdf

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-aovs-')
os.makedirs(out, exist_ok=True)
exr = os.path.join(out, 'aovs.exr')

# name: (dataType, sourceName, sourceType)
VARS = {'C': ('color4f', 'C', 'raw'),
        'N': ('normal3f', 'N', 'primvar'),
        'Ng': ('normal3f', 'Ng', 'raw'),
        'P': ('point3f', 'P', 'raw'),
        'albedo': ('color3f', 'albedo', 'raw'),
        'uv': ('float2', 'uv', 'raw'),
        'diffuse': ('color3f', 'C<RD>.*L', 'lpe'),
        'diffuseSpec': ('color3f', "C<R.'paint'>L", 'lpe'),
        'Pz': ('float', 'Pz', 'raw'),
        'pathDepth': ('float', 'punkray:pathDepth', 'raw'),
        'nan': ('float', 'punkray:nan', 'raw'),
        'variance': ('float', 'punkray:variance', 'raw'),
        'sampleCount': ('float', 'punkray:sampleCount', 'raw'),
        'time': ('float', 'punkray:time', 'raw')}
SUPPORTED = {'C', 'N', 'Ng', 'P', 'albedo', 'uv', 'Pz', 'diffuse', 'pathDepth', 'nan', 'variance',
             'sampleCount', 'time'}
SPP = 16

scene = os.path.join(out, 'scene.usda')
st = Usd.Stage.CreateNew(scene)
UsdGeom.Sphere.Define(st, '/World/ball')
UsdLux.DomeLight.Define(st, '/World/dome')
cam = UsdGeom.Camera.Define(st, '/World/cam')
cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 6))
rs = UsdRender.Settings.Define(st, '/Render/settings')
rs.GetCameraRel().SetTargets(['/World/cam'])
rs.GetResolutionAttr().Set(Gf.Vec2i(160, 120))
rs.GetPrim().CreateAttribute('pbrt:pixelSamples', Sdf.ValueTypeNames.Int).Set(SPP)
# Independent samples: the variance AOV estimates the variance of the pixel
# mean for independent samples (zsobol's stratification does better).
rs.GetPrim().CreateAttribute('pbrt:sampler', Sdf.ValueTypeNames.String).Set('independent')
if args.mode == 'cpu-wf':
    rs.GetPrim().CreateAttribute('pbrt:integratorMode', Sdf.ValueTypeNames.String).Set('wavefront')
if args.mode == 'gpu':
    rs.GetPrim().CreateAttribute('pbrt:device', Sdf.ValueTypeNames.String).Set('gpu')
prod = UsdRender.Product.Define(st, '/Render/product')
prod.GetProductNameAttr().Set(exr)
rs.GetProductsRel().SetTargets([prod.GetPath()])
for name, (dtype, source, stype) in VARS.items():
    v = UsdRender.Var.Define(st, '/Render/vars/' + name)
    v.GetDataTypeAttr().Set(dtype)
    v.GetSourceNameAttr().Set(source)
    v.GetSourceTypeAttr().Set(stype)
    v.GetPrim().CreateAttribute('driver:parameters:aov:name', Sdf.ValueTypeNames.String,
                                custom=True).Set(name)
    prod.GetOrderedVarsRel().AddTarget(v.GetPath())
st.GetRootLayer().Save()

r = subprocess.run(['husk', '-V1', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/settings',
                    scene], capture_output=True, text=True)
log = r.stdout + r.stderr
fails = []
if r.returncode != 0 or not os.path.exists(exr):
    sys.exit('husk failed:\n' + log)
buf = oiio.ImageBuf(exr)
names = list(buf.spec().channelnames)
stats = oiio.ImageBufAlgo.computePixelStats(buf)
avg = dict(zip(names, stats.avg))
print('channels: %s' % ' '.join(names))
beauty = [avg.get(c, 0.0) for c in ('R', 'G', 'B')]
print('beauty average %.3f %.3f %.3f' % tuple(beauty))
if min(beauty) < 0.05:
    fails.append('beauty is black')
for name, (_, source, _) in VARS.items():
    reported = 'render var %s (%s) isn\'t supported yet' % (name, source) in log
    if name not in SUPPORTED and not reported:
        fails.append('%s not reported as a problem' % name)
    if name in SUPPORTED and reported:
        fails.append('%s reported as unsupported' % name)

import numpy as np
# husk writes one EXR part per render var, named by driver:parameters:aov:name.
parts = {}
inp = oiio.ImageInput.open(exr)
i = 0
while inp.seek_subimage(i, 0):
    parts[inp.spec().getattribute('name')] = inp.read_image(oiio.FLOAT)
    i += 1
inp.close()


def chans(var, n):
    a = parts.get(var)
    if a is None or a.shape[2] != n:
        fails.append('%s: part %s' % (var, None if a is None else a.shape))
        return None
    return a


P, N, Ng = chans('P', 3), chans('N', 3), chans('Ng', 3)
alb, uv, pz = chans('albedo', 3), chans('uv', 2), chans('Pz', 1)
if P is not None:
    r = np.linalg.norm(P, axis=2)
    inner = np.abs(r - 1) < 2e-3  # pixels fully on the sphere (edges mix in 0)
    print('pixels fully on the sphere: %d' % inner.sum())
    if inner.sum() < 1000:
        fails.append('P: only %d pixels with |P| = 1' % inner.sum())
    if (P[inner][:, 2] < 0).any():
        fails.append('P: back of the sphere visible')

    def close(var, a, b, tol):
        err = np.abs(a - b).max() if a.size else 0
        print('%-7s max error %.2e' % (var, err))
        if not err <= tol:
            fails.append('%s: max error %.3g > %g' % (var, err, tol))

    # On the unit sphere N = Ng = P per sample, so their pixel means agree too.
    for var, a in (('N', N), ('Ng', Ng)):
        if a is not None:
            close(var, a[inner], P[inner], 1e-3)
    if pz is not None:
        # The nearest hit in the pixel, P the mean: equal where the sphere
        # faces the camera, never behind the mean elsewhere.
        e = pz[inner][:, 0] - (6.0 - P[inner][:, 2])
        front = P[inner][:, 2] > 0.95
        close('Pz', e[front], 0.0, 1e-2)
        if e.max() > 1e-4:
            fails.append('Pz: %.3g behind the mean hit' % e.max())
        if pz[0, 0] != 0:  # no hit: the render var's clear value
            fails.append('Pz: background %g' % pz[0, 0])
    if alb is not None:  # spectral noise per pixel; the mean is exact
        close('albedo', alb[inner].mean(axis=0), 0.18, 2e-3)
        close('albedo per pixel', alb[inner], 0.18, 0.15)
    if uv is not None:
        u = uv[inner]
        print('uv      %.3f..%.3f, %.3f..%.3f' % (u[:, 0].min(), u[:, 0].max(),
                                                  u[:, 1].min(), u[:, 1].max()))
        if u.min() < -1e-4 or u.max() > 1 + 1e-4 or np.ptp(u[:, 1]) < 0.2:
            fails.append('uv out of range or flat')

# GPUPLAN L15.2: diagnostics
depthA, nanA, varA = chans('pathDepth', 1), chans('nan', 1), chans('variance', 1)
cntA, timeA = chans('sampleCount', 1), chans('time', 1)
if P is not None and depthA is not None:
    bg = np.linalg.norm(P, axis=2) == 0  # nothing hit in the whole pixel
    print('pathDepth sphere %.3f..%.3f, background %.3f..%.3f' % (
        depthA[inner].min(), depthA[inner].max(), depthA[bg].min(), depthA[bg].max()))
    if np.abs(depthA[inner] - 1).max() > 1e-6 or np.abs(depthA[bg]).max() > 0:
        fails.append('pathDepth: not 1 on the sphere and 0 on the dome')
    if cntA is not None and np.abs(cntA - SPP).max() > 0:
        fails.append('sampleCount %g..%g, spp %d' % (cntA.min(), cntA.max(), SPP))
    if nanA is not None and nanA.max() != 0:
        fails.append('nan: %g' % nanA.max())
    if varA is not None and 'C' in parts:
        lum = parts['C'][..., :3] @ np.array([0.2126, 0.7152, 0.0722])
        measured = lum[bg].var()
        print('variance on the dome: AOV mean %.3e, measured %.3e (%d pixels)'
              % (varA[bg].mean(), measured, bg.sum()))
        if varA.min() < 0 or not 0.7 < varA[bg].mean() / measured < 1.4:
            fails.append('variance: AOV %g, measured %g' % (varA[bg].mean(), measured))
    if timeA is not None:
        print('time per pixel max %.2e s' % timeA.max())
        warned = 'punkray:time is only measured by the CPU' in log
        if args.mode == 'cpu' and not timeA[inner].min() > 0:
            fails.append('time: 0 on the CPU')
        if args.mode != 'cpu' and (timeA.max() != 0 or not warned):
            fails.append('time: %g, warned %s' % (timeA.max(), warned))

for f in fails:
    print('FAIL ' + f)
if fails:
    # Kept for intermittent failures (GPU diagnostic AOVs all 0, seen twice in
    # background suite runs, 2026-12-01): the scene, the EXR and husk's log.
    with open(os.path.join(out, 'husk.log'), 'w') as f:
        f.write(log)
    print('output kept in %s' % out)
print('PASS' if not fails else 'FAIL')
sys.exit(1 if fails else 0)
