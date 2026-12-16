# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# karma.sh's scene: eight normal-mapped objects (hython make_usd.py <out dir>).
import math, os, struct, sys, zlib
import numpy as np
from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade, Vt
out = sys.argv[1]
flat = len(sys.argv) > 2 and sys.argv[2] == 'flat'  # the same without maps

# Round bumps (and dents on alternate cells), OpenGL convention, 8-bit raw.
n = 1024
y, x = np.mgrid[0:n, 0:n] + .5
u, v = x / n * 8, (1 - y / n) * 8
cu, cv = (u % 1) * 2 - 1, (v % 1) * 2 - 1
r = np.hypot(cu, cv)
s = np.where((np.floor(u) + np.floor(v)) % 2 == 0, 1., -1.) * (r < .85)
k = .7 / .85
nx, ny = s * cu * k, s * cv * k
nz = np.sqrt(np.maximum(1 - nx ** 2 - ny ** 2, 0))
img = np.stack([nx, ny, nz], -1) * .5 + .5
raw = np.round(img * 255).astype(np.uint8)
def png(path, a):
    h, w, _ = a.shape
    c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    data = b''.join(b'\0' + a[i].tobytes() for i in range(h))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           c(b'IDAT', zlib.compress(data)) + c(b'IEND', b''))
tex = os.path.join(out, 'bumps.png')
png(tex, raw)

st = Usd.Stage.CreateNew(os.path.join(out, 'flat.usda' if flat else 'maps.usda'))
UsdGeom.SetStageUpAxis(st, 'Y')
st.SetMetadata('metersPerUnit', 1.0)
dome = UsdLux.DomeLight.Define(st, '/World/dome'); dome.CreateIntensityAttr(.25)
key = UsdLux.RectLight.Define(st, '/World/key')
key.CreateIntensityAttr(12); key.CreateWidthAttr(3); key.CreateHeightAttr(3)
UsdGeom.Xformable(key).AddTransformOp().Set(
    Gf.Matrix4d().SetLookAt(Gf.Vec3d(-4, 5, 7), Gf.Vec3d(0, 0, 0), Gf.Vec3d(0, 1, 0)).GetInverse())
cam = UsdGeom.Camera.Define(st, '/World/cam')
cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 20))
cam.CreateFocalLengthAttr(50); cam.CreateHorizontalApertureAttr(26); cam.CreateVerticalApertureAttr(13)

def sphere(path, mirror=False, nu=96, nv=48):
    P, N, U, I = [], [], [], []
    for j in range(nv + 1):
        for i in range(nu + 1):
            a, b = 2 * math.pi * i / nu, math.pi * j / nv
            d = Gf.Vec3f(math.sin(b) * math.sin(a), -math.cos(b), math.sin(b) * math.cos(a))
            P.append(d); N.append(d)
            U.append(Gf.Vec2f((1 - i / nu if mirror else i / nu) * 2, j / nv))
    w = nu + 1
    for j in range(nv):
        for i in range(nu):
            I += [j * w + i, j * w + i + 1, (j + 1) * w + i + 1, (j + 1) * w + i]
    return mesh(path, P, N, U, I)
