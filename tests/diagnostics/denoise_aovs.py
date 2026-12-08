# PERFPLAN P11 follow-up: AOV denoising. With pbrt:denoise on, OpenImageDenoise
# filters every color AOV (light-path and light-group) with the beauty's albedo
# and normal guides; P and the other data AOVs stay raw.
#   hython tests/diagnostics/denoise_aovs.py [--out DIR] [--mode cpu|cpu-wf|gpu]
# Renders the light-group scene (tests/diagnostics/lightgroup_aovs.py) at 512 spp
# (reference) and at 16 spp without and with denoising. Checks:
# - each color AOV's RMSE against the reference drops (denoised < 0.6 x noisy,
#   where the noisy one is noisy at all), leaving out the 0.1% largest pixel
#   errors: OpenImageDenoise keeps fireflies (the beauty's too). Known limit: the
#   guides are the beauty's, so an edge only an AOV has (the emissive ball's rim
#   in glow, emission against nearly black) is softened; glow improves less.
# - P is the same in the noisy and denoised renders (not denoised);
# - the denoised groups still sum to the denoised beauty within 5% (mean |diff|
#   over the mean; the denoiser runs on each image alone, so not exactly).
import argparse, os, subprocess, sys, tempfile
import numpy as np
import OpenImageIO as oiio
from pxr import Usd, UsdGeom, UsdLux, UsdRender, UsdShade, Gf, Sdf

ap = argparse.ArgumentParser()
ap.add_argument('--out', default=None)
ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
ap.add_argument('--reuse', action='store_true', help='use the EXRs already in --out')
args = ap.parse_args()
out = args.out or tempfile.mkdtemp(prefix='punkray-denoise-aovs-')
os.makedirs(out, exist_ok=True)

VARS = {'C': ('color4f', 'C', 'raw'),
        'P': ('point3f', 'P', 'raw'),
        'key': ('color3f', "C.*<L.'key'>", 'lpe'),
        'fill': ('color3f', 'punkray:lightgroup:fill', 'raw'),
        'sky': ('color3f', 'C.*<L."sky">', 'lpe'),
        'glow': ('color3f', "C.*<L.'glow'>", 'lpe'),
        'other': ('color3f', 'punkray:lightgroupOther', 'raw'),
        'key_diffuse': ('color3f', "C<RD>.*<L.'key'>", 'lpe'),
        'diffuse': ('color3f', 'C<RD>.*L', 'lpe')}
COLOR = [n for n in VARS if n != 'P']
THRESH = {'glow': 0.85}  # the rim (see above)
GROUPS = ('key', 'fill', 'sky', 'glow', 'other')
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


def render(st, scene, exr, vars, res, spp, denoise):
    """Adds render settings, product and vars to stage st, saves it to scene,
    renders with husk; returns ({var: HxWx3}, log)."""
    rs = UsdRender.Settings.Define(st, '/Render/settings')
    rs.GetCameraRel().SetTargets(['/World/cam'])
    rs.GetResolutionAttr().Set(Gf.Vec2i(*res))
    rs.GetPrim().CreateAttribute('pbrt:pixelSamples', I).Set(spp)
    if denoise:
        rs.GetPrim().CreateAttribute('pbrt:denoise', Sdf.ValueTypeNames.Bool).Set(True)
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
R = {}
for tag, spp, dn in (('ref', 512, False), ('noisy', 16, False), ('denoised', 16, True)):
    scene, exr = os.path.join(out, tag + '.usda'), os.path.join(out, tag + '.exr')
    if args.reuse and os.path.exists(exr):
        inp, R[tag], i = oiio.ImageInput.open(exr), {}, 0
        while inp.seek_subimage(i, 0):
            R[tag][inp.spec().getattribute('name')] = inp.read_image(oiio.FLOAT)[..., :3]
            i += 1
        inp.close()
        continue
    R[tag], _ = render(build(scene, 1.0), scene, exr, VARS, RES, spp, dn)
fails = []
peak = R['ref']['C'].max()


def rmse(a, b):
    e = np.sort(((a - b) ** 2).mean(-1).ravel())
    return float(np.sqrt(e[:len(e) - len(e) // 1000].mean()))


print('%-12s %10s %10s %7s' % ('AOV', 'noisy', 'denoised', 'ratio'))
for n in COLOR:
    e0, e1 = rmse(R['noisy'][n], R['ref'][n]), rmse(R['denoised'][n], R['ref'][n])
    print('%-12s %10.2e %10.2e %7.3f' % (n, e0, e1, e1 / e0 if e0 else 0))
    if e0 > 1e-3 * peak and not e1 < THRESH.get(n, 0.6) * e0:
        fails.append('%s not denoised: rmse %.3g -> %.3g' % (n, e0, e1))
dP = np.abs(R['denoised']['P'] - R['noisy']['P']).max()
print('P denoised - noisy (max)    %.2e' % dP)
if dP != 0:
    fails.append('P changed with denoising (%.3g)' % dP)
D = R['denoised']
gsum = sum(D[g] for g in GROUPS)
rel = np.abs(gsum - D['C']).mean() / D['C'].mean()
print('denoised groups - beauty    %.2e (mean |diff| / mean)' % rel)
if not rel < 0.05:
    fails.append('denoised groups - beauty %.3g' % rel)
for f in fails:
    print('FAIL ' + f)
print('FAIL' if fails else 'PASS')
sys.exit(1 if fails else 0)
