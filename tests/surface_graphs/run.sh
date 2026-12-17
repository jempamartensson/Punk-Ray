#!/bin/bash
# Node graphs on surface inputs (GPUPLAN L17, pbrt textures "punkraygraph").
#
#   OUT=<work dir> [PBRT=punkray] tests/surface_graphs/run.sh [--wavefront|--gpu]
#
# Each graph must look like the plain pbrt texture that says the same.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
PBRT=${PBRT:-punkray}
mkdir -p "$OUT"
rm -f "$OUT"/*.pbrt "$OUT"/*_map.pfm "$OUT"/*_ref.pfm
python3 "$here/make_scenes.py" "$OUT"
cd "$OUT"
for s in *_map.pbrt *_ref.pbrt; do
  "$PBRT" "$@" --quiet --spp "${SPP:-64}" --outfile "${s%.pbrt}.pfm" "$s" > "${s%.pbrt}.log" 2>&1 || { echo "$s failed"; tail -3 "${s%.pbrt}.log"; }
done
python3 "$here/../normalmap/compare.py" "$OUT"
