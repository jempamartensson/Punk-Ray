# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# GPUPLAN L15.3: light-path AOVs through husk.
#
#   hython tests/diagnostics/lpe_aovs.py [--out DIR] [--mode cpu|cpu-wf|gpu]
#
# Four balls on a diffuse floor (and a plastic one floating behind) under a white dome: diffuse (pbrt diffuse),
# metal, glass (standard_surface transmission) and an emitter. Render vars mix
# Punk Ray's raw names (punkray:diffuse...) and light path expressions
# (C<RD>.*[LO]...). Checks, per pixel unless noted:
# - emission + background + diffuse + specular + diffuse transmission +
#   transmission + volume = the beauty (every contribution is in a bucket);
# - direct + indirect = combined (diffuse, specular);
# - escaped pixels: background = beauty, every other AOV 0;
# - diffuse ball: no specular or transmission; metal ball: no diffuse;
#   plastic (UsdPreviewSurface, layered): both, no transmission;
#   glass: no diffuse, mostly transmission; floor: direct and indirect
#   diffuse; emitter: emission = its color (mean);
# - an LPE that isn't a valid expression is reported as unsupported;
# - a second scene, Houdini's sample cloud (VDB) over a floor: buckets sum to
#   the beauty, the volume AOVs are filled, direct + indirect = combined.
# Exit 0 on pass.
import argparse, os, subprocess, sys, tempfile
import numpy as np
import OpenImageIO as oiio
from pxr import Usd, UsdGeom, UsdLux, UsdRender, UsdShade, UsdVol, Gf, Sdf

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-lpe-')
os.makedirs(out, exist_ok=True)
exr = os.path.join(out, 'lpe.exr')

# name: (dataType, sourceName, sourceType)
VARS = {'C': ('color4f', 'C', 'raw'),
        'P': ('point3f', 'P', 'raw'),
        'emission': ('color3f', 'CO', 'lpe'),
        'background': ('color3f', 'punkray:background', 'raw'),
        'diffuse': ('color3f', 'C<RD>.*[LO]', 'lpe'),
        'diffuseDirect': ('color3f', 'C<RD>[LO]', 'lpe'),
        'diffuseIndirect': ('color3f', 'C<RD>.+L', 'lpe'),
        'specular': ('color3f', 'C<R[GS]>.*L', 'lpe'),
        'specularDirect': ('color3f', 'punkray:specularDirect', 'raw'),
        'specularIndirect': ('color3f', 'punkray:specularIndirect', 'raw'),
        'diffuseTransmission': ('color3f', 'C<TD>.*L', 'lpe'),
        'transmission': ('color3f', 'C<T[GS]>.*[LO]', 'lpe'),
        'volume': ('color3f', 'CV.*L', 'lpe'),
        'unsplit': ('color3f', 'C(<RD>L', 'lpe')}  # (not an expression: reported)
SPP = 16
BALLS = {'diffuse': (-3.15, 1, 0), 'metal': (-1.05, 1, 0), 'glass': (1.05, 1, 0),
         'emit': (3.15, 1, 0), 'plastic': (0, 2.9, -3)}
EMIT = (1.0, 0.5, 0.2)

scene = os.path.join(out, 'scene.usda')
st = Usd.Stage.CreateNew(scene)
UsdGeom.SetStageUpAxis(st, UsdGeom.Tokens.y)


def preview(name, **inputs):
    m = UsdShade.Material.Define(st, '/World/mtl/' + name)
    sh = UsdShade.Shader.Define(st, m.GetPath().AppendChild('s'))
    sh.CreateIdAttr('UsdPreviewSurface')
    for k, (t, v) in inputs.items():
        sh.CreateInput(k, t).Set(v)
    m.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), 'surface')
    return m


def standard(name, **inputs):
    m = UsdShade.Material.Define(st, '/World/mtl/' + name)
    sh = UsdShade.Shader.Define(st, m.GetPath().AppendChild('s'))
    sh.CreateIdAttr('ND_standard_surface_surfaceshader')
    for k, (t, v) in inputs.items():
        sh.CreateInput(k, t).Set(v)
    m.CreateSurfaceOutput('mtlx').ConnectToSource(sh.ConnectableAPI(), 'out')
    return m


