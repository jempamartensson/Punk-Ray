# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# PERFPLAN P11: light-group AOVs through husk.
#
#   hython tests/diagnostics/lightgroup_aovs.py [--out DIR] [--mode cpu|cpu-wf|gpu]
#
# A diffuse, a metal and a glass ball and an emissive ball on a diffuse floor,
# lit by two sphere lights in group "key" (pbrt:lightGroup), a rect light in
# "fill" (Karma's karma:light:lpetag), a dome in "sky", a distant light
# without a group and the emissive ball in "glow" (primvar pbrt:lightGroup). Render vars mix Punk Ray's raw names
# (punkray:lightgroup:fill, punkray:lightgroupOther, ...) and Karma-style LPEs
# (C.*<L.'key'>, C<RD>.*<L.'key'>). Checks, per pixel unless noted:
# - key + fill + sky + glow + other = the beauty (every contribution in one
#   group);
# - key's light-path AOVs (emission, background, diffuse, specular, diffuse
#   transmission, transmission, volume) sum to key; its diffuse direct +
#   indirect = its diffuse;
# - each group has light where it should: sky on escaped pixels is the
#   beauty, the emissive ball's own light is in glow;
# - a second render with both key lights twice as bright equals beauty + key
#   within noise (scaling a group's AOV is exact for intensity);
# - Houdini's sample cloud (VDB) under a key sphere light and a sky dome:
#   the groups sum to the beauty and key lights the volume.
# Exit 0 on pass.
import argparse, os, subprocess, sys, tempfile
import numpy as np
import OpenImageIO as oiio
from pxr import Usd, UsdGeom, UsdLux, UsdRender, UsdShade, UsdVol, Gf, Sdf

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-lightgroups-')
os.makedirs(out, exist_ok=True)

CATS = ('emission', 'background', 'diffuse', 'specular', 'diffuseTransmission',
        'transmission', 'volume')
# name: (dataType, sourceName, sourceType)
VARS = {'C': ('color4f', 'C', 'raw'),
        'P': ('point3f', 'P', 'raw'),
        'key': ('color3f', "C.*<L.'key'>", 'lpe'),
        'fill': ('color3f', 'punkray:lightgroup:fill', 'raw'),
        'sky': ('color3f', 'C.*<L."sky">', 'lpe'),
        'other': ('color3f', 'punkray:lightgroupOther', 'raw'),
        'glow': ('color3f', "C.*<L.'glow'>", 'lpe'),
        'key_diffuse': ('color3f', "C<RD>.*<L.'key'>", 'lpe'),
        'key_diffuseDirect': ('color3f', "C<RD><L.'key'>", 'lpe'),
        'key_diffuseIndirect': ('color3f', "C<RD>.+<L.'key'>", 'lpe'),
        'key_specular': ('color3f', 'punkray:lightgroup:key:specular', 'raw')}
for c in CATS:
    VARS.setdefault('key_' + c, ('color3f', 'punkray:lightgroup:key:' + c, 'raw'))
SPP = 64
BALLS = {'diffuse': (-3.15, 1, 0), 'metal': (-1.05, 1, 0), 'glass': (1.05, 1, 0),
         'emit': (3.15, 1, 0)}
F, C3, I = Sdf.ValueTypeNames.Float, Sdf.ValueTypeNames.Color3f, Sdf.ValueTypeNames.Int
S = Sdf.ValueTypeNames.String


