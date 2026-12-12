#!/bin/bash
# Particles as emitters (PERFPLAN P7, pbrt patch 158).
#
#   OUT=<work dir> PBRT=<punkray> [MODE="--wavefront" | MODE="--gpu"] tests/particles/run.sh
#
# Renders make_scenes.py's pairs and prints, for each, the ratio of the means
# and the relative RMSE of 10x10-pixel blocks (1 and ~0 within noise).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
PBRT=${PBRT:-punkray}
python3 "$here/make_scenes.py" "$OUT"
cd "$OUT"
for f in *.pbrt; do "$PBRT" --quiet ${MODE:-} "$f"; done
python3 - <<'PY'
import numpy as np
def rd(n):
    with open(n + '.pfm', 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), dtype='<f4').reshape(h, w, 3)[::-1].astype(float)
def blocks(x, k=10):
    h, w = x.shape[:2]
    return x[:h // k * k, :w // k * k].reshape(h // k, k, w // k, k, 3).mean((1, 3))
def cmp(label, a, b):
    # Pixels that see an emitter directly are left out of the second ratio.
    m = np.maximum(a, b).max(2) < np.percentile(a.max(2), 97)
    A, B = blocks(np.where(m[..., None], a, 0)), blocks(np.where(m[..., None], b, 0))
    print('%-26s mean %.4f  lit surfaces %.4f  rgb %s  block rel RMSE %.4f' % (
        label, b.mean() / a.mean(), b[m].mean() / a[m].mean(),
        ' '.join('%.4f' % x for x in b[m].mean(0) / a[m].mean(0)),
        np.sqrt(((A - B) ** 2).mean()) / A.mean()))
for s in ('', '_fog'):
    cmp('particles / spheres' + s, rd('sph' + s), rd('part' + s))
    cmp('instances / spheres' + s, rd('instsph' + s), rd('inst' + s))
cmp('temperature / blackbody L', rd('bbsph'), rd('bb'))
cmp('ellipsoids / tessellated', rd('elltri'), rd('ell'))
K = 32
cmp('moving / mean of statics', np.mean([rd('st%02d' % k) for k in range(K)], 0), rd('mov'))
cmp('moving instance / statics', np.mean([rd('sti%02d' % k) for k in range(K)], 0), rd('movinst'))
PY