F, C3 = Sdf.ValueTypeNames.Float, Sdf.ValueTypeNames.Color3f
I = Sdf.ValueTypeNames.Int
lambert = dict(diffuseColor=(C3, Gf.Vec3f(0.5)), useSpecularWorkflow=(I, 1),
               specularColor=(C3, Gf.Vec3f(0)))
mats = {'diffuse': preview('diffuse', **lambert),
        'floor': preview('floor', **lambert),
        'plastic': preview('plastic', diffuseColor=(C3, Gf.Vec3f(0.2, 0.4, 0.8)),
                           roughness=(F, 0.2)),
        'metal': preview('metal', diffuseColor=(C3, Gf.Vec3f(0.9, 0.7, 0.5)),
                         metallic=(F, 1.0), roughness=(F, 0.3)),
        'glass': standard('glass', base=(F, 0.0), specular=(F, 1.0),
                          specular_roughness=(F, 0.0), transmission=(F, 1.0)),
        'emit': preview('emit', diffuseColor=(C3, Gf.Vec3f(0)), useSpecularWorkflow=(I, 1),
                        specularColor=(C3, Gf.Vec3f(0)), emissiveColor=(C3, Gf.Vec3f(*EMIT)))}
for name, x in BALLS.items():
    s = UsdGeom.Sphere.Define(st, '/World/' + name)
    s.AddTranslateOp().Set(Gf.Vec3d(*x))
    UsdShade.MaterialBindingAPI.Apply(s.GetPrim()).Bind(mats[name])
floor = UsdGeom.Mesh.Define(st, '/World/floor')
floor.GetPointsAttr().Set([(-20, 0, -20), (20, 0, -20), (20, 0, 20), (-20, 0, 20)])
floor.GetFaceVertexCountsAttr().Set([4])
floor.GetFaceVertexIndicesAttr().Set([0, 3, 2, 1])
UsdShade.MaterialBindingAPI.Apply(floor.GetPrim()).Bind(mats['floor'])
UsdLux.DomeLight.Define(st, '/World/dome')
cam = UsdGeom.Camera.Define(st, '/World/cam')
cam.AddTranslateOp().Set(Gf.Vec3d(0, 1.6, 19))
cam.AddRotateXOp().Set(-2)


def render(st, scene, exr, vars, res):
    """Adds render settings, product and vars to stage st, saves it to scene,
    renders with husk; returns ({var: HxWx3}, log)."""
    rs = UsdRender.Settings.Define(st, '/Render/settings')
    rs.GetCameraRel().SetTargets(['/World/cam'])
    rs.GetResolutionAttr().Set(Gf.Vec2i(*res))
    rs.GetPrim().CreateAttribute('pbrt:pixelSamples', I).Set(SPP)
    if args.mode == 'cpu-wf':
        rs.GetPrim().CreateAttribute('pbrt:integratorMode',
                                     Sdf.ValueTypeNames.String).Set('wavefront')
    if args.mode == 'gpu':
        rs.GetPrim().CreateAttribute('pbrt:device', Sdf.ValueTypeNames.String).Set('gpu')
    prod = UsdRender.Product.Define(st, '/Render/product')
    prod.GetProductNameAttr().Set(exr)
    rs.GetProductsRel().SetTargets([prod.GetPath()])
    for name, (dtype, source, stype) in vars.items():
        v = UsdRender.Var.Define(st, '/Render/vars/' + name)
        v.GetDataTypeAttr().Set(dtype)
        v.GetSourceNameAttr().Set(source)
        v.GetSourceTypeAttr().Set(stype)
        v.GetPrim().CreateAttribute('driver:parameters:aov:name', Sdf.ValueTypeNames.String,
                                    custom=True).Set(name)
        prod.GetOrderedVarsRel().AddTarget(v.GetPath())
    st.GetRootLayer().Save()
    r = subprocess.run(['husk', '-V1', '-R', 'HdPunkRayRendererPlugin', '-s',
                        '/Render/settings', scene], capture_output=True, text=True)
    log = r.stdout + r.stderr
    if r.returncode != 0 or not os.path.exists(exr):
        sys.exit('husk failed:\n' + log)
    parts = {}
    inp = oiio.ImageInput.open(exr)
    i = 0
    while inp.seek_subimage(i, 0):
        parts[inp.spec().getattribute('name')] = inp.read_image(oiio.FLOAT)
        i += 1
    inp.close()
    missing = [n for n in vars if n not in parts]
    if missing:
        sys.exit('missing parts: %s' % missing)
    return parts, log


