#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Volumes against physics (CLOSUREPLAN 2b.7, V0). What is right comes from optics.py, never from another renderer.
  run.py OUT [--modes volpath,wavefront,gpu] [--only REGEX] [--spp 1] [--jobs 6] [--vdb FILE.vdb --converter punkray_vdb2nvdb]
PUNKRAY_BIN = folder with punkray and punkray-hip. A case passes within 0.5%, or within 4 standard errors of its own noise where
that is more (marked ~). Cases of a later phase (V1 ...) are expected to be wrong until it is built and don't count."""
import argparse, os, re, subprocess, sys, time
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from functools import partial
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import optics as O
ap = argparse.ArgumentParser(); ap.add_argument('out'); ap.add_argument('--modes', default='volpath,wavefront,gpu')
ap.add_argument('--only', default=''); ap.add_argument('--vdb', default='')  # (from make_vdb.py)
ap.add_argument('--converter', default='punkray_vdb2nvdb'); ap.add_argument('--from', dest='made', default='', help='judge pictures another machine made (NAME.pfm) instead of rendering'); ap.add_argument('--scenes', action='store_true', help='only write the scenes'); ap.add_argument('--spp', type=int, default=1); ap.add_argument('--jobs', type=int, default=6)
a = ap.parse_args(); out = os.path.abspath(a.out); os.makedirs(out, exist_ok=True); modes = a.modes.split(',')
B = os.path.expanduser('~/dev/pbrt_hydra/build'); PB = os.environ.get('PUNKRAY_BIN')
EXE = lambda m: (f'{PB}/punkray-hip' if m == 'gpu' else f'{PB}/punkray') if PB else (f'{B}/pbrt-hip/punkray-hip' if m == 'gpu' else f'{B}/pbrt/punkray')
FLAG = {'volpath': [], 'wavefront': ['--wavefront'], 'gpu': ['--gpu']}
N, W = 1024, 50  # pixels (many, with few samples each: the wavefront and the GPU take a sample of every pixel per pass); half the width of "endless" slabs. (Not 1e4: positions are 32-bit, and a slab 1 thick between faces that wide
# lost 1-3% of its light; lamps 1e5 wide were up to 25% wrong. Physics checked with slabs of 50, 100 and 1000)

def pfm(p):
    with open(p, 'rb') as f:
        c = 3 if f.readline().strip() == b'PF' else 1; w, h = map(int, f.readline().split()); s = float(f.readline())
        return np.frombuffer(f.read(), '<f4' if s < 0 else '>f4').reshape(h, w, c).astype(float)
def spec(nm, v): return '[' + ' '.join(f'{x:g} {y:.7g}' for x, y in zip(nm, v)) + ']'
def flat(v): return f'[200 {v:g} 1200 {v:g}]'
def scene(world, eye, bands=None, depth=2000, spp=1, size=.5, at='0 0 0'):
    film = f'"string sensor" "punkraybands" "float punkraysensorbands" [{" ".join(f"{b} 4" for b in bands)}]' if bands else ''
    return f'''LookAt {eye} {at} 0 1 0
Camera "orthographic" "float screenwindow" [{-size} {size} {-size} {size}]
Film "rgb" {film} "integer xresolution" {N} "integer yresolution" {N} "string filename" "x.pfm" "float maxcomponentvalue" 1e9 "bool savefp16" false
PixelFilter "box" "float xradius" 0.5 "float yradius" 0.5
Sampler "independent" "integer pixelsamples" {max(1, int(a.spp * spp))}
Integrator "volpath" "integer maxdepth" {depth}
WorldBegin
''' + world
def sheet(z, w=W): return f'Shape "bilinearmesh" "point3 P" [{-w} {-w} {z} {w} {-w} {z} {-w} {w} {z} {w} {w} {z}]\n'
def lamp(z, s=flat(1)): return f'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" {flat(0)}\nAreaLightSource "diffuse" "spectrum L" {s} "bool twosided" true\n{sheet(z, 10 * W)}AttributeEnd\n'
def box(x0, x1, y0, y1, z0, z1):  # facing out
    P = [(x, y, z) for z in (z0, z1) for y in (y0, y1) for x in (x0, x1)]
    return f'Shape "trianglemesh" "point3 P" [{" ".join(f"{c:g}" for p in P for c in p)}] "integer indices" [0 2 3 0 3 1 4 5 7 4 7 6 0 1 5 0 5 4 2 6 7 2 7 3 0 4 6 0 6 2 1 3 7 1 7 5]\n'
def homog(name, sa, ss=flat(0), g=0, more=''): return f'MakeNamedMedium "{name}" "string type" "homogeneous" "spectrum sigma_a" {sa} "spectrum sigma_s" {ss} "float g" {g} {more}\n'
def filled(name, shape, outside=''): return f'AttributeBegin\nMediumInterface "{name}" "{outside}"\nMaterial "interface"\n{shape}AttributeEnd\n'
def wide(z0, z1, w=W): return box(-w, w, -w, w, z0, z1)
SKY = f'LightSource "infinite" "spectrum L" {flat(1)}\n'  # even, from everywhere; a black sheet close to the slab takes away one half
def dark(z): return f'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" {flat(0)}\n{sheet(z, 8 * W)}AttributeEnd\n'

cases = []  # name, scene, scene it is divided by (or None), what is right (per colour), phase it waits for
def add(name, text, ref, want, waits=''): cases.append((name, text, ref, np.broadcast_to(np.asarray(want, float), 3), waits))
def eye(mu, h=2): return f'{h * np.sqrt(1 - mu * mu) / mu:.9g} 0 {h}'

# 1 Beer-Lambert: what gets through is exp(-optical depth)
add('ref_lamp', scene(lamp(-10), eye(1), spp=8), None, 0)
add('ref_sky', scene(SKY, eye(1), spp=8), None, 0)
for t in (.3, 2, 5):
    for mu in ((1, .5) if t < 5 else (1,)): add(f'beer_{t}_cos{mu}', scene(lamp(-10) + homog('m', flat(t)) + filled('m', wide(-1, 0)), eye(mu), spp=4 if t > 4 or t / mu > 3 else 1), 'ref_lamp', np.exp(-t / mu))
