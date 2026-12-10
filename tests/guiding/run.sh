#!/bin/bash
# PERFPLAN P5.1: path guiding (Open PGL) in volpath.
#   tests/guiding/run.sh        (PBRT overrides the binary; PBRT_BASE, a build without
#                                the P5 patch, adds the guiding-off == unpatched check)
# On door.pbrt.in (a room lit only through a gap under a wall):
# - guiding off renders exactly as a build without guiding (PBRT_BASE);
# - two guided renders are identical (the training doesn't depend on the threads);
# - a guided render converges to the unguided reference (no bias) and has clearly
#   less error at equal spp;
# - a time limit during training stops cleanly.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
PBRT=${PBRT:-$root/build/pbrt/punkray}
PBRT_BASE=${PBRT_BASE:-}
PBRT=$(realpath "$PBRT"); [ -n "$PBRT_BASE" ] && PBRT_BASE=$(realpath "$PBRT_BASE")
out=${OUT:-$(mktemp -d)}
mkdir -p "$out" && cd "$out" || exit 1
fail=0
check() { if "$@"; then echo "PASS  $name"; else echo "FAIL  $name"; fail=1; fi; }
# mk out spp guiding-parameters
mk() { sed "s#OUT#$1#;s#SPP#$2#;s#GUIDING#$3#" "$here/door.pbrt.in" > "$1.pbrt"; }
render() {  # bin out spp guiding-parameters
    mk "$2" "$3" "$4"; "$1" --quiet "$2.pbrt" > "$2.log" 2>&1
}
G='"bool punkrayguiding" true'

if [ -n "$PBRT_BASE" ]; then
    render "$PBRT_BASE" base.pfm 64 ""
    render "$PBRT" off.pfm 64 '"bool punkrayguiding" false'
    name="guiding off == build without guiding"; check cmp -s base.pfm off.pfm
fi

render "$PBRT" g1.pfm 192 "$G"
render "$PBRT" g2.pfm 192 "$G"
name="two guided renders are identical"; check cmp -s g1.pfm g2.pfm
name="guided render ran guided (no 'without Open PGL' warning)"
check bash -c '! grep -q "without Open PGL" g1.pfm.log'

render "$PBRT" ref.pfm 8192 ""
render "$PBRT" u.pfm 512 ""
render "$PBRT" g.pfm 512 "$G"
read -r mean_ratio err_ratio < <(python3 - <<'EOF'
import numpy as np
def pfm(f):
    with open(f, 'rb') as h:
        h.readline(); w, ht = map(int, h.readline().split()); s = float(h.readline())
        a = np.frombuffer(h.read(), '<f4' if s < 0 else '>f4').reshape(ht, w, 3)
    return a.astype(np.float64)
r, u, g = pfm('ref.pfm'), pfm('u.pfm'), pfm('g.pfm')
rel = lambda a: np.mean((a - r) ** 2 / (r ** 2 + 1e-2))
print(g.mean() / r.mean(), rel(g) / rel(u))
EOF
)
echo "      guided/reference mean $mean_ratio, guided/unguided error $err_ratio (512 spp)"
name="guided converges to the unguided reference (mean within 1%)"
check python3 -c "import sys; sys.exit(abs($mean_ratio - 1) > 0.01)"
name="guided error < 0.5 x unguided at equal spp"
check python3 -c "import sys; sys.exit(not $err_ratio < 0.5)"

mk t.pfm 65536 "$G \"integer punkrayguidingtraining\" 100000"
sed -i 's#"string filename"#"float punkraytimelimit" 1 "string filename"#' t.pfm.pbrt
"$PBRT" t.pfm.pbrt > t.log 2>&1
name="a time limit during training stops the render"
check grep -q "stopped by time limit" t.log

echo "results in $out"
exit $fail