parts, log = render(st, scene, exr, VARS, (240, 180))
fails = []
for name, (_, source, _) in VARS.items():
    reported = 'render var %s (%s) isn\'t supported yet' % (name, source) in log
    if (name == 'unsplit') != reported:
        fails.append('%s %sreported as unsupported' % (name, '' if reported else 'not '))

A = {n: a[..., :3] for n, a in parts.items()}
beauty = A['C']
scale = beauty.max()


def check(what, err, tol):
    print('%-34s %.2e' % (what, err))
    if not err <= tol:
        fails.append('%s: %.3g > %g' % (what, err, tol))


total = sum(A[n] for n in ('emission', 'background', 'diffuse', 'specular',
                           'diffuseTransmission', 'transmission', 'volume'))
check('sum of buckets - beauty (max/peak)', np.abs(total - beauty).max() / scale, 2e-3)
for n in ('diffuse', 'specular'):
    check('%s direct + indirect - combined' % n,
          np.abs(A[n + 'Direct'] + A[n + 'Indirect'] - A[n]).max() / scale, 1e-4)

P = parts['P']
bg = np.linalg.norm(P, axis=2) == 0
print('escaped pixels: %d' % bg.sum())
if bg.sum() < 100:
    fails.append('too few escaped pixels')
# husk's buffers may be half floats: relative tolerances of 2e-3.
check('background - beauty (escaped, rel)',
      (np.abs(A['background'][bg] - beauty[bg]) / np.maximum(beauty[bg], 1e-3)).max(), 2e-3)
for n in ('emission', 'diffuse', 'specular', 'transmission'):
    check('%s on escaped pixels' % n, np.abs(A[n][bg]).max(), 0)


def ball(name):
    # Pixels fully on a ball: |P - c| = 1 above the floor, eroded by a pixel
    # (mixed silhouette and contact pixels can average to |P - c| = 1 too).
    c = np.array(BALLS[name])
    m = (np.abs(np.linalg.norm(P - c, axis=2) - 1) < 2e-3) & (P[..., 1] > 0.25)
    e = m.copy()
    e[1:-1, 1:-1] = np.logical_and.reduce([m[1 + dy:m.shape[0] - 1 + dy, 1 + dx:m.shape[1] - 1 + dx]
                                           for dy in (-1, 0, 1) for dx in (-1, 0, 1)])
    e[0, :] = e[-1, :] = e[:, 0] = e[:, -1] = False
    return e


for name in BALLS:
    print('%-8s %d pixels' % (name, ball(name).sum()))
    if ball(name).sum() < 200:
        fails.append('%s: too few pixels' % name)
m = ball('diffuse')
check('diffuse ball: specular', np.abs(A['specular'][m]).max(), 0)
check('diffuse ball: transmission', np.abs(A['transmission'][m]).max(), 0)
check('diffuse ball: diffuse - beauty (rel)',
      (np.abs(A['diffuse'][m] - beauty[m]) / np.maximum(beauty[m], 1e-2)).max(), 2e-3)
m = ball('metal')
check('metal ball: diffuse', np.abs(A['diffuse'][m]).max(), 0)
m = ball('glass')
check('glass ball: diffuse', np.abs(A['diffuse'][m]).max(), 0)
t, sp = A['transmission'][m].mean(), A['specular'][m].mean()
print('glass ball: transmission %.3f, specular %.3f, beauty %.3f' % (t, sp, beauty[m].mean()))
if not (t > 0.5 * beauty[m].mean() and sp > 0):
    fails.append('glass: transmission %.3g specular %.3g' % (t, sp))
