# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# Per sphere: the map's effect (maps - flat) in both renderers.
import sys
import numpy as np
def rd(n):
    with open('%s/%s.pfm' % (sys.argv[1], n), 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)[::-1].mean(2).astype(float)
km, kf, pm, pf = rd('karma_maps'), rd('karma_flat'), rd('punkray_maps'), rd('punkray_flat')
h, w = km.shape
px = w / (20 * 26 / 50.)  # pixels per unit at z = 0
names = ['metal', 'mirrored', 'half', 'diffuse', 'plastic', 'preview', 'graph', 'glass']
yy, xx = np.mgrid[0:h, 0:w] + .5
def blur(a, k=4):
    H, W = a.shape[0] // k * k, a.shape[1] // k * k
    return a[:H, :W].reshape(H // k, k, W // k, k).mean((1, 3))
print('%-9s %22s %22s %12s %10s' % ('', 'mean pr/karma flat,maps', 'effect corr, gain', 'rel RMSE', ''))
for i, n in enumerate(names):
    cx = w / 2 + (-3.75 + 2.5 * (i % 4)) * px; cy = h / 2 - (1.25 - 2.5 * (i // 4)) * px
    R = int(px * .95)
    sl = np.s_[int(cy) - R:int(cy) + R, int(cx) - R:int(cx) + R]
    m = np.hypot(xx - cx, yy - cy)[sl] < R * .97
    f = lambda a: blur(np.where(m, a[sl], 0))
    a, b = f(pm) - f(pf), f(km) - f(kf)
    corr = np.corrcoef(a.ravel(), b.ravel())[0, 1]
    gain = (a * b).sum() / (b * b).sum()
    rel = np.sqrt(((f(pm) - f(km)) ** 2).mean()) / f(km).mean()
    relf = np.sqrt(((f(pf) - f(kf)) ** 2).mean()) / f(kf).mean()
    print('%-9s %10.3f %10.3f %12.4f %9.3f %9.3f (flat %.3f)' % (
        n, f(pf).mean() / f(kf).mean(), f(pm).mean() / f(km).mean(), corr, gain, rel, relf))
