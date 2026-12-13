#!/bin/bash
# The path recorder through husk (pbrt:recordPaths): three frames with a moving
# camera, light and object, recorded in one husk process and gathered with
# their lights, equal husk's normal render within noise.
#
#   OUT=<work dir> [SPP=1024] [MODES="cpu cpu-wf gpu"] [HUSK=...] [HYTHON=...] tests/paths/husk.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
MODES=${MODES:-"cpu cpu-wf gpu"}
mkdir -p "$OUT" && cd "$OUT" || exit 1
fail=0
check() { if "$@"; then echo "PASS  $name"; else echo "FAIL  $name"; fail=1; fi; }
python3 "$here/husk_scene.py" "$OUT" "${SPP:-1024}" || exit 1
husk() { $HUSK -R HdPunkRayRendererPlugin -s /Render/r -f 1 -n 3 -V3 "$1.usda" > "$1.log" 2>&1; }
rm -f ./*.prpaths ./*.exr
husk ref; name="normal render"; check test -s ref.0003.exr
for m in $MODES; do
  husk "rec-$m"
  name="$m: one cache per frame, none unfinished"
  check test "$(ls rec-$m.*.prpaths 2>/dev/null | wc -l) $(ls ./*.partial 2>/dev/null | wc -l)" = "3 0"
done
$HYTHON "$here/husk_compare.py" "$OUT" $MODES || fail=1
# The settings that don't go with a recording: warned about, and the cache is
# written (a relative path, without $F: later frames replace it).
husk odd
name="relative path";                     check test -s sub/odd.prpaths
name="warning: frames replace the cache"; check grep -q 'put \$F in' odd.log
name="warning: checkpoint ignored";       check grep -q "pbrt:checkpoint is ignored" odd.log
name="warning: integrator";               check grep -q "use the volpath integrator, not path" odd.log
# A cache that can't be written: husk says why, doesn't hang, and leaves nothing.
touch blocked
HUSK="timeout 120 $HUSK" husk bad; echo "      (husk's exit code then: $?)"
name="an unwritable cache is reported";   check grep -q "couldn't write the path cache" bad.log
# A time limit stops a recording with the samples it has.
sed 's/int pbrt:pixelSamples = .*/int pbrt:pixelSamples = 65536\n        float pbrt:timeLimit = 2/; s/odd/limit/g; /pbrt:checkpoint\|pbrt:integrator/d' odd.usda > limit.usda
husk limit
name="time limit: a complete cache of fewer samples"
check python3 -c "
import sys; sys.path.insert(0, '$here/../../tools/pathcache'); import prpaths
c = prpaths.Cache('sub/limit.prpaths'); n = c.footer['samplesPerPixel']
assert 0 < n < 65536 and c.footer['paths'] == n * 64 * 48, c.footer"
# The recordings are large (gigabytes): kept only to look into a failure, or with KEEP=1.
[ $fail = 0 ] && [ "${KEEP:-0}" != 1 ] && find . -type f -name '*.prpaths' -delete
echo "work dir: $OUT"
exit $fail
