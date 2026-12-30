# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# A thin sheet with gloss on both sides: a real slab (two dielectric surfaces, a scattering sheet between) against closures.
# Reflected (R) and transmitted (T) albedo: light from the viewer's side / the far side only. About a minute.
#   PBRT=<punkray> OUT=<work dir> python3 leaf_slab.py
import subprocess, sys, os, numpy as np
from concurrent.futures import ThreadPoolExecutor
D = os.path.abspath(os.environ['OUT']); P = os.environ.get('PBRT', 'punkray'); os.makedirs(D, exist_ok=True)
N = 256; u = (np.arange(N * 4) + .5) / (N * 2) - 1; X, Y = np.meshgrid(u, u)
up = (abs(X) + abs(Y) < 1).astype('f4').reshape(N, 4, N, 4).mean((1, 3))
for n, m in (('up', up), ('down', 1 - up)):
    with open(f'{D}/{n}.pfm', 'wb') as f:
        f.write(f'PF\n{N} {N}\n-1\n'.encode() + np.repeat(m[..., None], 3, 2).astype('<f4').tobytes())
def pfm(p):
    f = open(p, 'rb'); f.readline(); w, h = map(int, f.readline().split()); f.readline()
    return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)
Q = 'Shape "bilinearmesh" "point3 P" [-1 -1 %g 1 -1 %g -1 1 %g 1 1 %g]\n'
def quad(z): return Q % (z, z, z, z)
def run(name, body, mu, light, spp, depth):
    s = np.sqrt(1 - mu * mu)
    t = f'''LookAt {s*.05} 0 {mu*.05+.01}  0 0 .01  0 1 0
Camera "orthographic" "float screenwindow" [-1e-4 1e-4 -1e-4 1e-4]
Film "rgb" "integer xresolution" 32 "integer yresolution" 32 "string filename" "{D}/{name}.pfm"
Sampler "independent" "integer pixelsamples" {spp}
Integrator "volpath" "integer maxdepth" {depth} "bool regularize" false
WorldBegin
LightSource "infinite" "string filename" "{D}/{light}.pfm"
{body}'''
    open(f'{D}/{name}.pbrt', 'w').write(t)
    r = subprocess.run([P, '--quiet', '--nthreads', '4', f'{D}/{name}.pbrt'], capture_output=True, text=True)
    if r.returncode: sys.exit(name + ': ' + r.stderr[:400] + r.stdout[:400])
    a = pfm(f'{D}/{name}.pfm').reshape(-1, 3)
    return a.mean(0), a.std(0) / np.sqrt(len(a))
def slab(r, t, alpha, ior):
    g = f'Material "dielectric" "float eta" {ior} "float roughness" {alpha} "bool remaproughness" false\n'
    return (g + quad(.01) + f'Material "diffusetransmission" "rgb reflectance" [{r}] "rgb transmittance" [{t}] "float scale" 1\n' + quad(0)
            + g + 'ReverseOrientation\n' + quad(-.01))
def closure(text): return f'Material "punkrayclosure" "string closure" "{text}"\n' + quad(0)
if __name__ == '__main__':
    K = .596357942; C = np.array([.5, .5, .5]); A = C / (1 - K * (1 - C)); s = lambda v: ' '.join('%.6f' % x for x in v); c = lambda v: ','.join('%.6f' % x for x in v)
    def pair(m, a): # share m of leaf; closure and the real slab
        i = f'internal_reflection={K}'
        return (closure(f'n0 = oren_nayar_diffuse color={c(C)} {i}; n1 = translucent color={c(C)} {i} back_reflection={K}; n2 = mix fg=n1 bg=n0 mix={m}; '
                f'n3 = dielectric ior=1.5 roughness={a},{a} scatter_mode=R; n4 = layer top=n3 base=n2; out bsdf=n4'), 2048), (slab(s(A * (1 - m)), s(A * m), a, 1.5), 4096)
    B = {'white': ('Material "diffuse" "rgb reflectance" [1 1 1]\n' + quad(0), 256)}
    for m in (.5, 1): B[f'closure m{m}'], B[f'real    m{m}'] = pair(m, .09)
    B['closure rough'], B['real    rough'] = pair(.5, .4)
    J = [(n, mu, l) for n in B for mu in (.95, .5, .2) for l in ('up', 'down')]
    with ThreadPoolExecutor(6) as ex:
        R = dict(zip(J, ex.map(lambda j: run('e%d_%g_%s' % (list(B).index(j[0]), j[1], j[2]), B[j[0]][0], j[1], j[2], B[j[0]][1], 2000), J)))
    w = R['white', .95, 'up'][0]
    for n in list(B)[1:]:
        print('%-14s' % n + '   '.join('mu %.2f R %s T %s' % (mu, (R[n, mu, 'up'][0] / w).round(3), (R[n, mu, 'down'][0] / w).round(3)) for mu in (.95, .5, .2)))
