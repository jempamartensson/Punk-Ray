# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Motion blur of volumes, against still pictures along the way.

  hython tests/volumes/motion.py --make FILE.vdb
  python3 tests/volumes/motion.py DIR --vdb FILE.vdb --converter punkray_vdb2nvdb --bin DIR_OF_punkray [--modes volpath,wavefront,gpu]

Smoke that moves with its velocities, or with its own transform, while the shutter is open is the mean
of the same smoke standing still at each moment. Still smoke needs no velocities: a constant velocity is
a shift, one that grows from the middle (v = a x) is a stretch. Exit 0 on pass."""
import argparse, hashlib, math, os, re, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import numpy as np
ap = argparse.ArgumentParser()
ap.add_argument('dir', nargs='?'); ap.add_argument('--make'); ap.add_argument('--vdb'); ap.add_argument('--converter')
ap.add_argument('--bin'); ap.add_argument('--modes', default='volpath,wavefront,gpu'); ap.add_argument('--only', default='')
ap.add_argument('--spp', type=float, default=1); ap.add_argument('--steps', type=int, default=16); ap.add_argument('--keep', action='store_true'); ap.add_argument('--scenes', default='', help='only write the scenes there, for another machine')
ap.add_argument('--from', dest='made', default='', help='judge pictures another machine made (motion_CASE_sSEED.pfm)')
a = ap.parse_args()
V = (.5, .2, 0); G = (.5, .25, 0)  # units per unit of time; G: x the position
if a.make:
    import hou
    geo = hou.node('/obj').createNode('geo'); merge = geo.createNode('merge')
    blob = 'float r = length(@P * set(1, 1.3, 1)); '
    fields = [('density', 0, blob + '@density = r < .4 ? 3 + 3 * sin(@P.x * 23) * sin(@P.y * 17) : 0;'),
              ('heat', 0, blob + '@heat = r < .3 ? 1 + .5 * sin(@P.x * 19) : 0;'),
              ('size', 0, blob + '@size = r < .45 ? 1e-5 * exp(@P.x * 3) : 0;'),
              ('shift', 1, 'v@shift = set(%g, %g, %g);' % V), ('stretch', 1, 'v@stretch = @P * set(%g, %g, %g);' % G)]
    k = 0
    for name, vector, code in fields:
        v = geo.createNode('volume'); v.parm('name').set(name); v.parm('samplediv').set(40)
        if vector: v.parm('rank').set('vector')
        w = geo.createNode('volumewrangle'); w.setInput(0, v); w.parm('snippet').set(code)
        c = geo.createNode('convertvdb'); c.setInput(0, w); c.parm('conversion').set('vdb')
        if vector:
            m = geo.createNode('vdbvectormerge')
            for i in 'xyz': m.parm(f'{i}group').set(f'@name={name}.{i}')
            m.parm('merge_name').set(name); m.setInput(0, c); c = m
        merge.setInput(k, c); k += 1
    g = merge.geometry(); print([(p.attribValue('name'), str(p.dataType()) if hasattr(p, 'dataType') else '') for p in g.prims()], merge.errors()); g.saveToFile(a.make); sys.exit()
D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True); N = 64; T0, T1 = -.25, .75  # the shutter; the grids hold at 0
nv = {}
for name, vel in (('still', ''), ('shift', 'shift'), ('stretch', 'stretch')):
    nv[name] = f'{D}/{name}.nvdb'; t = time.time()
    r = subprocess.run([a.converter, *(['--velocity', vel, str(T0), str(T1)] if vel else []), a.vdb, nv[name], 'density', 'heat', 'size'], capture_output=True, text=True)
    if r.returncode or r.stderr: sys.exit(f'converter: {r.returncode} {r.stderr}')
    print(f'{name}: {open(nv[name] + ".bbox").read().strip()}  {os.path.getsize(nv[name]) / 1e6:.1f} MB {time.time() - t:.2f} s')
def mat(t=(0, 0, 0), s=(1, 1, 1), rot=0):  # row vectors, as pbrt's files: scale, turn about z, shift
    c, q = math.cos(math.radians(rot)), math.sin(math.radians(rot))
    return np.diag([*s, 1.]) @ np.array([[c, q, 0, 0], [-q, c, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]) @ np.array([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [*t, 1]])
nums = lambda m: ' '.join(f'{x:.9g}' for x in np.ravel(m))
shift = lambda t: mat(t=[v * t for v in V]); stretch = lambda t: mat(s=[1 + g * t for g in G])
turn = lambda t: mat(t=(.4 * (t - T0), 0, 0), rot=70 * (t - T0))  # from shutter open
def box(r, z0=None, z1=None):
    x = [-r, r]; z = [z0 if z0 is not None else -r, z1 if z1 is not None else r]
    P = [(x[i in (1, 2)], x[i > 1], z[k]) for k in (0, 1) for i in range(4)]
    return f'Shape "trianglemesh" "integer indices" [0 2 1 0 3 2 4 5 6 4 6 7 0 5 4 0 1 5 3 6 2 3 7 6 0 7 3 0 4 7 1 6 5 1 2 6] "point3 P" [{nums(P)}]'
SMOKE = '"rgb sigma_a" [.5 1 1.5] "rgb sigma_s" [2 1.5 1] "float g" .3 "float Lescale" 0'
FIRE = '"rgb sigma_a" [.1 .1 .1] "rgb sigma_s" [.3 .3 .3] "float scale" 1 "bool punkraypyro" true "bool punkrayfire" true "float punkrayfireintrange" [0 1.5] "float punkrayfireintscale" 3 "float punkrayfirecolorrange" [0 1] "rgb punkrayfirecolor0" [1 .5 .2] "rgb punkrayfirecolor1" [1 .5 .2]'
SIZES = '"string particleamount" "volumefraction" "string particle" "water" "float particleamountscale" 1e-5 "float particlediameter" 20 "string particlesizegrid" "size" "float particlesizescale" 2e6'
SKY = 'AttributeBegin LightSource "infinite" "rgb L" [.3 .4 .5] AttributeEnd LightSource "distant" "point3 from" [1 1 1] "rgb L" [2 2 2]\n'
FLOOR = 'AttributeBegin Material "diffuse" "rgb reflectance" [.7 .7 .7] Shape "bilinearmesh" "point3 P" [-2 -2 -.8  2 -2 -.8  -2 2 -.8  2 2 -.8] AttributeEnd\n'
def scene(text, kind, grid, still=np.eye(4), moving=None, other='', spp=256, base=np.eye(4)):
    m = [f'"string type" "nanovdb" "string filename" "{nv[grid]}" "string temperaturename" "heat_" {text}'.replace('"heat_"', '"temperature"' if 'fire' in text else '"none"')]
    if grid != 'still': m.append(f'"float velocityscale" 1 "float punkrayshutter" [{T0} {T1}]')
    if moving:
        ts = np.linspace(T0, T1, 5); m.append(f'"float punkraymotiontimes" [{nums(ts)}] "float punkraymotion" [{" ".join(nums(moving(t)) for t in ts)}]')
    return f'''LookAt 0 0 5  0 0 0  0 1 0
Camera "orthographic" "float screenwindow" [-1.1 1.1 -1.1 1.1] "float shutteropen" {T0} "float shutterclose" {T1}
Film "rgb" "integer xresolution" {N} "integer yresolution" {N} "string filename" "x.pfm" "bool savefp16" false
PixelFilter "box" "float xradius" .5 "float yradius" .5
Sampler "independent" "integer pixelsamples" {max(1, int(spp * a.spp))}
Integrator "volpath" "integer maxdepth" 6
WorldBegin
{kind}{other}AttributeBegin
Transform [{nums(still @ base)}]
MakeNamedMedium "m" {" ".join(m)}
Transform [{nums(np.eye(4))}]
MediumInterface "m" "" Material "interface" {box(1.5, -.75, .75)}
AttributeEnd
'''
FOG = f'MakeNamedMedium "fog" "string type" "homogeneous" "rgb sigma_a" [.1 .1 .1] "rgb sigma_s" [.4 .4 .4]\nAttributeBegin MediumInterface "fog" "" Material "interface" {box(.6)} AttributeEnd\n'
BASE = mat(t=(-.2, .1, 0), rot=20)
cases = [('shift', dict(text=SMOKE, kind=SKY, grid='shift'), shift), ('stretch', dict(text=SMOKE, kind=SKY, grid='stretch'), stretch),
         ('turn', dict(text=SMOKE, kind=SKY, grid='still', moving=turn, base=BASE), turn),
         ('shift_turn', dict(text=SMOKE, kind=SKY, grid='shift', moving=turn), lambda t: shift(t) @ turn(t)),
         ('fire_shift', dict(text=FIRE, kind=FLOOR, grid='shift'), shift), ('fire_turn', dict(text=FIRE, kind=FLOOR, grid='still', moving=turn, base=BASE), turn),
         ('fire_nolight', dict(text=FIRE + ' "bool punkrayfirelight" false', kind=FLOOR, grid='shift'), shift),
         ('sizes_shift', dict(text=SIZES, kind=SKY, grid='shift'), shift), ('overlap_shift', dict(text=SMOKE, kind=SKY, grid='shift', other=FOG), shift),
         ('fire_overlap', dict(text=FIRE, kind=FLOOR, grid='shift', other=FOG), shift)]
def pfm(f):
    with open(f, 'rb') as h: h.readline(); w, n = map(int, h.readline().split()); s = float(h.readline()); d = np.frombuffer(h.read(), '<f4' if s < 0 else '>f4')
    return d.reshape(n, w, -1)[:, :, :3].astype(float)
EXE = lambda m: a.bin + ('/punkray-hip' if m == 'gpu' else '/punkray'); FLAG = {'volpath': [], 'wavefront': ['--wavefront'], 'gpu': ['--gpu']}
def render(name, text, m, seed):
    p = f'{D}/{name}'; open(p + '.pbrt', 'w').write(text)
    r = subprocess.run([EXE(m), '--quiet', '--seed', str(seed), *FLAG[m], '--nthreads', '8', '--outfile', p + '.pfm', p + '.pbrt'], capture_output=True, text=True)
    msg = (r.stdout + r.stderr).strip()
    if msg and seed < 2: print('   ', name, msg.split('\n')[0][:220])
    if r.returncode or not os.path.exists(p + '.pfm'): sys.exit(f'{name} {m}: FAILED rc {r.returncode} {msg[:400]}')
    i = pfm(p + '.pfm')
    if not a.keep: os.remove(p + '.pfm')
    return i
B = lambda i: i.reshape(8, N // 8, 8, N // 8, 3).mean((1, 3)); bad = 0
for name, kw, still in cases:
    if not re.search(a.only, name): continue
    if a.scenes:
        for k in (1, 2, 3, 4): open(f'{a.scenes}/motion_{name}_s{k}.pbrt', 'w').write(scene(**dict(kw, spp=128)))
        continue
    flat = dict(kw, grid='still', moving=None)
    # Still pictures at the middle of each step; always on the CPU (with its own noise from two halves).
    # Kept for the next run with the same scenes.
    texts = [scene(still=still(T0 + (k + .5) / a.steps * (T1 - T0)), **dict(flat, spp=64)) for k in range(a.steps)]
    kept = f'{D}/{name}_{hashlib.sha1("".join(texts).encode()).hexdigest()[:12]}.npy'
    if not os.path.exists(kept):
        with ThreadPoolExecutor(3) as ex: np.save(kept, np.mean(list(ex.map(lambda k: render(f'{name}_ref{k}', texts[k], 'volpath', 10 + k), range(a.steps))), 0))
    want = B(np.load(kept)); line = f'{name:14}'
    frozen = B(render(f'{name}_frozen', scene(still=still(0 if not kw.get('moving') else T0), **dict(flat, spp=32)), 'volpath', 5))
    for m in a.modes.split(','):
        runs = [B(pfm(f'{a.made}/motion_{name}_s{s}.pfm')) for s in (1, 2, 3, 4)] if a.made else [B(render(f'{name}_{m}', scene(**dict(kw, spp=128)), m, s)) for s in (1, 2, 3, 4)]
        i = np.mean(runs, 0); se = np.std(runs, 0, ddof=1) / 2; d = i - want
        level = want.mean(); rms = np.sqrt((d ** 2).mean()) / level * 100; noise = np.sqrt((se ** 2).mean()) / level * 100
        mean = (i.mean() / level - 1) * 100; e = np.std([r.mean() for r in runs], ddof=1) / 2 / level * 100
        wrong = rms > 2.2 * noise + .5 or abs(mean) > 4 * e + .25; bad += wrong
        line += f'  {m} mean {mean:+.2f}% (se {e:.2f}) blocks {rms:.2f}% (noise {noise:.2f}){" *" if wrong else ""}'
    print(line + f'  [still: {np.sqrt(((frozen - want) ** 2).mean()) / want.mean() * 100:.0f}% off]', flush=True)
print('wrong:', bad); sys.exit(bad > 0)
