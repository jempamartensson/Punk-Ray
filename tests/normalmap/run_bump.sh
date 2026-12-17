#!/bin/bash
# Bump maps and node graphs into normals (GPUPLAN L17 step 3).
#
#   OUT=<work dir> [PBRT=punkray] [IMGTOOL=punkray-imgtool] tests/normalmap/run_bump.sh [--wavefront|--gpu]
#
# Each must look like the same quad with the normals authored or worked out by hand.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
PBRT=${PBRT:-punkray} IMGTOOL=${IMGTOOL:-punkray-imgtool}
mkdir -p "$OUT"
python3 "$here/make_bump_scenes.py" "$OUT"
cd "$OUT"
for s in *.pbrt; do
  "$PBRT" "$@" --quiet --spp "${SPP:-64}" --outfile "${s%.pbrt}.pfm" "$s" > "${s%.pbrt}.log" 2>&1 || { echo "$s failed"; tail -3 "${s%.pbrt}.log"; }
done
python3 "$here/compare.py" "$OUT"
