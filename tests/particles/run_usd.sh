#!/bin/bash
# Emissive Points through HdPunkRay (PERFPLAN P7, pbrt patch 158): husk renders
# of make_usd.py's pairs (Points / the same emitters as sphere meshes).
#
#   OUT=<work dir> [MODE=cpu|gpu] [SPP=512] tests/particles/run_usd.sh
#
# HUSK_ENV (default "rez env houdini-22 hdpbrt --"); PLUGIN_HPATH: a Houdini path
# with a build to test instead of the installed one. Prints mean ratios and the
# relative RMSE of 10x10-pixel blocks.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
HUSK_ENV=${HUSK_ENV:-"rez env houdini-22 hdpbrt --"}
python3 "$here/make_usd.py" "$OUT"
cat > "$OUT/husk.sh" <<EOS
#!/bin/bash
cd "$OUT"
[ -n "${PLUGIN_HPATH:-}" ] && export HOUDINI_PATH='${PLUGIN_HPATH:-}:&'
export PUNKRAY_DEVICE=${MODE:-cpu}
for s in *.usda; do
  n=\${s%.usda}; rm -f \$n.exr
  husk -R HdPunkRayRendererPlugin --res 240 180 -f 1 -c /World/cam --headlight none --pixel-samples ${SPP:-512} \
      -o \$n.exr \$s > \$n.log 2>&1 || echo "\$n failed"
done
EOS
chmod +x "$OUT/husk.sh"
$HUSK_ENV "$OUT/husk.sh"
IMGTOOL=${IMGTOOL:-punkray-imgtool}
cd "$OUT"
for s in *.usda; do "$IMGTOOL" convert --channels R,G,B --outfile ${s%.usda}.pfm ${s%.usda}.exr; done
python3 - <<'PY'
import numpy as np
def rd(n):
    with open(n + '.pfm', 'rb') as f:
        f.readline(); w, h = map(int, f.readline().split()); f.readline()
        return np.frombuffer(f.read(), dtype='<f4').reshape(h, w, 3)[::-1].astype(float)
def blocks(x, k=10):
    h, w = x.shape[:2]
    return x[:h // k * k, :w // k * k].reshape(h // k, k, w // k, k, 3).mean((1, 3))
for n in ('glow', 'heat', 'streak', 'inst'):
    a, b = rd(n + '_mesh'), rd(n + '_points')
    m = np.maximum(a, b).max(2) < np.percentile(a.max(2), 95)
    A, B = blocks(a), blocks(b)
    print('%-7s points / meshes: mean %.4f  floor %.4f  rgb %s  block rel RMSE %.4f' % (
        n, b.mean() / a.mean(), b[m].mean() / a[m].mean(),
        ' '.join('%.4f' % x for x in b[m].mean(0) / a[m].mean(0)),
        np.sqrt(((A - B) ** 2).mean()) / A.mean()))
PY
