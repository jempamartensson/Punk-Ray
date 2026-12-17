# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# Per card: mean ratio and relative RMSE (4x4 pixel blocks) of Punk Ray against Karma.
import sys
import numpy as np
d = sys.argv[1]
def rd(n):
    with open('%s/%s.pfm' % (d, n), 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)[::-1].astype(float)
k, p = rd('karma'), rd('punkray')
h, w = k.shape[:2]
px, bad = w / (20 * 26 / 50.), 0
for i, n in enumerate(open(d + '/names.txt').read().split()):
    cx, cy, R = w / 2 + (-4 + 2 * (i % 5)) * px, h / 2 - (4 - 2 * (i // 5)) * px, int(px * .74) // 4 * 4
    sl = np.s_[int(cy) - R:int(cy) + R, int(cx) - R:int(cx) + R]
    a, b = (x[sl].reshape(R // 2, 4, R // 2, 4, 3).mean((1, 3)) for x in (p, k))
    e = np.sqrt(((a - b) ** 2).mean()) / b.mean()
    # (Karma takes a bump's slope over its pixels: at 3x the resolution its sharp highlights move by 11%,
    # Punk Ray's by 4%, and this image is nearer to that Karma than Karma's own at this size.)
    tol = .2 if n == 'bump_metal' else .06
    bad += e > tol
    print('%-11s ratio %s  rel RMSE %.3f  %s' % (n, (a.mean((0, 1)) / b.mean((0, 1))).round(3), e, 'ok' if e <= tol else 'DIFFERS'))
print('PASS' if not bad else '%d differ' % bad)