rng = np.random.default_rng(3); D = np.concatenate([[0], rng.random(14) * 4, [0]])  # density by depth, linear between voxel centres
grid = lambda sa, d=D, more='': f'MakeNamedMedium "m" "string type" "uniformgrid" "spectrum sigma_a" {flat(sa)} "spectrum sigma_s" {flat(0)} "integer nx" 2 "integer ny" 2 "integer nz" {len(d)} ' \
    f'"point3 p0" [-8 -8 -1] "point3 p1" [8 8 0] "float density" [{" ".join(f"{v:.5f}" for v in np.repeat(d, 4))}] {more}\n'
gbox = box(-3, 3, -3, 3, -1, 0); tau = D.sum() / len(D)
for mu in (1, .8): add(f'beer_grid_cos{mu}', scene(lamp(-10) + grid(1) + filled('m', gbox), eye(mu)), 'ref_lamp', np.exp(-tau / mu))
# the same for shadow rays: a sun through the smoke onto a floor; the camera sits under the smoke
floor = 'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" [200 .5 1200 .5]\n' + sheet(-3) + 'AttributeEnd\n'
for mu in (1, .7):
    sun = f'LightSource "distant" "point3 from" [{np.sqrt(1 - mu * mu):.9g} 0 {mu}] "point3 to" [0 0 0]\n'; cam = lambda w: scene(sun + floor + w, '1 0 -2', at='0 0 -3', spp=.5)
    add(f'ref_sun_cos{mu}', cam(''), None, 0)
    add(f'shadow_cos{mu}', cam(homog('m', flat(1.5)) + filled('m', wide(-1, 0))), f'ref_sun_cos{mu}', np.exp(-1.5 / mu))
    add(f'shadow_grid_cos{mu}', cam(grid(1) + filled('m', box(-5, 5, -5, 5, -1, 0))), f'ref_sun_cos{mu}', np.exp(-tau / mu))

# 1b glow per unit length ("punkrayglow", MaterialX's volume node): by itself, in smoke, and with other smoke over part of it
glow = lambda sa=0: homog('g', flat(sa), more=f'"spectrum Le" {flat(1)} "float Lescale" .4 "bool punkrayglow" true') + filled('g', wide(-1, 0))
add('glow_clear', scene(glow(), eye(1)), 'ref_lamp', .4)
for mu in (1, .5): add(f'glow_smoke_cos{mu}', scene(glow(2), eye(mu)), 'ref_lamp', .2 * (1 - np.exp(-2 / mu)))
add('glow_overlap', scene(glow() + homog('m', flat(1)) + filled('m', wide(-.7, .3)), eye(1)), 'ref_lamp', .4 * (np.exp(-.3) * (1 - np.exp(-.7)) + .3 * np.exp(-1)))

# 2 scattering slabs under an even half-sky
for tau2, o, g in ((.5, 1, 0), (2, .9, 0), (2, 1, .8), (8, 1, 0), (8, .99, .8), (2, .9, -.3)):
    for mu in (1, .5):
        R, T = O.slab(tau2, o, g, mu); med = homog('m', flat(tau2 * (1 - o)), flat(tau2 * o), g) + filled('m', wide(-1, 0))
        add(f'slab_t{tau2}_a{o}_g{g}_cos{mu}_back', scene(SKY + dark(-1.5) + med, eye(mu)), 'ref_sky', R)
        add(f'slab_t{tau2}_a{o}_g{g}_cos{mu}_through', scene(SKY + dark(2.5) + med, eye(mu)), 'ref_sky', T)
for o in (.5, .9, .99):
    for mu in (1, .5): add(f'deep_a{o}_cos{mu}', scene(SKY + homog('m', flat(1 - o), flat(o)) + filled('m', wide(-60, 0, 2 * W)), eye(mu)), 'ref_sky', O.halfspace(o, mu))
bands = (640, 550, 460); add('ref_bands', scene(lamp(-10), eye(1), bands, spp=8), None, 0); add('ref_bands_sky', scene(SKY, eye(1), bands, spp=8), None, 0)
nm = np.arange(300, 1101, 5); ab = lambda l: .05 + 1.5 * (np.asarray(l) - 300) / 800  # absorbs red more: one path, several wavelengths
add('slab_colours_back', scene(SKY + dark(-1.5) + homog('m', spec(nm, ab(nm)), flat(3)) + filled('m', wide(-1, 0)), eye(1), bands, spp=2), 'ref_bands_sky', [O.slab(3 + ab(b), 3 / (3 + ab(b)), 0, 1)[0] for b in bands])
add('slab_colours_through', scene(SKY + dark(2.5) + homog('m', spec(nm, ab(nm)), flat(3)) + filled('m', wide(-1, 0)), eye(1), bands, spp=2), 'ref_bands_sky', [O.slab(3 + ab(b), 3 / (3 + ab(b)), 0, 1)[1] for b in bands])

# 3 a thick glowing gas of one temperature is a black body; a thin one 1 - exp(-optical depth) of it. A lamp of spectrum 1 has
# radiance 1 / CIE_Y_integral, a grid's black body is 1 at its peak
Y = 106.856895; fine = np.arange(300, 1101, 2.)
line = lambda b, f: (lambda l: np.average(f(l), weights=np.exp(-4 * np.log(2) * ((l - b) / 4) ** 2)))(np.arange(b - 6, b + 6.1, .5))
for T in (1500, 3000, 6500):
    peak = O.planck(2.897771955e6 / T, T)
    for t in (30, .5):
        d = np.full(16, 1.); d[[0, 1, -1, -2]] = 0; k = t / (d.sum() / 16)  # (temperature falls off in the outermost half voxel: no gas there)
        g = grid(k, d, f'"float temperature" [{" ".join([str(T)] * 64)}] "float Lescale" [{"1 " * 64}]')
        want = [Y * (1 - np.exp(-t)) * line(b, lambda l: O.planck(l, T)) / peak for b in bands]
        add(f'glow_grid_{T}K_depth{t}', scene(g + filled('m', gbox), eye(1), bands), 'ref_bands', want)
        # (without Lescale pbrt reads a grid of one voxel, which fades out from its middle)
        if T == 3000: add(f'glow_grid_noscale_depth{t}', scene(re.sub('"float Lescale" .*', '', g) + '\n' + filled('m', gbox), eye(1), bands), 'ref_bands', want)
    p = O.planck(fine, T)
    add(f'ref_glow_{T}K', scene(lamp(-10, spec(fine, p / p.max())), eye(1), bands, spp=8), None, 0)
    add(f'glow_{T}K_depth30', scene(homog('m', flat(30), more=f'"spectrum Le" {spec(fine, p / p.max())}') + filled('m', wide(-1, 0)), eye(1), bands), f'ref_glow_{T}K', 1)