def mesh(path, P, N, U, I):
    m = UsdGeom.Mesh.Define(st, path)
    m.CreatePointsAttr(Vt.Vec3fArray(P)); m.CreateNormalsAttr(Vt.Vec3fArray(N))
    m.SetNormalsInterpolation('vertex'); m.CreateSubdivisionSchemeAttr('none')
    m.CreateFaceVertexIndicesAttr(Vt.IntArray(I)); m.CreateFaceVertexCountsAttr(Vt.IntArray([4] * (len(I) // 4)))
    UsdGeom.PrimvarsAPI(m).CreatePrimvar('st', Sdf.ValueTypeNames.TexCoord2fArray, 'vertex').Set(Vt.Vec2fArray(U))
    return m
F, C, V3 = Sdf.ValueTypeNames.Float, Sdf.ValueTypeNames.Color3f, Sdf.ValueTypeNames.Vector3f
def shader(mat, name, id, **inputs):
    s = UsdShade.Shader.Define(st, mat.GetPath().AppendChild(name)); s.CreateIdAttr(id)
    for k, (t, val) in inputs.items():
        s.CreateInput(k, t).Set(val)
    return s
def mtlx_map(mat, scale=1.):
    im = shader(mat, 'img', 'ND_image_vector3', file=(Sdf.ValueTypeNames.Asset, tex))
    nm = shader(mat, 'nm', 'ND_normalmap_float', scale=(F, scale))
    nm.CreateInput('in', V3).ConnectToSource(im.CreateOutput('out', V3))
    return nm.CreateOutput('out', V3)
def surface(mat, sh, normal_input, nout):
    if not flat:
        sh.CreateInput(normal_input, V3).ConnectToSource(nout)
    mat.CreateSurfaceOutput('mtlx').ConnectToSource(sh.CreateOutput('out', Sdf.ValueTypeNames.Token))
def grey(g): return (C, Gf.Vec3f(g))
def metal(mat, scale=1.):
    surface(mat, shader(mat, 's', 'ND_standard_surface_surfaceshader', base=(F, 1.), base_color=grey(.7),
            metalness=(F, 1.), specular_roughness=(F, .35)), 'normal', mtlx_map(mat, scale))
def m_diffuse(mat):
    surface(mat, shader(mat, 's', 'ND_open_pbr_surface_surfaceshader', base_color=grey(.5),
            specular_weight=(F, 0.)), 'geometry_normal', mtlx_map(mat))
def m_plastic(mat):
    surface(mat, shader(mat, 's', 'ND_standard_surface_surfaceshader', base=(F, 1.), base_color=grey(.3),
            specular_roughness=(F, .3)), 'normal', mtlx_map(mat))
def m_preview(mat):
    s = shader(mat, 's', 'UsdPreviewSurface', diffuseColor=grey(.5), roughness=(F, .4))
    t = shader(mat, 't', 'UsdUVTexture', file=(Sdf.ValueTypeNames.Asset, tex),
               sourceColorSpace=(Sdf.ValueTypeNames.Token, 'raw'), wrapS=(Sdf.ValueTypeNames.Token, 'repeat'),
               wrapT=(Sdf.ValueTypeNames.Token, 'repeat'), scale=(Sdf.ValueTypeNames.Float4, Gf.Vec4f(2, 2, 2, 1)),
               bias=(Sdf.ValueTypeNames.Float4, Gf.Vec4f(-1, -1, -1, 0)))
    r = shader(mat, 'r', 'UsdPrimvarReader_float2', varname=(Sdf.ValueTypeNames.String, 'st'))
    t.CreateInput('st', Sdf.ValueTypeNames.Float2).ConnectToSource(r.CreateOutput('result', Sdf.ValueTypeNames.Float2))
    if not flat:
        s.CreateInput('normal', Sdf.ValueTypeNames.Normal3f).ConnectToSource(t.CreateOutput('rgb', Sdf.ValueTypeNames.Float3))
    mat.CreateSurfaceOutput().ConnectToSource(s.CreateOutput('surface', Sdf.ValueTypeNames.Token))
def m_graph(mat):
    b = shader(mat, 'b', 'ND_oren_nayar_diffuse_bsdf', color=grey(.5), weight=(F, 1.))
    if not flat:
        b.CreateInput('normal', V3).ConnectToSource(mtlx_map(mat))
    s = shader(mat, 's', 'ND_surface')
    s.CreateInput('bsdf', Sdf.ValueTypeNames.Token).ConnectToSource(b.CreateOutput('out', Sdf.ValueTypeNames.Token))
    mat.CreateSurfaceOutput('mtlx').ConnectToSource(s.CreateOutput('out', Sdf.ValueTypeNames.Token))
def m_glass(mat):
    surface(mat, shader(mat, 's', 'ND_open_pbr_surface_surfaceshader', transmission_weight=(F, 1.),
            specular_roughness=(F, .2)), 'geometry_normal', mtlx_map(mat))
cells = [('metal', metal, False), ('mirrored', metal, True), ('half', lambda m: metal(m, .5), False),
         ('diffuse', m_diffuse, False), ('plastic', m_plastic, False), ('preview', m_preview, False),
         ('graph', m_graph, False), ('glass', m_glass, False)]
for i, (name, make, mirror) in enumerate(cells):
    g = sphere('/World/' + name, mirror)
    g.AddTranslateOp().Set(Gf.Vec3d(-3.75 + 2.5 * (i % 4), 1.25 - 2.5 * (i // 4), 0))
    mat = UsdShade.Material.Define(st, '/World/mat_' + name)
    make(mat)
    UsdShade.MaterialBindingAPI.Apply(g.GetPrim()).Bind(mat)
st.Save()
