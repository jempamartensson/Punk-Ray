#!/bin/bash
# PERFPLAN P4: adaptive sampling.
#   tests/adaptive/run.sh          (PBRT, PBRT_HIP override the binaries; GPU=0 skips the GPU)
# For volpath, the CPU wavefront and the GPU: the same image on any number of threads and
# when continued from a checkpoint; no brightness change against a reference; less error
# than uniform sampling at the same average; a uniform checkpoint isn't continued as an
# adaptive render; unsupported integrators say so and sample uniformly.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
PBRT=${PBRT:-$root/build/pbrt/punkray}
PBRT_HIP=${PBRT_HIP:-$root/build/pbrt-hip/punkray-hip}
GPU=${GPU:-1}
keep=${OUT:+1}
out=${OUT:-$(mktemp -d)}
mkdir -p "$out" && cd "$out" || exit 1
fail=0
check() { if "$@"; then echo "PASS  $name"; else echo "FAIL  $name"; fail=1; fi; }
# mk name integrator most average checkpoint resume adaptive
mk() {
    sed "s#INTEGRATOR#$2#;s#OUT#$1.pfm#;s#MOST#$3#;s#SPP#$4#;s#CKPT#$5#;s#RESUME#$6#;s#EXTRA#\"bool punkrayadaptive\" $7#" \
        "$here/scene.pbrt.in" > "$1.pbrt"
    [ -n "$5" ] || sed -i 's#"string punkraycheckpoint" ""##' "$1.pbrt"
}
rm -f ./*.pfm ./*.ck
# Two independent references (uniform): their noise cancels in (image - a)(image - b).
mk refa volpath 4096 4096 "" false false; "$PBRT" --quiet --seed 11 refa.pbrt > refa.log 2>&1
mk refb volpath 4096 4096 "" false false; "$PBRT" --quiet --seed 12 refb.pbrt > refb.log 2>&1
mode() {  # label binary [flags]
    local l=$1 bin=$2; shift 2
    mk $l-u volpath 256 64 "" false false;        "$bin" --quiet "$@" $l-u.pbrt > $l-u.log 2>&1
    mk $l-a volpath 256 64 "" false true;         "$bin" --quiet "$@" $l-a.pbrt > $l-a.log 2>&1
    cp $l-a.pbrt $l-t.pbrt;  "$bin" --quiet "$@" --nthreads 5 --outfile $l-t.pfm $l-t.pbrt > $l-t.log 2>&1
    mk $l-c volpath 256 40 $l.ck false true;      "$bin" --quiet "$@" $l-c.pbrt > $l-c.log 2>&1
    mk $l-r volpath 256 64 $l.ck true true;       "$bin" --quiet "$@" $l-r.pbrt > $l-r.log 2>&1
    # The error, over four seeds at 256 on average: at 64 one seed in eight or so loses by chance.
    mk $l-eu volpath 1024 256 "" false false;     mk $l-ea volpath 1024 256 "" false true
    for s in 0 1 2 3; do for k in eu ea; do
        "$bin" --quiet "$@" --seed $s --outfile $l-$k$s.pfm $l-$k.pbrt > $l-$k$s.log 2>&1
    done; done
    name="$l: the same on 5 threads"; check cmp -s $l-a.pfm $l-t.pfm
    name="$l: average 40 + resume to 64 == 64"; check cmp -s $l-a.pfm $l-r.pfm
    name="$l: adaptive differs from uniform"
    if [ -s $l-a.pfm ] && [ -s $l-u.pfm ] && ! cmp -s $l-a.pfm $l-u.pfm; then echo "PASS  $name"
    else echo "FAIL  $name"; fail=1; fi
    python3 - $l <<'P' || fail=1
import sys, numpy as np
def rd(p):
    f = open(p, 'rb'); f.readline(); w, h = map(int, f.readline().split()); f.readline()
    return np.frombuffer(f.read(), '<f4').reshape(h, w, 3).astype(float)
l = sys.argv[1]
d = lambda a: (np.maximum(a, 0) / (1 + np.maximum(a, 0))) ** (1 / 2.2)
a, b, u, v = rd('refa.pfm'), rd('refb.pfm'), rd(l + '-u.pfm'), rd(l + '-a.pfm')
def err(k):  # over the seeds: the image's, and the 95th percentile of its 8x8 blocks'
    e = []
    for n in range(4):
        x = d(rd('%s-%s%d.pfm' % (l, k, n)))
        q = ((x - d(a)) * (x - d(b))).mean(2); h, w = q.shape
        e.append([q.mean(), np.quantile(q[:h // 8 * 8, :w // 8 * 8].reshape(h // 8, 8, w // 8, 8).mean((1, 3)), .95)])
    return np.maximum(np.mean(e, 0), 1e-12) ** .5
m = (a.mean() + b.mean()) / 2
ok = True
def check(name, good):
    global ok
    ok &= bool(good); print('PASS ' if good else 'FAIL ', name)
check('%s: brightness %+.2f%% (uniform %+.2f%%), within 0.5%%' % (l, 100 * (v.mean() / m - 1), 100 * (u.mean() / m - 1)), abs(v.mean() / m - 1) < .005)
q = err('ea') / err('eu')
check('%s: error %.2fx uniform at the same average, below 1' % (l, q[0]), q[0] < 1)
check('%s: error in the worst areas %.2fx, below 1' % (l, q[1]), q[1] < 1)
sys.exit(not ok)
P
}
mode volpath "$PBRT"
mode wavefront "$PBRT" --wavefront
[ "$GPU" = 1 ] && mode gpu "$PBRT_HIP" --gpu

# A uniform checkpoint doesn't continue as an adaptive render.
mk x1 volpath 256 32 x.ck false false; "$PBRT" x1.pbrt > x1.log 2>&1
mk x2 volpath 256 64 x.ck true true;   "$PBRT" x2.pbrt > x2.log 2>&1
name="uniform checkpoint not used"; check grep -q "not used" x2.log
name="... and the render starts over"; check cmp -s x2.pfm volpath-a.pfm

# Integrators that can't adapt say so, and still give an image.
mk b volpath 256 16 "" false true; sed -i 's/Integrator "volpath"/Integrator "bdpt"/' b.pbrt
"$PBRT" b.pbrt > b.log 2>&1
name="bdpt warns"; check grep -q "sampling uniformly" b.log
name="... and renders"; check test -s b.pfm

if [ -n "$keep" ]; then echo "work dir: $out"; elif [ $fail = 0 ]; then rm -rf "$out"; else echo "work dir: $out"; fi
exit $fail
