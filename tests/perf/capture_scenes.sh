#!/bin/bash
# PERFPLAN P10.0: capture the scene API stream (.prapi) the delegate sends for each
# build-timing scene, rendering 1 spp on the CPU through husk. build_split.py replays them.
#   tests/perf/capture_scenes.sh <out dir>
# HUSK as in the examples' render.sh.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); ex=$here/../../examples
out=${1:?out dir}; mkdir -p "$out"
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
[ -f "$out/cubes.usda" ] || $HYTHON "$here/make_cubes.py" "$out/cubes.usda" 5000
if [ -n "${BIG:-}" ]; then  # BIG=1: also 50000 cubes and an 8M-triangle mesh
  [ -f "$out/cubes50k.usda" ] || $HYTHON "$here/make_cubes.py" "$out/cubes50k.usda" 50000
  [ -f "$out/bigmesh.usda" ] || $HYTHON "$here/make_bigmesh.py" "$out/bigmesh.usda" 2000
fi
cap() {  # name usd settings-prim: renders 1 spp through an override layer
  [ -s "$out/$1.prapi" ] && { echo "have $1"; return; }
  local s=() usd=$2
  if [ -n "$3" ]; then
    s=(-s "$3")
    usd="$out/$1.wrap.usda"
    local prim=${3#/Render/}
    printf '#usda 1.0\n(\n    subLayers = [@%s@]\n)\nover "Render" {\n    over "%s" {\n        int pbrt:pixelSamples = 1\n    }\n}\n' "$2" "$prim" > "$usd"
  fi
  # The stream names the delegate's temp files (dome maps, curves): keep them.
  rm -rf "$out/tmp/$1"; mkdir -p "$out/tmp/$1"
  PUNKRAY_DEVICE=cpu PUNKRAY_API_CAPTURE="$out/$1.prapi" PUNKRAY_KEEP_TMP=1 \
    PUNKRAY_TMPDIR="$out/tmp/$1" \
    $HUSK -V1 -R HdPunkRayRendererPlugin "${s[@]}" \
    -o "$out/$1.exr" "$usd" > "$out/$1.log" 2>&1 && echo "captured $1" || echo "FAILED $1 ($out/$1.log)"
}
cap shaderballs "$ex/shaderballs/shaderballs.usda" /Render/shaderballs
cap rock "$ex/displacement/rock.usda" /Render/on
cap hair "$ex/hair/hair.usda" /Render/hair
cap pyro "$ex/volumes/pyro.usda" /Render/pyro
cap splats "$ex/splats/splats.usda" /Render/splats
cap cubes "$out/cubes.usda" /Render/cubes
if [ -n "${BIG:-}" ]; then
  cap cubes50k "$out/cubes50k.usda" /Render/cubes
  cap bigmesh "$out/bigmesh.usda" /Render/bigmesh
fi