def build(path, keyScale):
    st = Usd.Stage.CreateNew(path)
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

    lambert = dict(diffuseColor=(C3, Gf.Vec3f(0.5)), useSpecularWorkflow=(I, 1),
                   specularColor=(C3, Gf.Vec3f(0)))
    mats = {'diffuse': preview('diffuse', **lambert),
            'floor': preview('floor', **lambert),
            'metal': preview('metal', diffuseColor=(C3, Gf.Vec3f(0.9, 0.7, 0.5)),
                             metallic=(F, 1.0), roughness=(F, 0.3)),
            'glass': standard('glass', base=(F, 0.0), specular=(F, 1.0),
                              specular_roughness=(F, 0.0), transmission=(F, 1.0)),
            'emit': preview('emit', diffuseColor=(C3, Gf.Vec3f(0)), useSpecularWorkflow=(I, 1),
                            specularColor=(C3, Gf.Vec3f(0)),
                            emissiveColor=(C3, Gf.Vec3f(1.0, 0.5, 0.2)))}
    for name, x in BALLS.items():
        s = UsdGeom.Sphere.Define(st, '/World/' + name)
        s.AddTranslateOp().Set(Gf.Vec3d(*x))
        UsdShade.MaterialBindingAPI.Apply(s.GetPrim()).Bind(mats[name])
        if name == 'emit':
            UsdGeom.PrimvarsAPI(s.GetPrim()).CreatePrimvar(
                'pbrt:lightGroup', S, UsdGeom.Tokens.constant).Set('glow')
    floor = UsdGeom.Mesh.Define(st, '/World/floor')
    floor.GetPointsAttr().Set([(-20, 0, -20), (20, 0, -20), (20, 0, 20), (-20, 0, 20)])
    floor.GetFaceVertexCountsAttr().Set([4])
    floor.GetFaceVertexIndicesAttr().Set([0, 3, 2, 1])
    UsdShade.MaterialBindingAPI.Apply(floor.GetPrim()).Bind(mats['floor'])
    for i, x in enumerate((-4, 2)):
        k = UsdLux.SphereLight.Define(st, '/World/key%d' % i)
        k.GetRadiusAttr().Set(0.4)
        k.GetIntensityAttr().Set(40.0 * keyScale)
        k.GetColorAttr().Set(Gf.Vec3f(1.0, 0.9, 0.8))
        k.AddTranslateOp().Set(Gf.Vec3d(x, 4, 3))
        k.GetPrim().CreateAttribute('pbrt:lightGroup', S).Set('key')
    fill = UsdLux.RectLight.Define(st, '/World/fill')
    fill.GetWidthAttr().Set(3)
    fill.GetHeightAttr().Set(2)
    fill.GetIntensityAttr().Set(6.0)
    fill.GetColorAttr().Set(Gf.Vec3f(0.6, 0.7, 1.0))
    fill.AddTranslateOp().Set(Gf.Vec3d(6, 3, 6))
    fill.AddRotateYOp().Set(45)
    fill.GetPrim().CreateAttribute('karma:light:lpetag', S).Set('fill')
    dome = UsdLux.DomeLight.Define(st, '/World/dome')
    dome.GetIntensityAttr().Set(0.3)
    dome.GetPrim().CreateAttribute('pbrt:lightGroup', S).Set('sky')
    sun = UsdLux.DistantLight.Define(st, '/World/sun')
    sun.GetIntensityAttr().Set(1.5)
    sun.GetNormalizeAttr().Set(True)  # (unnormalized, 1.5 in a 0.53 deg disk is ~black)
    sun.AddRotateXOp().Set(-60)
    cam = UsdGeom.Camera.Define(st, '/World/cam')
    cam.AddTranslateOp().Set(Gf.Vec3d(0, 1.6, 19))
    cam.AddRotateXOp().Set(-2)
    return st


def render(st, scene, exr, vars, res):
    """Adds render settings, product and vars to stage st, saves it to scene,
    renders with husk; returns ({var: HxWx3}, log)."""
    rs = UsdRender.Settings.Define(st, '/Render/settings')
    rs.GetCameraRel().SetTargets(['/World/cam'])
    rs.GetResolutionAttr().Set(Gf.Vec2i(*res))
    rs.GetPrim().CreateAttribute('pbrt:pixelSamples', I).Set(SPP)
    if args.mode == 'cpu-wf':
        rs.GetPrim().CreateAttribute('pbrt:integratorMode', S).Set('wavefront')
    if args.mode == 'gpu':
        rs.GetPrim().CreateAttribute('pbrt:device', S).Set('gpu')
    prod = UsdRender.Product.Define(st, '/Render/product')
    prod.GetProductNameAttr().Set(exr)
    rs.GetProductsRel().SetTargets([prod.GetPath()])
    for name, (dtype, source, stype) in vars.items():
        v = UsdRender.Var.Define(st, '/Render/vars/' + name)
        v.GetDataTypeAttr().Set(dtype)
        v.GetSourceNameAttr().Set(source)
        v.GetSourceTypeAttr().Set(stype)
        v.GetPrim().CreateAttribute('driver:parameters:aov:name', S, custom=True).Set(name)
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
        sys.exit('missing parts: %s\n%s' % (missing, log))
    return {n: a[..., :3] for n, a in parts.items()}, log


RES = (240, 180)
A, log = render(build(os.path.join(out, 'scene.usda'), 1.0), os.path.join(out, 'scene.usda'),
                os.path.join(out, 'groups.exr'), VARS, RES)
fails = []
for name, (_, source, _) in VARS.items():
    if "isn't supported" in log and source in log:
        fails.append('%s (%s) reported as unsupported' % (name, source))
beauty = A['C']
scale = beauty.max()


def check(what, err, tol):
    print('%-40s %.2e' % (what, err))
    if not err <= tol:
        fails.append('%s: %.3g > %g' % (what, err, tol))


