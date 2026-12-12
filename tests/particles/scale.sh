#!/bin/bash
# Spark cloud in smoke (PERFPLAN P7): particles against one emissive sphere
# each, at the same samples: mean, pixel variance over seeds, seconds and
# peak memory, and the variance x time ratio (equal-time noise).
#
#   OUT=<work dir> PBRT=<punkray> [COUNTS="10000 100000"] [SEEDS=4] [SPP=64] [MODE=--gpu] tests/particles/scale.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
PBRT=${PBRT:-punkray}
mkdir -p "$OUT"
for n in ${COUNTS:-10000 100000}; do
  for k in particles spheres; do
    python3 "$here/make_cloud.py" "$OUT" $n $k
    f=$(ls -t "$OUT"/*.pbrt | head -1)
    for s in $(seq ${SEEDS:-4}); do
      /usr/bin/time -f "%e %M" -o "$OUT/t_${k}_${n}_$s" "$PBRT" ${MODE:-} --quiet --spp ${SPP:-64} \
          --seed $s --outfile "$OUT/c_${k}_${n}_$s.pfm" "$f" > "$OUT/log_$k" 2>&1
    done
  done
done
cd "$OUT"
SEEDS=${SEEDS:-4} python3 - ${COUNTS:-10000 100000} <<'PY'
import os, sys, numpy as np
S = range(1, int(os.environ['SEEDS']) + 1)
def rd(n):
    with open(n, 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3).astype(float).mean(2)
for n in sys.argv[1:]:
    r = {}
    for k in ('particles', 'spheres'):
        x = np.array([rd('c_%s_%s_%d.pfm' % (k, n, s)) for s in S])
        t = np.array([list(map(float, open('t_%s_%s_%d' % (k, n, s)).read().split()[-2:])) for s in S])
        v = x.var(0, ddof=1)
        # (trimmed: a few pixels looking straight at sparks dominate the rest)
        r[k] = (x.mean(), np.sort(v.ravel())[:int(.99 * v.size)].mean(), np.median(t[:, 0]), t[:, 1].max() / 1024)
        print('%8s %-9s mean %.5f  variance %.4g  %.2f s  %.0f MB' % ((n, k) + r[k]))
    p, q = r['particles'], r['spheres']
    print('%8s ratio     mean %.4f  variance %.3f  variance x time %.3f' % (
        n, p[0] / q[0], p[1] / q[1], p[1] * p[2] / (q[1] * q[2])))
PY
