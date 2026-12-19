#!/bin/bash
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
# The material grid (make_grid.py): one scene with every Typhoon material in a tray of its own, rendered by
# volpath, the CPU wavefront integrator and the GPU, compared tray by tray.
#
#   OUT=<dir> PBRT=<punkray> PBRT_GPU=<punkray-hip> HYTHON="<hython with the delegate>" SUITE=<typhoon-test-suite> run.sh
#   SPP (64); NOGPU=1 leaves the GPU out. Exit 1 when a tray differs.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?}" "${PBRT:?}" "${HYTHON:?}" "${SUITE:?}"
SPP=${SPP:-64}; M=$SUITE/materials
rm -rf "$OUT/tmp"; mkdir -p "$OUT/tmp" "$OUT/img"
echo "== build the grid scene"
# Other test scenes whose point is their objects (FIT: a list of .usda; the default: this repo's and the
# generated ones of tests/gpu/collect_scenes.sh in $GEN). Scenes about cameras, lights or volumes stay their own.
T=$here/..; GEN=${GEN:-$HOME/dev/pbrt_hydra/gpu_work/gen}
if [ -z "${FIT+x}" ]; then
  FIT=""
  for n in curved_scene curves_points cycles_scene implicit_scene motion_scene subdiv_scene terminator_scene test_scene velocity_scene; do
    FIT="$FIT $T/$n.usda"; done
  for n in displacement inputs_pv instance_primvars primvar_motion primvars procedural splat_scene splats_only; do
    [ -f "$GEN/$n.usda" ] && FIT="$FIT $GEN/$n.usda"; done
fi
# shellcheck disable=SC2086  # (a list)
( cd "$OUT" && $HYTHON "$here/make_grid.py" "$OUT" "$M"/pbr/*.usda "$M"/open_pbr/*.usda "$M"/standard_surface/*.usda ${FIT:+--fit $FIT} ) | tail -1
echo "== export it"
PUNKRAY_SCENE_API=0 PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR="$OUT/tmp" $HYTHON "$here/../typhoon/render_hdpbrt.py" \
  "$OUT/grid.usdc" 1:1 "$OUT/img" pbrt:pixelSamples=4 > "$OUT/export.log" 2>&1
scene=$(find "$OUT/tmp" -name scene_1.pbrt | head -1); [ -n "$scene" ] || { echo "no scene (export.log)"; exit 1; }
render() {  # name, binary, flags
  echo "== render: $1"; local n=$1 b=$2; shift 2
  ( cd "$(dirname "$scene")" && "$b" "$@" --quiet --spp "$SPP" --outfile "$OUT/$n.pfm" "$scene" > "$OUT/$n.log" 2>&1 ) || { echo "$n failed"; exit 1; }
}
render volpath "$PBRT"
render wavefront "$PBRT" --wavefront
[ "${NOGPU:-0}" = 1 ] || render gpu "${PBRT_GPU:?}" --gpu
bad=0
cmp2() { echo "== compare: $1 against $2"; python3 "$here/compare_grid.py" "$OUT/grid.json" "$OUT/$1.pfm" "$OUT/$2.pfm" > "$OUT/$1_$2.txt"; e=$?; grep DIFFERS "$OUT/$1_$2.txt"; tail -1 "$OUT/$1_$2.txt"; [ $e = 0 ] || bad=1; }
cmp2 volpath wavefront
[ "${NOGPU:-0}" = 1 ] || cmp2 wavefront gpu
# Against the last run that passed: a change that shouldn't move anything leaves the pictures the same.
for n in volpath wavefront gpu; do
  [ -s "$OUT/$n.pfm" ] && [ -s "$OUT/last/$n.pfm" ] && { cmp -s "$OUT/$n.pfm" "$OUT/last/$n.pfm" && echo "$n: identical to the last run" || echo "$n: changed since the last run"; }
done
[ $bad = 0 ] && { mkdir -p "$OUT/last"; cp "$OUT"/volpath.pfm "$OUT"/wavefront.pfm "$OUT/last/"; [ -s "$OUT/gpu.pfm" ] && cp "$OUT/gpu.pfm" "$OUT/last/"; echo "== PASS"; } || echo "== FAIL"
exit $bad
