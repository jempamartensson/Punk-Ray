# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""A candle flame of glowing soot (CLOSUREPLAN V3) against measured candles:  hython candle.py DIR [--kelvin 1800]
Flame 42 mm high, 77 W, 17% of it radiated: Hamins, Bundy and Dillon, J. Fire Prot. Eng. 15 (2005). 1.93 lx at 0.6 m (0.7 cd), bright part
12,000 cd/m2: J. Hollan, amper.ped.muni.cz/light/luminance/candle. Its shape and even temperature are made up; the soot is what gives 0.7 cd.
Writes DIR/candle.vdb (kelvin; soot as a share of space x 1e6; units of 1 m) and DIR/candle.pbrt: a patch facing it 0.6 m away."""
import argparse, os
import numpy as np
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('--kelvin', type=float, default=1800); a = ap.parse_args(); os.makedirs(a.dir, exist_ok=True)
H, h = .042, .00025; nx, ny = 48, 184; x = (np.arange(nx) - (nx - 1) / 2) * h; y = (np.arange(ny) + .5) * h - .002
Yg, Xg = np.meshgrid(y, x, indexing='ij'); t = np.clip(Yg / H, 0, 1); edge = .0042 * np.sin(np.pi * t ** .62) ** .9  # radius by height
def soot3(z): return np.clip((edge - np.hypot(Xg, z)) / .0006, 0, 1) * np.clip((t - .18) / .25, 0, 1)  # (the blue foot has none)
S = np.stack([soot3(z) for z in x])  # z, y, x
l = np.arange(360, 4001, 5.); tab = np.array([[435.8, 1.57, .46], [450, 1.56, .50], [550, 1.57, .53], [650, 1.56, .52], [806.5, 1.57, .49], [2500, 2.04, 1.15], [4000, 2.04, 1.15]]).T
m2 = (np.interp(l, tab[0], tab[1]) + 1j * np.interp(l, tab[0], tab[2])) ** 2; k = 6 * np.pi * ((m2 - 1) / (m2 + 2)).imag / (l * 1e-9)
B = 1.191042972e-16 / (l * 1e-9) ** 5 / np.expm1(1.438776877e-2 / (l * 1e-9 * a.kelvin)) * 1e-9
V = .821 * np.exp(-.5 * ((l - 568.8) * np.where(l < 568.8, .0213, .0247)) ** 2) + .286 * np.exp(-.5 * ((l - 530.9) * np.where(l < 530.9, .0613, .0322)) ** 2)
depth = S.sum(0) * h  # m of soot along z
def side(ppm): return (1 - np.exp(-ppm * 1e-6 * depth[..., None] * k)) * B  # W / (m2 sr nm), a picture of it
nits = lambda ppm: 683.002 * (side(ppm) * V).sum(-1) * 5; cd = lambda ppm: nits(ppm).sum() * h * h
lo, hi = 1e-3, 100
for _ in range(40):
    mid = (lo * hi) ** .5; lo, hi = (mid, hi) if cd(mid) < .6948 else (lo, mid)
ppm = mid; n = nits(ppm); watts = 4 * np.pi * (side(ppm).sum(-1) * 5).sum() * h * h
print(f'{a.kelvin:.0f} K: {ppm:.2f} ppm of soot gives {cd(ppm):.3f} cd; brightest {n.max():.0f} cd/m2, mean of the brighter half {n[n > n.max() / 2].mean():.0f}; radiates {watts:.1f} W (measured, gases too: 13)')
import hou
geo = hou.Geometry(); geo.addAttrib(hou.attribType.Prim, 'name', '')
hot = np.stack([np.where(np.hypot(Xg, z) < edge + .0012, a.kelvin, 300.) for z in x])
for name, v in (('soot', S * ppm), ('temperature', hot)):
    vol = geo.createVolume(nx, ny, nx, hou.BoundingBox(-nx * h / 2, -.002, -nx * h / 2, nx * h / 2, ny * h - .002, nx * h / 2)); vol.setAllVoxels(v.ravel().tolist()); vol.setAttribValue('name', name)
verb = hou.sopNodeTypeCategory().nodeVerb('convertvdb'); verb.setParms({'conversion': 1}); out = hou.Geometry(); verb.execute(out, [geo]); out.saveToFile(a.dir + '/candle.vdb')
b = [nx * h / 2 + .0005] * 3; P = [(sx * b[0], yy, sz * b[2]) for sz in (-1, 1) for yy in (-.0025, ny * h - .0015) for sx in (-1, 1)]
open(a.dir + '/candle.pbrt', 'w').write(f'''LookAt 0 .02 -.3  0 .02 -.6  0 1 0
Camera "orthographic" "float screenwindow" [-.02 .02 -.02 .02]
Film "rgb" "integer xresolution" 48 "integer yresolution" 48 "string filename" "candle.pfm" "bool savefp16" false
Sampler "independent" "integer pixelsamples" 256
Integrator "volpath" "integer maxdepth" 2
WorldBegin
AttributeBegin
Material "diffuse" "spectrum reflectance" [300 1 900 1]
Shape "bilinearmesh" "point3 P" [-.05 -.05 -.6 .05 -.05 -.6 -.05 .08 -.6 .05 .08 -.6]
AttributeEnd
MakeNamedMedium "f" "string type" "nanovdb" "string filename" "candle.nvdb" "string temperaturename" "temperature" "string particleamount" "soot" "float particleamountscale" 1e-6
MediumInterface "f" ""
Material "interface"
Shape "trianglemesh" "point3 P" [{' '.join(f'{c:.6g}' for p in P for c in p)}] "integer indices" [0 2 3 0 3 1 4 5 7 4 7 6 0 1 5 0 5 4 2 6 7 2 7 3 0 4 6 0 6 2 1 3 7 1 7 5]
''')
