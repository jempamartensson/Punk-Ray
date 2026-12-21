#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Checks for tools/filmsim (GPUPLAN L7 tests) on the synthetic stocks.

    python3 tools/filmsim/test_filmsim.py
"""
import math, os, subprocess, sys, tempfile, time
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import filmsim as F

DATA = os.path.join(HERE, '..', '..', 'data', 'film')
neg = F.Stock(os.path.join(DATA, 'punkray_synthetic_negative.json'))
prt = F.Stock(os.path.join(DATA, 'punkray_synthetic_print.json'))
rev = F.Stock(os.path.join(DATA, 'punkray_synthetic_reversal.json'))
ok = True


def check(name, cond, detail):
    global ok
    ok &= bool(cond)
    print('%-4s %-44s %s' % ('ok' if cond else 'FAIL', name, detail))


# Grey ramp: densities follow the characteristic curves; 18% grey -> mid log H.
stops = np.arange(-6, 7)
E = 0.18 * 2.0 ** stops
logh = np.log10(E / 0.18)[:, None].repeat(3, 1) + neg.mid
D = neg.density(logh)
ref = np.stack([np.interp(logh[:, c], neg.logh, neg.dens[:, c]) for c in range(3)], 1)
check('grey ramp densities = curves', np.abs(D - ref).max() < 1e-9, 'max |dD| %.1e' % np.abs(D - ref).max())
mid = np.interp(neg.mid, neg.logh, neg.dens[:, 1])
check('18% grey on mid-grey log H', abs(D[6, 1] - mid) < 1e-9, 'D_g %.4f at log H %.2f' % (D[6, 1], neg.mid))

# Neutral greys: the code keeps a neutral exposure neutral at each stage
# (equal print-layer densities after printer balance; equal reversal densities).
# Colorimetric neutrality of the result is a property of the stock data (dye
# shapes): checked for the shipped synthetic stocks from -5 to +3 stops (with
# plain Gaussian dyes their shadows went blue, b/g 1.5 at -3 stops).
import math as _m
wl = neg.wl
lamp = F.blackbody(wl, 3200.0)
grey_neg = neg.density(np.full((1, 3), neg.mid))
bal = prt.mid - np.log10(((lamp[None, :] * neg.transmittance(grey_neg)) @ prt.sens)[0])
Dp = prt.density(np.log10((lamp[None, :] * neg.transmittance(D)) @ prt.sens) + bal)
sel = slice(3, 10)  # -3 ... +3 stops
spread = (Dp.max(1) - Dp.min(1))[sel].max()
check('print layer densities equal for greys (+-3)', spread < 0.05,
      'max spread %.3f; mid %s' % (spread, np.round(Dp[6], 3)))
grid, lut = F.build_density_lut(neg, prt, 64, (0, 0, 0))
rgb = F.apply_lut(grid, lut, D[None])[0]
print('info  print greys ACEScg (-3, 0, +3 stops): %s' % np.round(rgb[[3, 6, 9]], 4).tolist())
c = np.abs(np.log(rgb[1:10][:, [0, 2]] / rgb[1:10][:, [1]])).max()
check('print greys neutral (-5..+3 stops)', c < 0.10, 'max |log r/g, b/g| %.3f' % c)
mono = np.all(np.diff(rgb[:, 1]) >= -1e-6)
check('print brightness rises with exposure', mono, 'G %s' % np.round(rgb[::3, 1], 3))

Dr = rev.density(np.log10(E / 0.18)[:, None].repeat(3, 1) + rev.mid)
check('reversal layer densities equal for greys', np.abs(Dr.max(1) - Dr.min(1)).max() < 1e-9, '')
check('reversal gets thinner with exposure', np.all(np.diff(Dr[:, 1]) < 0), str(np.round(Dr[::3, 1], 3)))
gridr, lutr = F.build_density_lut(rev, None, 64, (0, 0, 0))
rr = F.apply_lut(gridr, lutr, Dr[None])[0]
print('info  reversal greys ACEScg (-3, 0, +3 stops): %s' % np.round(rr[[3, 6, 9]], 4).tolist())
c = np.abs(np.log(rr[1:10][:, [0, 2]] / rr[1:10][:, [1]])).max()
check('reversal greys neutral (-5..+3 stops)', c < 0.03, 'max |log r/g, b/g| %.3f' % c)
check('reversal: base (D-min) is display white', abs(F.apply_lut(gridr, lutr, np.full((1, 1, 3), rev.dmin[0]))[0, 0, 1] - 1) < 0.05,
      'Y of D-min %.3f' % F.apply_lut(gridr, lutr, np.full((1, 1, 3), rev.dmin[0]))[0, 0, 1])

# Daylight seen by the tungsten negative: blue cast in the layer exposures.
wl = neg.wl
day = F.blackbody(wl, 5500.0)[None, :]
tung = F.blackbody(wl, 3200.0)[None, :]
y = F.cie_cmf(wl)[:, 1]
ed = neg.layer_response(day / (day @ y))[0]
et = neg.layer_response(tung / (tung @ y))[0]
check('tungsten stock: 3200 K reads 1,1,1', np.abs(et - 1).max() < 1e-9, str(np.round(et, 4)))
check('tungsten stock: daylight is blue', ed[2] > ed[1] > ed[0], str(np.round(ed, 3)))

# Speed: a 4K frame end to end.
with tempfile.TemporaryDirectory() as td:
    h, w = 2160, 4096
    rng = np.random.default_rng(1)
    img = (0.18 * 2.0 ** rng.uniform(-4, 4, (h, w, 3))).astype(np.float32)
    F.write_pfm(os.path.join(td, 'in.pfm'), img)
    t = time.time()
    subprocess.run([sys.executable, os.path.join(HERE, 'filmsim.py'), os.path.join(td, 'in.pfm'),
                    os.path.join(td, 'out.pfm'), '--stock', os.path.join(DATA, 'punkray_synthetic_negative.json'),
                    '--print', os.path.join(DATA, 'punkray_synthetic_print.json')], check=True,
                   capture_output=True)
    dt = time.time() - t
    check('4K post pass in seconds', dt < 60, '%.1f s' % dt)

# The camera's UV filter: a neutral reads the same with and without, and light
# the eye hardly sees (380-405 nm) no longer exposes the blue layer.
flat = F.illuminant(neg.ill, neg.wl)[None, :]
flat = 0.18 * flat / (flat @ F.cie_cmf(neg.wl)[:, 1])
g0, g1 = neg.layer_response(flat, 0)[0], neg.layer_response(flat)[0]
check('UV filter keeps greys', np.abs(g1 - 0.18).max() < 1e-9 and np.abs(g0 - 0.18).max() < 1e-9,
      '%s' % np.round(g1, 4))
violet = flat * (neg.wl < 405)
v0, v1 = neg.layer_response(violet, 0)[0, 2], neg.layer_response(violet)[0, 2]
check('UV filter stops violet', v1 < 0.15 * v0, 'blue layer %.4f -> %.4f' % (v0, v1))

# Real stocks, when converted locally (tools/filmsim/import_spektrafilm.py;
# not shipped): Vision3 negatives printed on 2383, greys around mid grey.
real = os.environ.get('PUNKRAY_FILM_DIR')
if real and os.path.exists(os.path.join(real, 'kodak_2383.json')):
    p2383 = F.Stock(os.path.join(real, 'kodak_2383.json'))
    for name in ('kodak_vision3_50d', 'kodak_vision3_250d', 'kodak_vision3_200t', 'kodak_vision3_500t'):
        ng = F.Stock(os.path.join(real, name + '.json'))
        Dn = ng.density(np.log10(E / 0.18)[:, None].repeat(3, 1) + ng.mid)
        g2, l2 = F.build_density_lut(ng, p2383, 64, (0, 0, 0))
        out = F.apply_lut(g2, l2, Dn[None])[0]
        chr_ = np.abs(out - out.mean(1, keepdims=True)).max(1) / np.maximum(out.mean(1), 1e-9)
        check('%s -> 2383: greys -1..+3 stops' % name, chr_[5:10].max() < 0.07,
              'chroma -3..+3 %s' % np.round(chr_[3:10], 3).tolist())
else:
    print('info  no converted real stocks (set PUNKRAY_FILM_DIR after import_spektrafilm.py)')

sys.exit(0 if ok else 1)