# the same through NanoVDB, the grids Houdini's volumes become
if a.vdb:
    for n, grids in (('density', ['density']), ('gas', ['gas', 'temperature'])): subprocess.run([a.converter, a.vdb, f'{out}/{n}.nvdb', *grids], check=True)
    nano = lambda n, sa, more='': f'MakeNamedMedium "m" "string type" "nanovdb" "string filename" "{out}/{n}.nvdb" "spectrum sigma_a" {flat(sa)} "spectrum sigma_s" {flat(0)} {more}\n'
    vbox = box(-.95, .95, -.95, .95, -1, 0)
    for mu in (1, .9): add(f'beer_vdb_cos{mu}', scene(lamp(-10) + nano('density', 1) + filled('m', vbox), eye(mu), size=.2), 'ref_lamp', np.exp(-tau / mu))
    for t in (30, .5):
        add(f'glow_vdb_1500K_depth{t}', scene(nano('gas', t / .75, '"string temperaturename" "temperature" "float Lescale" 1') + filled('m', vbox), eye(1), bands), 'ref_bands',
            [Y * (1 - np.exp(-t)) * line(b, lambda l: O.planck(l, 1500)) / O.planck(2.897771955e6 / 1500, 1500) for b in bands])

# 3b fire (V3): soot of one temperature glows with its absorption (Dalzell and Sarofim's index) times Planck, in cd/m2
def soot_a(l):  # per metre for a share of space of 1
    t = np.array([[435.8, 1.57, .46], [450, 1.56, .50], [550, 1.57, .53], [650, 1.56, .52], [806.5, 1.57, .49], [2500, 2.04, 1.15]]).T
    m2 = (np.interp(l, t[0], t[1]) + 1j * np.interp(l, t[0], t[2])) ** 2; return 6 * np.pi * ((m2 - 1) / (m2 + 2)).imag / (np.asarray(l) * 1e-9)
sooty = lambda f, more='': f'"string particleamount" "soot" "float particleamountscale" {f:.9g} {more}'
soot_glow = lambda f, T, n, bright=1: [Y * bright * 683.002e-9 * line(b, lambda l: (1 - np.exp(-f * n * soot_a(l))) * O.planck(l, T)) for b in bands]
for T in (1200, 1800, 2400):
    for f in (5e-8, 1e-5): add(f'soot_{T}K_{f:g}', scene(homog('m', flat(3), flat(5), 0, sooty(f, f'"float soottemperature" {T}')) + filled('m', wide(-1, 0)), eye(1), bands), 'ref_bands', soot_glow(f, T, 1))
add('soot_centimetres', scene(homog('m', flat(3), flat(5), 0, sooty(1e-5, '"float soottemperature" 1800 "float particlemetersperunit" .01 "float firebrightness" .5')) + filled('m', wide(-1, 0)), eye(1), bands, spp=4), 'ref_bands', soot_glow(1e-7, 1800, 1, .5))
if a.vdb:  # (the grid's gas is .75 deep; 1500 K)
    for f in (5e-8, 1e-5): add(f'soot_vdb_{f:g}', scene(nano('gas', 7, '"string temperaturename" "temperature" ' + sooty(f)) + filled('m', vbox), eye(1), bands, spp=4), 'ref_bands', soot_glow(f, 1500, .75))
    # a wall it lights: sampled as a light, and only found by chance (the box holds the whole grid: a light shines from outside it too)
    wall = f'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" {flat(.5)}\n{sheet(-3)}AttributeEnd\n'
    for n, l in (('ref_soot_wall', 'false'), ('soot_vdb_wall', 'true')):
        add(n, scene(wall + nano('gas', 7, f'"string temperaturename" "temperature" "bool firelight" {l} ' + sooty(5e-7)) + filled('m', box(-1.05, 1.05, -1.05, 1.05, -1, 0)), '0 0 -1.5', bands, spp=8 if l == 'false' else 2, at='0 0 -3'), 'ref_soot_wall' if l == 'true' else None, 1)
    # celsius: the scale and offset of the field
    add('soot_vdb_hotter', scene(nano('gas', 7, '"string temperaturename" "temperature" "float temperaturescale" 1.2 "float temperatureoffset" -100 ' + sooty(5e-8)) + filled('m', vbox), eye(1), bands, spp=4), 'ref_bands', soot_glow(5e-8, 1920, .75))

# 4 pure water: what 1 m and 10 m let through
wnm, wa = O.WATER.T
for bset, tag in (((640, 550, 450), 'visible'), ((850, 750, 700), 'infrared')):
    add(f'ref_water_{tag}', scene(lamp(-20), eye(1), bset, spp=8), None, 0)
    for m in ((1, 10) if tag == 'visible' else (.1, 1)):
        add(f'water_{tag}_{m}m', scene(lamp(-20) + homog('w', spec(wnm, wa)) + filled('w', wide(-m, 0)), eye(1), bset, spp=4), f'ref_water_{tag}',
            [line(b, lambda l: np.exp(-O.water_a(l) * m)) for b in bset])

