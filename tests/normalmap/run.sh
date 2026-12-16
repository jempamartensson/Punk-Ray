#!/bin/bash
# Normal maps from image textures (GPUPLAN L17, pbrt "punkraynormalmap").
#
#   OUT=<work dir> [PBRT=punkray] [IMGTOOL=punkray-imgtool] tests/normalmap/run.sh [--wavefront|--gpu]
#
# A quad with a constant normal map must look like the same quad with that
# normal authored on its vertices: plain, mirrored and rotated UVs, a mirroring
# transform, a glTF/USD-style scale and bias, a UV transform and strength.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
PBRT=${PBRT:-punkray} IMGTOOL=${IMGTOOL:-punkray-imgtool}
mkdir -p "$OUT"
python3 "$here/make_scenes.py" "$OUT"
cd "$OUT"
for s in *.pbrt; do
  "$PBRT" "$@" --quiet --spp "${SPP:-64}" --outfile "${s%.pbrt}.pfm" "$s" > "${s%.pbrt}.log" 2>&1 || { echo "$s failed"; tail -3 "${s%.pbrt}.log"; }
done
python3 "$here/compare.py" "$OUT"
