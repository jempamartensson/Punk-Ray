#!/bin/bash
# pbrt:useKarmaLimits against Karma through husk (PERFPLAN P13.3): the same
# limits give the same brightness, and the settings' other cases do what the
# README says.
#
#   OUT=<work dir> [SPP=1024] [HUSK=...] [HYTHON=...] tests/bounces/karma.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
mkdir -p "$OUT/karma" "$OUT/punkray" && cd "$OUT" || exit 1
rm -f karma/*.exr punkray/*.exr
for r in karma punkray; do python3 "$here/karma_scenes.py" "$OUT/$r" "${SPP:-1024}" || exit 1; done
for f in diffuse_0 diffuse_1 diffuse_1.5 diffuse_2 metal_0 metal_2 sss_0 sss_1 sss_3 default; do
  (cd karma && $HUSK -R BRAY_HdKarma -s /Render/r -f 1 $f.usda > $f.log 2>&1)
done
(cd punkray && for f in *.usda; do
  $HUSK -R HdPunkRayRendererPlugin -s /Render/r -f 1 -V3 "$f" > "${f%.usda}.log" 2>&1; done)
fail=0
log() { # name, pattern, how many lines
  n=$(grep -c "$2" "punkray/$1.log"); if [ "$n" = "$3" ]; then echo "PASS  $1: $4"; else echo "FAIL  $1: $4 ($n lines)"; fail=1; fi; }
log off "ray limits (karma:object:\*limit) are ignored" 1 "says the scene's limits are ignored"
log diffuse_1 "are ignored" 0 "says nothing"
$HYTHON - "$OUT" <<'PY' || fail=1
import sys
import OpenImageIO as oiio
bad = 0
def mean(r, f):
    b = oiio.ImageBuf('%s/%s/%s.exr' % (sys.argv[1], r, f))
    return float(b.get_pixels(oiio.FLOAT)[10:22, 10:22, :3].mean())
def check(name, a, b, tol):
    global bad
    ok = abs(a / b - 1) < tol
    bad += not ok
    print('%s  %s: %.4f, %.4f (ratio %.4f)' % ('PASS' if ok else 'FAIL', name, a, b, a / b))
for f in ('diffuse_0', 'diffuse_1', 'diffuse_1.5', 'diffuse_2', 'default'):
    check('%s: Punk Ray, Karma' % f, mean('punkray', f), mean('karma', f), 0.005)
# Warnings, from the images' metadata (husk prints them in some environments only)
def warns(f, text, want, name):
    global bad
    s = oiio.ImageBuf('%s/punkray/%s.exr' % (sys.argv[1], f)).spec()
    ok = any(text in str(a.value) for a in s.extra_attribs) == want
    bad += not ok
    print('%s  %s: %s' % ('PASS' if ok else 'FAIL', f, name))
warns('object', 'karma:object:diffuselimit on 1; first /W/s', True, "warns about the object's own limit")
warns('same', 'limits of their own', False, "an object with the scene's limit is fine")
warns('color', "limitcolor isn't followed", True, 'warns about the limit colour')
# Metals and skin differ a little without limits too: the light the limit adds
for k, n in (('metal', 2), ('sss', 1), ('sss', 3)):
    a, b = ([mean(r, '%s_%d' % (k, i)) for i in (n, 0)] for r in ('punkray', 'karma'))
    check('%s: limit %d over limit 0' % (k, n), a[0] / a[1], b[0] / b[1], 0.03)
check('pbrt:maxDiffuse wins: own, diffuse_0', mean('punkray', 'own'), mean('punkray', 'diffuse_0'), 0.003)
check('off: 4 diffuse bounces (max depth 5) against the series', mean('punkray', 'off') / mean('punkray', 'diffuse_0'),
      1.9375, 0.005)
sys.exit(bad > 0)
PY
exit $fail
