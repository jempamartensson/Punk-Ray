#!/bin/bash
# Textured emitters (PERFPLAN P7, pbrt patch 157): importance sampling inside
# a textured triangle against pbrt's uniform sampling (PUNKRAY_EMIT_DIST=0).
#
#   OUT=<work dir> PBRT=<punkray> [WAVEFRONT=1 | GPU=1] tests/textured_lights/run.sh
#
# GPU=1: PBRT is punkray-hip, run with --gpu; the references are rendered
# with REFPBRT (a CPU punkray; default PBRT) unless OUT already has them.
#
# Renders each scene of make_scenes.py at 64 spp with 8 seeds, table on and
# off, and a 16384-spp reference with the table off. Prints the mean against
# the reference (both must be 1 within noise) and the mean pixel variance
# over the seeds (the table's gain).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
PBRT=${PBRT:-punkray}
EXTRA=()
[ "${WAVEFRONT:-0}" = 1 ] && EXTRA+=(--wavefront)
[ "${GPU:-0}" = 1 ] && EXTRA+=(--gpu)
REFPBRT=${REFPBRT:-$PBRT}
python3 "$here/make_scenes.py" "$OUT"
cd "$OUT"
for s in ramp sparse isparse image; do
  [ -f ${s}_ref.pfm ] || PUNKRAY_EMIT_DIST=0 "$REFPBRT" --quiet ${s}_ref.pbrt
  for seed in 1 2 3 4 5 6 7 8; do
    "$PBRT" --quiet "${EXTRA[@]}" --seed $seed --outfile on_${s}_$seed.pfm $s.pbrt
    PUNKRAY_EMIT_DIST=0 "$PBRT" --quiet "${EXTRA[@]}" --seed $seed --outfile off_${s}_$seed.pfm $s.pbrt
  done
done
python3 - <<'PY'
import numpy as np
def rd(p):
    with open(p, 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); s = float(f.readline())
        return np.frombuffer(f.read(), dtype='<f4' if s < 0 else '>f4').reshape(h, w, 3)
for s in ('ramp', 'sparse', 'isparse', 'image'):
    r = rd(s + '_ref.pfm').mean(2)
    v = {}
    for m in ('off', 'on'):
        st = np.stack([rd('%s_%s_%d.pfm' % (m, s, k)).mean(2) for k in range(1, 9)])
        v[m] = st.var(0, ddof=1).mean()
        print('%-8s %-3s mean/ref %.4f  pixel variance %.3e' % (s, m, st.mean() / r.mean(), v[m]))
    print('%-8s variance off/on %.1fx' % (s, v['off'] / v['on']))
PY