# husk's buffers may be half floats: tolerances of 2e-3 of the peak.
total = A['key'] + A['fill'] + A['sky'] + A['glow'] + A['other']
check('groups - beauty (max/peak)', np.abs(total - beauty).max() / scale, 2e-3)
check('key categories - key (max/peak)',
      np.abs(sum(A['key_' + c] for c in CATS) - A['key']).max() / scale, 2e-3)
check('key diffuse direct + indirect - diffuse',
      np.abs(A['key_diffuseDirect'] + A['key_diffuseIndirect'] - A['key_diffuse']).max() /
      scale, 1e-4)
for g in ('key', 'fill', 'sky', 'glow', 'other'):
    print('%-6s mean %.4f' % (g, A[g].mean()))
    if not A[g].mean() > 1e-3:
        fails.append('%s is empty' % g)
P = A['P']
bg = np.linalg.norm(P, axis=2) == 0
print('escaped pixels: %d' % bg.sum())
if bg.sum() < 100:
    fails.append('too few escaped pixels')
check('sky - beauty (escaped, rel)',
      (np.abs(A['sky'][bg] - beauty[bg]) / np.maximum(beauty[bg], 1e-3)).max(), 2e-3)
for g in ('key', 'fill', 'glow', 'other'):
    check('%s on escaped pixels' % g, np.abs(A[g][bg]).max(), 0)
c = np.array(BALLS['emit'])
m = (np.abs(np.linalg.norm(P - c, axis=2) - 1) < 2e-3) & (P[..., 1] > 0.25)
print('emitter pixels %d: glow %.3f of beauty %.3f' % (m.sum(), A['glow'][m].mean(),
                                                        beauty[m].mean()))
if m.sum() < 100 or not A['glow'][m].mean() > 0.5 * beauty[m].mean():
    fails.append('emissive ball not in glow')

# Both key lights twice as bright: beauty + key, within noise (the light
# sampler's choices change with the power, so not per sample).
B, _ = render(build(os.path.join(out, 'scene2.usda'), 2.0), os.path.join(out, 'scene2.usda'),
              os.path.join(out, 'groups2.exr'), {'C': VARS['C']}, RES)
pred = beauty + A['key']


def blur(a, k=8):
    h, w = a.shape[0] // k * k, a.shape[1] // k * k
    return a[:h, :w].reshape(h // k, k, w // k, k, 3).mean(axis=(1, 3))


check('key x2 vs beauty + key (mean, rel)',
      abs(B['C'].mean() - pred.mean()) / pred.mean(), 5e-3)
check('key x2 vs beauty + key (8x8 blocks, /peak)',
      np.abs(blur(B['C']) - blur(pred)).max() / blur(pred).max(), 0.05)

# A volume: medium scattering's light sampling files by group too.
CLOUD = '/opt/hfs22.0.508/houdini/usd/scenes/noise_sampler/cloud.vdb'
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
vd = UsdLux.DomeLight.Define(vst, '/World/dome')
vd.GetIntensityAttr().Set(0.5)
vd.GetPrim().CreateAttribute('pbrt:lightGroup', S).Set('sky')
vk = UsdLux.SphereLight.Define(vst, '/World/key')
vk.GetRadiusAttr().Set(0.2)
vk.GetIntensityAttr().Set(30.0)
vk.AddTranslateOp().Set(Gf.Vec3d(1.5, 1.5, 1))
vk.GetPrim().CreateAttribute('pbrt:lightGroup', S).Set('key')
vcam = UsdGeom.Camera.Define(vst, '/World/cam')
vcam.GetFocalLengthAttr().Set(35)
vcam.AddTranslateOp().Set(Gf.Vec3d(0.15, 0.7, 2.6))
vcam.AddRotateXOp().Set(-12)
VVARS = {n: VARS[n] for n in ('C', 'key', 'sky', 'other')}
VVARS['key_volume'] = VARS['key_volume']
V, _ = render(vst, vscene, os.path.join(out, 'volume.exr'), VVARS, (160, 120))
check('volume scene: groups - beauty (max/peak)',
      np.abs(V['key'] + V['sky'] + V['other'] - V['C']).max() / V['C'].max(), 2e-3)
print('volume: key %.4f (volume %.4f), sky %.4f' % (V['key'].mean(), V['key_volume'].mean(),
                                                     V['sky'].mean()))
if not V['key_volume'].mean() > 1e-3:
    fails.append('volume: key lights no volume')

for f in fails:
    print('FAIL ' + f)
print('PASS' if not fails else 'FAIL')
sys.exit(1 if fails else 0)
