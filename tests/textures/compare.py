#!/usr/bin/env python3
"""tests/textures/run.sh checks. compare.py same a.exr b.exr: bit-identical.
compare.py close a.exr b.exr: all but 0.1% of pixels within 1e-3.
compare.py karma pr.exr karma.exr: udim.usda's tiles (USD quad) and the missing
tile (both quads) within 3% of Karma."""
import sys, numpy as np, OpenImageIO as oiio

rd = lambda f: oiio.ImageBuf(f).get_pixels(oiio.FLOAT)[..., :3].astype(np.float64)
mode, a, b = sys.argv[1], rd(sys.argv[2]), rd(sys.argv[3])
if mode == 'same':
    sys.exit(0 if np.array_equal(a, b) else 1)
if mode == 'close':
    d = np.abs(a - b).max(-1)
    frac = (d > 1e-3).mean()
    print(f'    {frac * 100:.3f}% of pixels differ by more than 1e-3')
    sys.exit(0 if frac < 1e-3 else 1)
# karma: camera of udim.usda (35 mm, 36x18 aperture, 640x320, at (3.25, 1, 6.5))
px = lambda X, Y: (int((0.5 + 35 * (X - 3.25) / 6.5 / 36) * 640),
                   int((0.5 - 35 * (Y - 1) / 6.5 / 18) * 320))
ok = True
for x0, cells in [(0, [(u, v) for v in range(2) for u in range(3)]), (3.5, [(1, 1)])]:
    for u, v in cells:
        cx, cy = px(x0 + u + 0.5, v + 0.5)
        s = np.s_[cy - 8:cy + 8, cx - 12:cx + 12]
        p, k = a[s].mean((0, 1)), b[s].mean((0, 1))
        err = np.abs(p - k).max() / max(np.abs(k).max(), 1e-3)
        print(f'    quad {x0} tile ({u},{v}): Punk Ray {p.round(3)} Karma {k.round(3)}'
              + ('' if err < 0.03 else '  <- off'))
        ok &= err < 0.03
sys.exit(0 if ok else 1)
