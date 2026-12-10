#!/bin/bash
# PERFPLAN P5.1-P5.3: path guiding (Open PGL) in volpath.
#   tests/guiding/run.sh        (PBRT overrides the binary; PBRT_BASE, a build without
#                                the P5 patch, adds the guiding-off == unpatched check)
# On door.pbrt.in (a room lit only through a gap under a wall):
# - guiding off renders exactly as a build without guiding (PBRT_BASE);
# - two guided renders are identical (the training doesn't depend on the threads);
# - a guided render converges to the unguided reference (no bias) and has clearly
#   less error at equal spp;
# - a time limit during training stops cleanly;
# - a guided render stopped during training and resumed twice from its checkpoint
#   (which holds the field) equals an uninterrupted one, pixel for pixel.
# On fog.pbrt.in (the same rooms filled with fog: medium vertices are guided too):
# - guided converges to the unguided reference and has clearly less error.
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
# mk out spp guiding-parameters (scene: $SCENE.pbrt.in, default door)
mk() { sed "s#OUT#$1#;s#SPP#$2#;s#GUIDING#$3#" "$here/${SCENE:-door}.pbrt.in" > "$1.pbrt"; }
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

# converge scene: guided (512 spp) vs an unguided 8192 spp reference and unguided 512 spp
converge() {
    SCENE=$1
    render "$PBRT" $1_ref.pfm 8192 ""
    render "$PBRT" $1_u.pfm 512 ""
    render "$PBRT" $1_g.pfm 512 "$G"
    read -r mean_ratio err_ratio < <(python3 - $1 <<'EOF'
import sys, numpy as np
def pfm(f):
    with open(f, 'rb') as h:
        h.readline(); w, ht = map(int, h.readline().split()); s = float(h.readline())
        a = np.frombuffer(h.read(), '<f4' if s < 0 else '>f4').reshape(ht, w, 3)
    return a.astype(np.float64)
n = sys.argv[1]
r, u, g = pfm(n + '_ref.pfm'), pfm(n + '_u.pfm'), pfm(n + '_g.pfm')
rel = lambda a: np.mean((a - r) ** 2 / (r ** 2 + 1e-2))
print(g.mean() / r.mean(), rel(g) / rel(u))
EOF
)
    echo "      $1: guided/reference mean $mean_ratio, guided/unguided error $err_ratio (512 spp)"
    name="$1: guided converges to the unguided reference (mean within 1%)"
    check python3 -c "import sys; sys.exit(abs($mean_ratio - 1) > 0.01)"
    name="$1: guided error < 0.5 x unguided at equal spp"
    check python3 -c "import sys; sys.exit(not $err_ratio < 0.5)"
    SCENE=door
}
converge door
converge fog

mk t.pfm 65536 "$G \"integer punkrayguidingtraining\" 100000"
sed -i 's#"string filename"#"float punkraytimelimit" 1 "string filename"#' t.pfm.pbrt
"$PBRT" t.pfm.pbrt > t.log 2>&1
name="a time limit during training stops the render"
check grep -q "stopped by time limit" t.log

# resume: checkpoints at 20 spp (training: 32) and 50 spp, then to 64
mkr() {  # out checkpoint target
    mk "$1" 64 "$G \"integer punkrayguidingtraining\" 32"
    sed -i "/^Film/s#\"string filename\"#\"string punkraycheckpoint\" \"$2\" \"bool punkrayresume\" true \"integer punkrayspptarget\" $3 \"string filename\"#" "$1.pbrt"
}
rm -f whole.ckpt split.ckpt
mkr whole.pfm whole.ckpt 64; "$PBRT" --quiet whole.pfm.pbrt > whole.log 2>&1
for t in 20 50 64; do mkr split$t.pfm split.ckpt $t; "$PBRT" --quiet split$t.pfm.pbrt > split$t.log 2>&1; done
name="a guided render resumed twice equals an uninterrupted one"; check cmp -s whole.pfm split64.pfm

echo "results in $out"
exit $fail
