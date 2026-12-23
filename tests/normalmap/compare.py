# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
import glob, os, sys
import numpy as np
def rd(n):
    with open(n, 'rb') as f:
        assert f.readline().strip() == b'PF'
        w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3).astype(float)
bad = 0
for a in sorted(glob.glob(sys.argv[1] + '/*_map.pbrt')):
    n = a[:-len('_map.pbrt')]
    try:
        x, y = rd(n + '_map.pfm'), rd(n + '_ref.pfm')
    except OSError as e:
        print('MISSING', e); bad += 1; continue
    if 'rim' in n:  # two views of a uniform surface
        x, y = x[8:24, 8:24], y[8:24, 8:24]
    # Stochastic opacity, or (on the GPU) fog past a hole, with other random numbers: compare 8x8 blocks.
    if 'soft' in n or 'opacity_fog' in n:
        x, y = (v[:v.shape[0] // 8 * 8, :v.shape[1] // 8 * 8].reshape(v.shape[0] // 8, 8, v.shape[1] // 8, 8, 3).mean((1, 3))
                for v in (x, y))
    rel = np.sqrt(((x - y) ** 2).mean()) / y.mean()
    # (emit_fog: noise, .009 at 1024 spp)
    ok = np.isfinite(x).all() and rel < (0.05 if 'emit_fog' in n else 0.04 if 'soft' in n else 0.022 if 'image_metal' in n else 0.02) \
        and abs(x.mean() / y.mean() - 1) < (0.01 if 'soft' in n else 0.003)
    bad += not ok
    print('%-18s mean %.4f  rel RMSE %.4f  %s' % (os.path.basename(n), x.mean() / y.mean(), rel, 'ok' if ok else 'FAIL'))
print('PASS' if not bad else 'FAIL (%d)' % bad)
sys.exit(bool(bad))
