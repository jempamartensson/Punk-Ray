# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Two renders of the grid scene (make_grid.py), tray by tray.

compare_grid.py <grid.json> <reference.pfm> <test.pfm> [--mean 0.02] [--rmse 0.15]

Per tray: the ratio of the means and the relative RMSE of 16 x 16 pixel block means (the two renders draw
different random numbers). Exit 1 when a tray differs."""
import json, sys
import numpy as np


def rd(n):
    with open(n, 'rb') as f:
        assert f.readline().strip() == b'PF'
        w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)[::-1].astype(float)  # row 0 = top


args = sys.argv[1:]
opt = dict(mean=.02, rmse=.15)
while len(args) > 3:
    opt[args[3].lstrip('-')] = float(args[4]); del args[3:5]
grid, a, b = json.load(open(args[0])), rd(args[1]), rd(args[2])
bad = 0
for t in grid['tiles']:
    x, y, w, h = t['x'], t['y'], t['w'], t['h']
    p, q = (v[y:y + h, x:x + w].reshape(h // 16, 16, w // 16, 16, 3).mean((1, 3)) for v in (a, b))
    # (Very bright blocks, a light seen directly, would rule the numbers.)
    lim = 20 * max(np.median(p), 1e-6)
    p, q = np.minimum(p, lim), np.minimum(q, lim)
    ratio = q.mean() / max(p.mean(), 1e-9)
    rmse = np.sqrt(((p - q) ** 2).mean()) / max(p.mean(), 1e-9)
    ok = abs(ratio - 1) <= opt['mean'] and rmse <= opt['rmse']
    bad += not ok
    print('%-62s mean ratio %.3f  rel RMSE %.3f  %s' % (t['name'], ratio, rmse, 'ok' if ok else 'DIFFERS'))
print('%d trays, %d differ' % (len(grid['tiles']), bad))
sys.exit(1 if bad else 0)
