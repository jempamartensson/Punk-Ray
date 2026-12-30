#!/bin/bash
# Typhoon's material scenes rendered as layers (CLOSUREPLAN C6): every one must render; the log says which
# fall back to the standard material and why. Then compared with references made before by
# tests/typhoon/run_materials.sh (REF: its <work dir>/ref), if given.
#   SUITE=<typhoon-test-suite> OUT=<work dir> [MODE=exact|albedo] [SPP=64] [JOBS=3] [REF=...] [HYTHON=...] typhoon.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${SUITE:?}" "${OUT:?}"
export here OUT MODE=${MODE:-exact} SPP=${SPP:-64} HYTHON=${HYTHON:-"rez env houdini-22 hdpbrt -- hython"}
mkdir -p "$OUT/img"
one() {
  usd=$1; g=$(basename "$(dirname "$usd")"); stem=$(basename "${usd%.usda}"); name=$g--$stem
  mkdir -p "$OUT/tmp/$name"
  PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR="$OUT/tmp/$name" PUNKRAY_DUMP_MATERIALS=1 $HYTHON "$here/../typhoon/render_hdpbrt.py" "$usd" 1:1 \
    "$OUT/tmp/$name" pbrt:maxDepth=16 pbrt:pixelSamples=$SPP pbrt:layering=$MODE > "$OUT/$name.log" 2>&1 \
    && mv "$OUT/tmp/$name/$stem-hdpbrt.0001.pfm" "$OUT/img/$name.pfm" || echo "hdpbrt failed: $name"
  rm -rf "$OUT/tmp/$name"
}
export -f one
for g in ${GROUPS_:-pbr open_pbr standard_surface}; do ls "$SUITE"/materials/$g/*.usda; done | xargs -P "${JOBS:-3}" -I{} bash -c 'one {}'
echo "rendered $(ls "$OUT"/img/*.pfm | wc -l), as layers $(grep -l 'hdPunkRay layers' "$OUT"/*.log | wc -l)"
grep -a 'hdPunkRay not layers\|hdPunkRay layers note' "$OUT"/*.log | sed "s|^$OUT/||;s/.log:hdPunkRay//" | sort -u
[ -n "${REF:-}" ] && python3 "$here/../typhoon/compare_images.py" "$REF" "$OUT/img"
exit 0
