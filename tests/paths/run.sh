#!/bin/bash
# The path recorder (PERFPLAN P14): a scene's own lights gathered from its path
# cache (tools/pathcache/prpaths.py) equal the normal render within noise.
#
#   OUT=<work dir> PBRT=<punkray> [SPP=1024] [MODE="--wavefront" | MODE="--gpu"] tests/paths/run.sh
#
# MODE applies to the recordings; the normal renders are CPU volpath, by REF
# (default PBRT).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
PBRT=${PBRT:-punkray}
mkdir -p "$OUT"
python3 "$here/make_scenes.py" "$OUT" "${SPP:-1024}"
cd "$OUT"
for f in "$OUT"/*_rec.pbrt; do
  n=$(basename "$f" _rec.pbrt)
  "${REF:-$PBRT}" --quiet "$n.pbrt"
  "$PBRT" --quiet ${MODE:-} "${n}_rec.pbrt"
done
python3 "$here/compare.py" "$OUT"