# 9 the renderer's own water (V4): the beam through a slab, with Jerlov's types and what may be in it; then a slab with water's surface,
# which bends the path, reflects at both faces and absorbs in between
for tag, more, m in (('pure', {}, 10), ('IB', dict(type='IB'), 5), ('III', dict(type='III'), 1), ('5C', dict(type='5C'), .5), ('9C', dict(type='9C'), .3),
                     ('mixed', dict(chlorophyll=2., dissolved=.3, sediment=1.5), 1)):
    med = 'MakeNamedMedium "w" "string type" "water" ' + ' '.join(f'"string watertype" "{v}"' if k == 'type' else f'"float {k}" {v}' for k, v in more.items()) + '\n'
    add(f'body_{tag}', scene(lamp(-20) + med + filled('w', wide(-m, 0)), eye(1), (640, 550, 450), depth=0, spp=4), 'ref_water_visible',
        [line(b, lambda l: np.exp(-sum(O.water_body(l, **more)) * m)) for b in (640, 550, 450)])
add('body_centimetres', scene(lamp(-20) + 'MakeNamedMedium "w" "string type" "water" "string watertype" "III" "float metersperunit" .01\n' + filled('w', wide(-10, 0)), eye(1), (640, 550, 450), depth=0, spp=4),
    'ref_water_visible', [line(b, lambda l: np.exp(-sum(O.water_body(l, type='III')) * .1)) for b in (640, 550, 450)])
def pane(l, mu, m):
    n = O.water_n(l) / 1.000273; ct = np.sqrt(1 - (1 - mu * mu) / n ** 2); a = np.exp(-O.water_a(l) * m / ct); r = lambda p, q: ((p - q) / (p + q)) ** 2
    # (Light is taken as unpolarized at each face, as the renderer does: with polarization .9% more gets through at cos .4.)
    R = (r(mu, n * ct) + r(ct, n * mu)) / 2; return (1 - R) ** 2 * a / (1 - (R * a) ** 2)
surf = (750, 650, 550); add('ref_surface', scene(lamp(-20), eye(1), surf, spp=8), None, 0)  # (red: hardly any scattering by molecules)
for mu in (1, .4):
    glass = 'AttributeBegin\nMediumInterface "w" ""\nMaterial "dielectric" "spectrum eta" "water"\n' + wide(-.5, 0) + 'AttributeEnd\n'
    add(f'surface_cos{mu}', scene(lamp(-10) + dark(8) + 'MakeNamedMedium "w" "string type" "water"\n' + glass, eye(mu), surf, spp=8), 'ref_surface',
        [line(b, lambda l: pane(l, mu, .5)) for b in surf])

# water in a glass: the glass reaches .2 into the water and wins there (nested dielectrics); light meets air, glass, water, air
def glass_of_water(l):
    n = [1, 1.5, O.water_n(l) / 1.000273, 1]; R = [((p - q) / (p + q)) ** 2 for p, q in zip(n, n[1:])]; r, t = R[0], 1 - R[0]  # (r: seen from below)
    for k, a in ((1, 1.), (2, np.exp(-O.water_a(l) * .5))): r, t = r * a * a, t * a; t, r = t * (1 - R[k]) / (1 - r * R[k]), R[k] + (1 - R[k]) ** 2 * r / (1 - r * R[k])
    return t
nested = lambda med, eta, p, i, z0, z1: f'AttributeBegin\nMediumInterface "{med}" ""\nMaterial "dielectric" {eta}\n' + wide(z0, z1).replace('"trianglemesh"', f'"trianglemesh" "integer punkraydielectricpriority" {p} "integer punkrayprimid" {i}') + 'AttributeEnd\n'
add('water_in_glass', scene(lamp(-10) + dark(8) + 'MakeNamedMedium "w" "string type" "water"\n' + nested('', '"float eta" 1.5', 0, 1, -1, 0) + nested('w', '"spectrum eta" "water"', 1, 2, -1.5, -.8), eye(1), surf, spp=8),
    'ref_surface', [line(b, glass_of_water) for b in surf])

# 7 overlap: two media in one place are one with the summed coefficients. The right picture says so by hand; the other leaves it to
# the renderer (V1)
A, C, S = (flat(.2), flat(1)), (flat(1), flat(.5)), (flat(1.2), flat(1.5))
for g in (0, .6):
    mm = homog('a', *A, g) + homog('b', *C, g) + homog('ab', *S, g); L = lamp(10) + lamp(-10, flat(.3))
    ball = lambda r: f'Shape "sphere" "float radius" {r}\n'
    add(f'ref_nested_g{g}', scene(L + mm + filled('a', ball(1)) + filled('ab', ball(.6), 'a'), eye(1, 3), size=1.05), None, 0)
    add(f'overlap_nested_g{g}', scene(L + mm + filled('a', ball(1)) + filled('b', ball(.6)), eye(1, 3), size=1.05), f'ref_nested_g{g}', 1)
    wall = lambda x: f'Shape "bilinearmesh" "point3 P" [{x} -1 -1 {x} 1 -1 {x} -1 1 {x} 1 1]\n'  # (faces +x)
    def tube(x0, x1): return f'Shape "trianglemesh" "point3 P" [{x0} -1 -1 {x1} -1 -1 {x0} 1 -1 {x1} 1 -1 {x0} -1 1 {x1} -1 1 {x0} 1 1 {x1} 1 1] "integer indices" [0 2 3 0 3 1 4 5 7 4 7 6 0 1 5 0 5 4 2 6 7 2 7 3]\n'
    split = filled('a', tube(-1, -.3)) + filled('ab', tube(-.3, .3)) + filled('b', tube(.3, 1)) + filled('', wall(-1), 'a') + filled('a', wall(-.3), 'ab') + filled('ab', wall(.3), 'b') + filled('b', wall(1))
    add(f'ref_boxes_g{g}', scene(L + mm + split, '1.5 .7 3', size=1.6), None, 0)
    add(f'overlap_boxes_g{g}', scene(L + mm + filled('a', box(-1, .3, -1, 1, -1, 1)) + filled('b', box(-.3, 1, -1.0002, 1.0002, -1.0002, 1.0002)), '1.5 .7 3', size=1.6), f'ref_boxes_g{g}', 1)

