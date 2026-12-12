#!/usr/bin/env python3
"""pbrt scenes for tests/particles/run.sh (PERFPLAN P7, pbrt patch 158).

  python3 make_scenes.py <out dir>

Pairs that must agree: emissive Shape "punkrayparticles" against the same
lights made another way.
"""
import math, os, sys
import numpy as np

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
rng = np.random.default_rng(7)
N = 60
P = np.c_[rng.uniform(-1.5, 1.5, N), rng.uniform(0.15, 1.4, N), rng.uniform(-1.5, 1.5, N)]
R = rng.uniform(0.01, 0.05, N)
C = rng.uniform(0.1, 1.0, (N, 3)) * rng.uniform(2, 40, (N, 1))
V = rng.uniform(-0.5, 0.5, (N, 3))
V[:, 1] = np.maximum(V[:, 1], -0.1)

def arr(a):
    return ' '.join('%.9g' % x for x in np.asarray(a).ravel())

def scene(name, body, fog=False, spp=256, shutter=False):
    with open(os.path.join(out, name + '.pbrt'), 'w') as f:
        f.write('LookAt 0 2.2 -5  0 0.5 0  0 1 0\n')
        if fog:
            f.write('MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [0.02 0.02 0.02]'
                    ' "rgb sigma_s" [0.25 0.25 0.25] "float g" 0.3\nMediumInterface "" "fog"\n')
        f.write('Camera "perspective" "float fov" 45%s\n'
                % (' "float shutteropen" 0 "float shutterclose" 1' if shutter else ''))
        f.write('Film "rgb" "integer xresolution" 200 "integer yresolution" 150 '
                '"string filename" "%s.pfm"\n' % name)
        f.write('Sampler "zsobol" "integer pixelsamples" %d\n' % spp)
        f.write('Integrator "volpath" "integer maxdepth" 4\nWorldBegin\n')
        if fog:
            f.write('MediumInterface "fog" "fog"\n')
        f.write('Texture "glow" "spectrum" "punkrayprimvar" "string primvar" "glow"\n')
        f.write('Material "diffuse" "rgb reflectance" [0.5 0.5 0.5]\n')
        f.write('Shape "trianglemesh" "point3 P" [-6 0 -6 6 0 -6 6 0 6 -6 0 6] '
                '"integer indices" [0 1 2 0 2 3]\n')
        f.write('AttributeBegin Translate 0 0.45 0 Shape "sphere" "float radius" 0.4 AttributeEnd\n')
        f.write(body)

LIGHT = 'AreaLightSource "diffuse" "rgb L" [1 1 1] "string punkrayltexture" "glow"\n'

def particles(p, r, c, extra=''):
    return (LIGHT + 'Shape "punkrayparticles" "point3 P" [%s] "float radius" [%s] '
            '"string punkrayprimvars" ["glow" "3" ""] "float punkrayprimvar:glow" [%s] %s\n'
            % (arr(p), arr(r), arr(c), extra))

def spheres(p, r, c):
    return ''.join('AttributeBegin AreaLightSource "diffuse" "rgb L" [%s] Translate %s '
                   'Shape "sphere" "float radius" %.9g AttributeEnd\n' % (arr(c[i]), arr(p[i]), r[i])
                   for i in range(len(p)))

def attr(s):
    return 'AttributeBegin\n' + s + 'AttributeEnd\n'

# 1. Particles / pbrt spheres.
for fog in (False, True):
    s = '_fog' if fog else ''
    scene('part' + s, attr(particles(P, R, C)), fog)
    scene('sph' + s, spheres(P, R, C), fog)

# 2. Object instances (rotated, scaled evenly) / the spheres in place.
def inst(k):
    a, s, t = [(0, 0.5, (-1, 0.1, 0)), (70, 0.8, (1, 0.05, 0.4)), (200, 0.3, (0, 0.8, -1))][k]
    c, n = math.cos(math.radians(a)), math.sin(math.radians(a))
    return np.array([[c, 0, n], [0, 1, 0], [-n, 0, c]]), s, np.array(t)
body = 'ObjectBegin "cloud"\n' + particles(P, R, C) + 'ObjectEnd\n'
sph = ''
for k in range(3):
    M, s, t = inst(k)
    T = np.eye(4); T[:3, :3] = M * s; T[:3, 3] = t
    body += 'AttributeBegin Transform [%s] ObjectInstance "cloud" AttributeEnd\n' % arr(T.T)
    sph += spheres(P @ (M * s).T + t, R * s, C)