m = ball('emit')
# Black, specular-free: all it shows is its emission (the color through
# pbrt's spectra in the working space, so not compared with EMIT itself).
e = A['emission'][m].mean(axis=0)
print('emitter emission %.3f %.3f %.3f' % tuple(e))
check('emitter: emission - beauty (rel)',
      (np.abs(A['emission'][m] - beauty[m]) / np.maximum(beauty[m], 1e-2)).max(), 2e-3)
if e.max() < 0.3:
    fails.append('emitter: emission %s' % e)
m = ball('plastic')
d, sp = A['diffuse'][m].mean(), A['specular'][m].mean()
print('plastic ball: diffuse %.3f, specular %.3f' % (d, sp))
check('plastic ball: transmission', np.abs(A['transmission'][m]).max(), 0)
if not (d > 0.05 and 0.005 < sp < d):
    fails.append('plastic: diffuse %.3g specular %.3g' % (d, sp))
fl = (np.abs(P[..., 1]) < 1e-3) & ~bg
dd, di = A['diffuseDirect'][fl].mean(), A['diffuseIndirect'][fl].mean()
print('floor: diffuse direct %.3f, indirect %.4f' % (dd, di))
if not (dd > 0.1 and di > 1e-3):
    fails.append('floor: direct %.3g indirect %.3g' % (dd, di))

# A volume: Houdini's sample cloud over the floor under the dome.
CLOUD = '/opt/hfs22.0.508/houdini/usd/scenes/noise_sampler/cloud.vdb'
VVARS = {n: VARS[n] for n in ('C', 'emission', 'background', 'diffuse', 'specular',
                              'diffuseTransmission', 'transmission', 'volume')}
VVARS['volumeDirect'] = ('color3f', 'CV[LO]', 'lpe')
VVARS['volumeIndirect'] = ('color3f', 'punkray:volumeIndirect', 'raw')
vscene = os.path.join(out, 'volume.usda')
vst = Usd.Stage.CreateNew(vscene)
UsdGeom.SetStageUpAxis(vst, UsdGeom.Tokens.y)
vol = UsdVol.Volume.Define(vst, '/World/cloud')
vol.AddTranslateOp().Set(Gf.Vec3d(0, 0.1, 0))
f = UsdVol.OpenVDBAsset.Define(vst, '/World/cloud/density')
f.GetFilePathAttr().Set(CLOUD)
f.GetFieldNameAttr().Set('density')
vol.CreateFieldRelationship('density', f.GetPath())
g = UsdGeom.Mesh.Define(vst, '/World/ground')
g.GetPointsAttr().Set([(-3, -0.1, 3), (3, -0.1, 3), (3, -0.1, -3), (-3, -0.1, -3)])
g.GetFaceVertexCountsAttr().Set([4])
g.GetFaceVertexIndicesAttr().Set([0, 1, 2, 3])
UsdLux.DomeLight.Define(vst, '/World/dome')
vcam = UsdGeom.Camera.Define(vst, '/World/cam')
vcam.GetFocalLengthAttr().Set(35)
vcam.AddTranslateOp().Set(Gf.Vec3d(0.15, 0.7, 2.6))
vcam.AddRotateXOp().Set(-12)
vparts, vlog = render(vst, vscene, os.path.join(out, 'volume.exr'), VVARS, (160, 120))
V = {n: a[..., :3] for n, a in vparts.items()}
vtotal = sum(V[n] for n in ('emission', 'background', 'diffuse', 'specular',
                            'diffuseTransmission', 'transmission', 'volume'))
check('volume scene: sum - beauty (max/peak)', np.abs(vtotal - V['C']).max() / V['C'].max(),
      2e-3)
check('volume: direct + indirect - combined',
      np.abs(V['volumeDirect'] + V['volumeIndirect'] - V['volume']).max() / V['C'].max(), 1e-4)
check('volume scene: emission', np.abs(V['emission']).max(), 0)
vd, vi = V['volumeDirect'].mean(), V['volumeIndirect'].mean()
print('volume: direct %.4f, indirect %.4f, beauty %.4f' % (vd, vi, V['C'].mean()))
if not (vd > 0.01 and vi > 1e-4):
    fails.append('volume: direct %.3g indirect %.3g' % (vd, vi))

for f in fails:
    print('FAIL ' + f)
print('PASS' if not fails else 'FAIL')
sys.exit(1 if fails else 0)