# different phase functions and colours: light scattered once from a slab under a sun, by hand. The camera is on the sun's side
hg = lambda g, c: (1 - g * g) / (4 * np.pi * (1 + g * g + 2 * g * c) ** 1.5)  # (c = cos between the two directions away from the point)
m0, mu = .8, .6; sun = f'LightSource "distant" "point3 from" [{np.sqrt(1 - m0 * m0):.9g} 0 {m0}] "point3 to" [0 0 0]\n'
cosv = m0 * mu + np.sqrt(1 - m0 * m0) * np.sqrt(1 - mu * mu); add('ref_once', scene(sun + 'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" [200 .5 1200 .5]\n' + sheet(0) + 'AttributeEnd\n', eye(mu), bands), None, 0)
up, down = lambda l: .1 + (np.asarray(l) - 300) / 800, lambda l: 1.1 - (np.asarray(l) - 300) / 800
two = [(up, .6), (down, -.5)]; one_ = lambda i: homog('ab'[i], spec(nm, .3 * two[i][0](nm)), spec(nm, two[i][0](nm)), two[i][1]) + filled('ab'[i], wide(-1 - i / 5000, i / 5000))
def once(b):
    ss = [f(b) for f, _ in two]; st = 1.3 * sum(ss); path = 1 / mu + 1 / m0
    return sum(s_ * hg(g, cosv) for s_, (_, g) in zip(ss, two)) / st / mu / path * (1 - np.exp(-st * path)) / (m0 * .5 / np.pi)
add('overlap_phases', scene(sun + one_(0) + one_(1), eye(mu), bands, depth=1, spp=2), 'ref_once', [once(b) for b in bands])
# grids: absorption adds up along the ray, seen and for shadows; two half clouds that also glow are one cloud
add('overlap_grid_gas', scene(lamp(-10) + grid(.6) + filled('m', gbox) + homog('h', flat(.7)) + filled('h', wide(-.8, -.2)), eye(.8), spp=2), 'ref_lamp', np.exp(-(.6 * tau + .7 * .6) / .8))
add('overlap_shadow', scene(sun + floor + grid(.6) + filled('m', box(-8, 8, -8, 8, -1, 0)) + homog('h', flat(.7)) + filled('h', wide(-.8, -.2)), '1 0 -2', at='0 0 -3'), 'ref_shadow', np.exp(-(.6 * tau + .7 * .6) / m0))
add('ref_shadow', scene(sun + floor, '1 0 -2', at='0 0 -3'), None, 0)
E = np.random.default_rng(4).random((8, 8, 8)); E = ' '.join(f'{v:.4f}' for v in E.ravel());  # (a box larger than its grid is empty out there)
cloud = lambda n, k, g=.4, w=1: f'MakeNamedMedium "{n}" "string type" "uniformgrid" "spectrum sigma_a" {flat(k * .5)} "spectrum sigma_s" {flat(k * 2)} "float g" {g} "integer nx" 8 "integer ny" 8 "integer nz" 8 "point3 p0" [-1 -1 -1] "point3 p1" [1 1 1] "float density" [{E}] "spectrum Le" {flat(.5)}\n' + filled(n, box(-w, w, -w, w, -w, w))
add('ref_clouds', scene(lamp(10) + cloud('c', 1), eye(.8, 3), size=1.3), None, 0)
add('overlap_clouds', scene(lamp(10) + cloud('c', .25) + cloud('d', .75, w=1.001), eye(.8, 3), size=1.3), 'ref_clouds', 1)
add('overlap_eight', scene(lamp(10) + ''.join(cloud(f'c{i}', 1 / 8, w=1 + i / 1000) for i in range(8)), eye(.8, 3), size=1.3), 'ref_clouds', 1)
# a thing with an interior of its own standing in smoke: the smoke is still there for light that bounced off it, or left it
smoke = homog('b', *C); thing = lambda mi: f'AttributeBegin\n{mi}\nMaterial "diffuse" "spectrum reflectance" {flat(.8)}\n{ball(.5)}AttributeEnd\n'
add('ref_thing', scene(L + smoke + filled('b', ball(1)) + thing(''), eye(1, 3), size=1.05), None, 0)
add('overlap_thing', scene(L + smoke + homog('x', *A) + filled('b', ball(1)) + thing('MediumInterface "x" ""'), eye(1, 3), size=1.05), 'ref_thing', 1)
# nested dielectrics (of index 1: nothing else changes): their interior replaces the smoke, and "punkrayindielectric" media stay
tank = lambda w: 'AttributeBegin\nMediumInterface "a" ""\nMaterial "dielectric" "float eta" 1\nShape "sphere" "float radius" .6 "integer punkraydielectricpriority" 1\nAttributeEnd\n' + w
for inside, tag in (('', 'smoke'), ('"bool punkrayindielectric" true', 'bubbles')):
    media = homog('a', *A) + homog('b', *C, more=inside) + homog('ab', *S)
    add(f'ref_tank_{tag}', scene(L + media + filled('b', ball(1)) + filled('ab' if inside else 'a', ball(.6), 'b'), eye(1, 3), size=1.05), None, 0)
    add(f'overlap_tank_{tag}', scene(L + media + filled('b', ball(1)) + tank(''), eye(1, 3), size=1.05), f'ref_tank_{tag}', 1)

# 11 foam (V6): the beam through it, with little scattering and infrared light for what its water absorbs; then a sheet of it as a
# layer on a surface ("foam" in a closure) against the same sheet as a volume over that surface: paper, and water
foam_scattering = lambda D, e, g=.8: 1 / (D * (.14 / e + 1.5) * (1 - g))  # per metre: Vera et al. 2001
foam_path = lambda e: e / (e + .75 * (1 - e))  # Gittings et al. 2004
foam = lambda d, e, f=1, more='': f'"string particleamount" "foam" "float particleamountscale" {f:.9g} "float particlediameter" {d:.9g} "float foamliquid" {e} {more}'
add('foam_beam', scene(lamp(-20) + homog('m', flat(3), flat(5), 0, foam(5000, .05, .01)) + filled('m', wide(-1, 0)), eye(1), (640, 550, 450), depth=0, spp=4), 'ref_water_visible',
    [line(b, lambda l: np.exp(-.01 * (foam_scattering(.005, .05) + foam_path(.05) * O.water_a(l)))) for b in (640, 550, 450)])