for fog in (False, True):
    s = '_fog' if fog else ''
    scene('inst' + s, body, fog)
    scene('instsph' + s, sph, fog)

# 3. An uneven instance scale: ellipsoids / fine tessellated ones.
E = np.array([[1.6, 0.3, 0], [0, 0.5, 0], [0, 0, 1.1]])
n8 = 8
big = R[:n8] * 5
T = np.eye(4); T[:3, :3] = E; T[:3, 3] = (0, 0.4, -0.6)
scene('ell', 'ObjectBegin "cloud"\n' + particles(P[:n8], big, C[:n8] / 10) + 'ObjectEnd\n'
      'AttributeBegin Transform [%s] ObjectInstance "cloud" AttributeEnd\n' % arr(T.T), spp=512)
nu, nv = 48, 24
uu, vv = np.meshgrid(np.arange(nu) * 2 * np.pi / nu, np.linspace(0, np.pi, nv + 1))
S = np.c_[(np.sin(vv) * np.cos(uu)).ravel(), np.cos(vv).ravel(), (np.sin(vv) * np.sin(uu)).ravel()]
idx = []
for j in range(nv):
    for i in range(nu):
        a, b = j * nu + i, j * nu + (i + 1) % nu
        c, d = a + nu, b + nu
        if j > 0: idx += [a, b, c]
        if j < nv - 1: idx += [b, d, c]
tri = S[np.array(idx).reshape(-1, 3)]
g = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
assert (np.einsum('ij,ij->i', g, tri.mean(1)) > 0).all()
# (radius that keeps the inscribed polyhedron's area)
fit = math.sqrt(4 * math.pi / (np.linalg.norm(g, axis=1).sum() / 2))
scene('elltri', ''.join(attr('AreaLightSource "diffuse" "rgb L" [%s]\nShape "trianglemesh" '
      '"point3 P" [%s] "integer indices" [%s]\n' % (arr(C[i] / 10), arr(
          (P[i] + fit * big[i] * S) @ E.T + T[:3, 3]), ' '.join(map(str, idx)))) for i in range(n8)),
      spp=512)

# 4. Moving particles (3 poses, bent paths) / the mean of static renders, and
# the moving cloud in a moving instance.
Q = [P, P + 0.5 * V + [0, 0.1, 0], P + V]
def at(t):
    return Q[0] + (Q[1] - Q[0]) * t * 2 if t < 0.5 else Q[1] + (Q[2] - Q[1]) * (t * 2 - 1)
mot = '"point3 punkraymotionP" [%s] "float motiontimes" [0 0.5 1]' % arr(np.r_[Q[1], Q[2]])
scene('mov', attr(particles(P, R, C, mot)), spp=512, shutter=True)
scene('movinst', 'ObjectBegin "cloud"\n' + particles(P, R, C, mot) + 'ObjectEnd\n'
      'AttributeBegin ActiveTransform StartTime Translate 0 0 0 ActiveTransform EndTime '
      'Translate 0.6 0.2 0 ActiveTransform All ObjectInstance "cloud" AttributeEnd\n',
      spp=512, shutter=True)
K = 32
for k in range(K):
    t = (k + 0.5) / K
    scene('st%02d' % k, attr(particles(at(t), R, C)), spp=32)
    scene('sti%02d' % k, attr(particles(at(t) + np.array([0.6, 0.2, 0]) * t, R, C)), spp=32)

# 5. Temperatures ("bool blackbody" primvar texture) / "blackbody L" lights.
T = rng.uniform(900, 9000, N)
tex = ('Texture "heat" "spectrum" "punkrayprimvar" "string primvar" "temperature" '
       '"bool blackbody" true "float scale" 2\n')
scene('bb', tex + attr('AreaLightSource "diffuse" "rgb L" [1 1 1] "string punkrayltexture" "heat" '
      '"float scale" 20\nShape "punkrayparticles" "point3 P" [%s] "float radius" [%s] '
      '"string punkrayprimvars" ["temperature" "1" ""] "float punkrayprimvar:temperature" [%s]\n'
      % (arr(P), arr(R), arr(T / 2))))
scene('bbsph', ''.join('AttributeBegin AreaLightSource "diffuse" "blackbody L" %.9g "float scale" 20 '
      'Translate %s Shape "sphere" "float radius" %.9g AttributeEnd\n' % (T[i], arr(P[i]), R[i])
      for i in range(N)))
