#!/bin/bash
# MaterialX graphs as closures (CLOSUREPLAN C6): graphs_scene.py's spheres with pbrt:layering
# standard, exact and albedo, through husk.
#   OUT=<work dir> [HUSK=...] [DEVICE=cpu|gpu] [SPP=64] [MODES="standard exact albedo"] tests/closure/graphs.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
mkdir -p "$OUT" && cd "$OUT" || exit 1
python3 "$here/graphs_scene.py" .
rows=$(( ($(wc -l < cases.txt) + 5) / 6 ))
for m in ${MODES:-standard exact albedo}; do
  cat > "$m.usda" <<U
#usda 1.0
( subLayers = [@graphs.usda@] )
def Scope "Render" {
    def RenderSettings "s" {
        rel camera = </World/cam>
        int2 resolution = (720, $((120 * rows)))
        string pbrt:layering = "$m"
        string pbrt:device = "${DEVICE:-cpu}"
        int pbrt:pixelSamples = ${SPP:-64}
    }
}
U
  PUNKRAY_DUMP_MATERIALS=1 $HUSK -R HdPunkRayRendererPlugin -s /Render/s -V 2 -o "$m.exr" "$m.usda" > "$m.log" 2>&1 || echo "$m: husk failed"
done
python3 "$here/graphs_compare.py" .