add('foam_infrared', scene(lamp(-20) + homog('m', flat(3), flat(5), 0, foam(1e6, .3)) + filled('m', wide(-1, 0)), eye(1), (850, 750, 700), depth=0, spp=4), 'ref_water_infrared',
    [line(b, lambda l: np.exp(-(foam_scattering(1, .3) + foam_path(.3) * O.water_a(l)))) for b in (850, 750, 700)])
sky = 'LightSource "distant" "point3 from" [-1 .3 1] "point3 to" [0 0 0]\nLightSource "infinite" "spectrum L" ' + flat(.3) + '\n'
for base, under, lobe, tree in (('paper', 'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" ' + flat(.5) + '\n' + sheet(0) + 'AttributeEnd\n', '', 'b = oren_nayar_diffuse color=.5'),
                                ('water', 'AttributeBegin\nMaterial "dielectric" "float eta" 1.333\n' + sheet(0) + 'AttributeEnd\n' + dark(-1), dark(-1), 'b = dielectric ior=1.333 roughness=0,0 scatter_mode=RT')):
    for t in (.1, .5):
        add(f'ref_foam_{base}_{t}', scene(sky + under + homog('m', flat(0), flat(0), 0, foam(1e5, .1)) + filled('m', wide(1e-3, t)), eye(.8), (850, 750, 550), spp=2), None, 0)
        add(f'foam_layer_{base}_{t}', scene(sky + lobe + 'Texture "wa" "spectrum" "constant" "spectrum value" "water-absorption"\nAttributeBegin\n' +
            f'Material "punkrayclosure" "string closure" "a = dielectric ior=1 roughness=0,0 scatter_mode=RT; v = foam absorption=$0 diameter=.1 liquid=.1; f = layer top=a base=v thickness={t - 1e-3}; {tree}; m = layer top=f base=b; out bsdf=m" "texture input0" "wa"\n' + sheet(0) + 'AttributeEnd\n',
            eye(.8), (850, 750, 550), spp=2), f'ref_foam_{base}_{t}', 1)
# Furnace: foam that absorbs nothing on white paper under an even sky disappears, whatever its thickness, its wetness or how much it covers.
for t, e, c in ((.002, .05, 1), (.02, .05, 1), (.02, .3, 1), (.02, .05, .4), (.1, .05, 1), (.1, .3, 1)):
    add(f'foam_furnace_{t}_{e}_{c}', scene(SKY + 'AttributeBegin\nMaterial "punkrayclosure" "string closure" "a = dielectric ior=1 roughness=0,0 scatter_mode=RT; '
        f'v = foam absorption=0 diameter=.001 liquid={e}; f = layer top=a base=v thickness={t}; b = oren_nayar_diffuse color=1; m = layer top=f base=b; x = mix fg=m bg=b mix={c}; out bsdf=x"\n' + sheet(0) + 'AttributeEnd\n',
        eye(.6), spp=2), 'ref_sky', 1)

# 10 amounts of particles (V5): the beam through a share of space, or a number per cubic centimetre, of spheres 1 deep
am = (640, 550, 450)
def coefficients(kind, d, s, nm, mu=(0.,), **more):  # per metre for a share of space of 1: scattered, absorbed; the phase function
    P, sca, ab_ = O.particles(float(nm), kind, d, s, np.array(mu), sizes=301, **more); n = 4000; z = (np.arange(n) + .5) / n * 6 - 3
    f = .75 / (d / 2 * 1e-6) / np.mean(np.exp(-z * z / 2 + 3 * s * z)); return sca * f, ab_ * f, P
def size_at(q): return coefficients('bubble', q[0], .2, q[1], (np.cos(np.radians(138)),))
def ball_volume(d, s): z = (np.arange(4000) + .5) / 4000 * 6 - 3; return np.pi / 6 * (d * 1e-6) ** 3 * np.average(np.exp(3 * s * z), weights=np.exp(-z * z / 2))
amount = lambda kind, d, s, how, f, more='': f'"string particle" "{kind}" "float particlediameter" {d} "float particlespread" {s} "string particleamount" "{how}" "float particleamountscale" {f:.9g} {more}'
for tag, kind, d, s, how, f, mpu, more in (('bubbles', 'bubble', 40, .2, 'volumefraction', 1e-5, 1, {}), ('fog', 'water', 12, .3, 'number', 200, 1, {}), ('spray', 'water', 200, .4, 'volumefraction', 1e-4, 1, {}),
                                           ('soot', 'custom', .2, .2, 'volumefraction', 1e-7, 1, dict(index=1.8, absorption=.6)), ('centimetres', 'bubble', 40, .2, 'volumefraction', 1e-3, .01, {})):
    if not re.search(a.only, f'amount_{tag}'): continue
    text = amount(kind, d, s, how, f, ' '.join(f'"float particle{k}" {v}' for k, v in more.items()) + f' "float particlemetersperunit" {mpu}')
    share = f * 1e6 * ball_volume(d, s) if how == 'number' else f
    add(f'amount_{tag}', scene(lamp(-20) + homog('m', flat(3), flat(5), 0, text) + filled('m', wide(-1, 0)), eye(1), am, depth=0, spp=4), 'ref_water_visible', [np.exp(-share * mpu * sum(coefficients(kind, d, s, b, **more)[:2])) for b in am])
if a.vdb and re.search(a.only, 'amount_sizes amount_sizes_scattered foam_sizes'):  # an amount and a size that change with depth, in a VDB (make_vdb.py)
    subprocess.run([a.converter, a.vdb, f'{out}/bubbles.nvdb', 'bubbles', '', 'radius'], check=True)
    D = np.concatenate([[0], np.random.default_rng(3).random(14) * 4, [0]]) * 1e-5; R = 1e-5 * 6 ** np.linspace(0, 1, 16); R[[0, 1, -1]] = 0
    z = (np.arange(1600) + .5) / 100 - .5; i = np.floor(z).astype(int); w = z - i; pad = lambda v, k: np.where((k >= 0) & (k < 16), v[np.clip(k, 0, 15)], 0)
    f = pad(D, i) * (1 - w) + pad(D, i + 1) * w; r0, r1 = pad(R, i), pad(R, i + 1); share = (1 - w) * (r0 > 0) + w * (r1 > 0)
    d = np.where(share > 0, 2e6 * ((1 - w) * r0 + w * r1) / np.maximum(share, 1e-9), 30.)  # (voxels without a size don't count; 30 where all are)
    at = np.geomspace(d.min() * .999, d.max() * 1.001, 14); m_ = np.cos(np.radians(21)); beam, back = [], []
    with ProcessPoolExecutor(8) as ex: mies = list(ex.map(size_at, [(x, b) for b in am for x in at]))
    for k in range(3):
        c = mies[14 * k:14 * k + 14]
        ss = np.exp(np.interp(np.log(d), np.log(at), np.log([x[0] for x in c]))) * f; P = np.interp(np.log(d), np.log(at), [x[2][0] for x in c])
        tau = np.cumsum(ss[::-1])[::-1] / 1600 - ss / 3200; beam.append(np.exp(-ss.sum() / 1600)); back.append((ss * P * np.exp(-2 * tau / m_)).sum() / 1600 / m_ / (m_ * .5 / np.pi))
    med = f'MakeNamedMedium "m" "string type" "nanovdb" "string filename" "{out}/bubbles.nvdb" ' + amount('bubble', 30, .2, 'volumefraction', 1e-5, '"string particlesizegrid" "size" "float particlesizescale" 20') + '\n' + filled('m', box(-1.1, 1.1, -1.1, 1.1, -1.1, .1))
    add('amount_sizes', scene(lamp(-20) + med, eye(1), am, depth=0, spp=4), 'ref_water_visible', beam)
    foamed = f'MakeNamedMedium "m" "string type" "nanovdb" "string filename" "{out}/bubbles.nvdb" ' + foam(30, .05, 1e-5, '"string particlesizegrid" "size" "float particlesizescale" 20') + '\n' + filled('m', box(-1.1, 1.1, -1.1, 1.1, -1.1, .1))
    add('foam_sizes', scene(lamp(-20) + foamed, eye(1), am, depth=0, spp=4), 'ref_water_visible', np.exp(-(f * foam_scattering(d * 1e-6, .05)).sum() / 1600))
    sn = f'LightSource "distant" "point3 from" [{-np.tan(np.radians(21)):.9g} 0 1] "point3 to" [0 0 0]\n'
    add('ref_amount_scattered', scene(sn + 'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" [200 .5 1200 .5]\n' + sheet(0) + 'AttributeEnd\n', eye(m_), am, size=.05), None, 0)
    add('amount_sizes_scattered', scene(sn + med, eye(m_), am, depth=1, size=.05, spp=4), 'ref_amount_scattered', back)

# 8 particles (V2). Light scattered once by a slab under a sun, in directions such as the rainbow's (138 degrees); then the light
# that comes back from and through slabs that scatter it many times, where the phase function is smooth enough to do by hand
par = lambda kind, d, s, more='': f'"string phase" "mie" "string particle" "{kind}" "float particlediameter" {d} "float particlespread" {s} {more}'
sort = {'doublehg': ('"string phase" "doublehg" "float g2" -.4 "float phaseweight" .3', .7, lambda nm, c: (O.blend('doublehg', c, .7, -.4, .3), 1, 1)),
        'rayleigh': ('"string phase" "rayleigh"', 0, lambda nm, c: (O.blend('rayleigh', c), (550 / nm) ** 4, 1)),
        'droplets': ('"string phase" "droplets" "float particlediameter" 12', 0, lambda nm, c: (O.blend('droplets', c, d=12), 1, 1))}
for tag, kind, d, s, more in (('rain', 'water', 60, .1, {}), ('bubble', 'bubble', 40, .2, {}), ('dust', 'custom', .6, .3, dict(index=1.5, absorption=.01))):
    if not any(re.search(a.only, f'phase_{tag}_{x}') for x in (138, 100, 50, 'slab_back', 'slab_through')): continue
    nodes = np.append(np.polynomial.legendre.leggauss(400)[0] if tag == 'dust' else [], np.cos(np.radians([138, 100, 50])))  # (all angles in one go)
    with ProcessPoolExecutor(3) as ex: mies = dict(zip(bands, ex.map(partial(O.particles, kind=kind, diameter=d, spread=s, mu=nodes, **more), map(float, bands))))
    s5, a5 = mies[550][1:]
    def ask(nm, c, mies=mies, nodes=nodes, s5=s5, a5=a5, more=more):
        P, sca, ab_ = mies[int(nm)]; return P[np.abs(nodes[None] - np.asarray(c)[:, None]).argmin(1)], sca / s5, ab_ / a5 if more else 1
    sort[tag] = (par(kind, d, s, ' '.join(f'"float particle{k}" {v}' for k, v in more.items())), 0, ask)
for tag, (text, g, f) in sort.items():
    for deg in (138, 100, 50):  # scattered by; the sun and the camera to either side of the slab's axis
        half = np.radians((180 - deg) / 2); m_ = np.cos(half); sn = f'LightSource "distant" "point3 from" [{-np.tan(half):.9g} 0 1] "point3 to" [0 0 0]\n'
        if f'ref_phase_{deg}' not in {c[0] for c in cases}: add(f'ref_phase_{deg}', scene(sn + 'AttributeBegin\nMaterial "diffuse" "spectrum reflectance" [200 .5 1200 .5]\n' + sheet(0) + 'AttributeEnd\n', eye(m_), bands), None, 0)
        want = []
        for b in bands:
            P, rs, ra = f(float(b), np.array([np.cos(np.radians(deg))])); ss, st = .5 * rs, .5 * rs + .1 * ra
            want.append(ss * P[0] / st / 2 * (1 - np.exp(-2 * st / m_)) / (m_ * .5 / np.pi))
        add(f'phase_{tag}_{deg}', scene(sn + homog('m', flat(.1), flat(.5), g, text) + filled('m', wide(-1, 0)), eye(m_), bands, depth=1), f'ref_phase_{deg}', want)
    if tag in ('rain', 'bubble', 'droplets'): continue
    R, T = [], []
    for b in bands:
        P, rs, ra = f(float(b), np.cos(np.radians([100]))); ss, st = 2 * rs, 2 * rs + .1 * ra; r, t = O.slab(st, ss / st, 0, .8, moments=O.moments(lambda x: f(float(b), x)[0], nodes=400)); R.append(r); T.append(t)
    med = homog('m', flat(.1), flat(2), g, text) + filled('m', wide(-1, 0))
    add(f'phase_{tag}_slab_back', scene(SKY + dark(-1.5) + med, eye(.8), bands, spp=2), 'ref_bands_sky', R); add(f'phase_{tag}_slab_through', scene(SKY + dark(2.5) + med, eye(.8), bands, spp=2), 'ref_bands_sky', T)

pick = [c for c in cases if re.search(a.only, c[0])]
if not pick: sys.exit(f'no case matches {a.only}')
need = {c[2] for c in pick}; cases = [c for c in cases if c[0] in {p[0] for p in pick} | need]
for c in cases: open(f'{out}/{c[0]}.pbrt', 'w').write(c[1])
B8 = lambda i: i.mean(2).reshape(8, N // 8, 8, N // 8)
if a.scenes: print(len(cases), 'scenes'); sys.exit()
def render(name, m):
    if a.made:
        if not os.path.exists(f'{a.made}/{name}.pfm'): return 'FAILED no picture'
        i = pfm(f'{a.made}/{name}.pfm')
        return 'FAILED invalid pixels' if not np.isfinite(i).all() else (i.mean((0, 1)), i.std((0, 1)) / N, B8(i).mean((1, 3)), B8(i).std((1, 3)) / (N // 8))
    p = f'{out}/{name}.{m}'
    r = subprocess.run([EXE(m), '--quiet', '--seed', '1', '--nthreads', '5', *FLAG[m], '--outfile', p + '.pfm', f'{out}/{name}.pbrt'], capture_output=True, text=True)
    msg = (r.stdout + r.stderr).strip()
    if r.returncode or not os.path.exists(p + '.pfm'): return f'FAILED rc {r.returncode} {msg[:300]}'
    if msg and m == modes[0]: print('   ', name, msg.split('\n')[0][:200])
    i = pfm(p + '.pfm'); os.remove(p + '.pfm')
    if not np.isfinite(i).all(): return 'FAILED invalid pixels'
    return i.mean((0, 1)), i.std((0, 1)) / N, B8(i).mean((1, 3)), B8(i).std((1, 3)) / (N // 8)  # mean, its standard error, 8x8 blocks, theirs
res = {}
def lane(m):
    t0 = time.time()
    with ThreadPoolExecutor(1 if m == 'gpu' else a.jobs) as ex:
        for c, i in zip(cases, ex.map(lambda c: render(c[0], m), cases)): res[c[0], m] = i
    print(f'    {m}: {time.time() - t0:.0f} s', flush=True)
def off(i, ref, want):  # mean of the picture against what is right, per colour, %; its standard error
    return (i[0] / ref[0] / want - 1) * 100, np.hypot(i[1] / i[0].clip(1e-12), ref[1] / ref[0]) * 100
with ThreadPoolExecutor(2) as ex:  # the card beside the CPU
    list(ex.map(lambda ms: [lane(m) for m in ms], [[m for m in modes if m != 'gpu'], [m for m in modes if m == 'gpu']]))
bad = 0; waiting = {}
print(f'{"case":36}{"right":>10}' + ''.join(f'{m:>20}' for m in modes) + '   (off, %; * wrong, ~ within its noise)')
for name, _, ref, want, waits in cases:
    if ref is None:
        for m in modes:
            if isinstance(res[name, m], str): bad += 1; print(name, m, res[name, m])
        continue
    line_ = f'{name:36}{want[1]:10.5f}'
    for m in modes:
        i, r = res[name, m], res[ref, m]
        if isinstance(i, str) or isinstance(r, str): line_ += f'  {i if isinstance(i, str) else r}'; bad += 1; continue
        if name.startswith('overlap') and (want == 1).all():
            b = (i[2] / r[2].clip(1e-9) - 1) * 100; sb = np.hypot(i[3] / i[2].clip(1e-9), r[3] / r[2].clip(1e-9)) * 100; w = np.abs(b / sb.clip(1e-9)).argmax(); e = np.array([b.mean(), b.flat[w]]); s = np.array([np.sqrt((sb ** 2).sum()) / 64, sb.flat[w]])
        else: e, s = off(i, r, want)
        k = np.abs(e).argmax(); wrong = bool((np.abs(e) > np.maximum(1 if 'phase_rain' in name else .5, 4 * s)).any())  # (large drops: ripples no table or sum over sizes gets closer than about 1%)
        if waits: waiting.setdefault(waits, []).append(wrong)
        else: bad += wrong
        line_ += f'{e[k]:+11.2f} (se {s[k]:.2f})' + ('*' if wrong else '~' if abs(e[k]) > .5 else ' ')
    print(line_ + (f'  waits for {waits}' if waits else ''))
for w, v in waiting.items(): print(f'{w}: {len(v) - sum(v)} of {len(v)} right' + ('' if sum(v) else ': built, count them from now on'))
print('wrong or failed:', bad); sys.exit(bad > 0)
