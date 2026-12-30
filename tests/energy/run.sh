#!/bin/bash
# CLOSUREPLAN C0b: pbrt:energyConservation (default on; off = rough lobes as before patch 231).
#   SUITE=<typhoon-test-suite> OUT=<dir> [PKG=<Houdini package dir>] [DEVICE=cpu|gpu] tests/energy/run.sh
# With pbrt:layering=standard: exact layers always keep the energy, the setting does nothing there.
# Three materials: rough metal and glass must change with the setting, punkraylayered must not.
# In one live session on,off,on,off: every render equals a new session's with that setting; the
# default equals on. husk: the same through a RenderSettings prim.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); : "${SUITE:?}" "${OUT:?}"; DEVICE=${DEVICE:-cpu}
[ -n "${PKG:-}" ] && ENVV="HOUDINI_PACKAGE_DIR=$PKG" || ENVV="A=1"
run() { rez env houdini-22 hdpbrt -- env $ENVV "$@"; }
O=$OUT/$DEVICE; mkdir -p "$O"
one() {  # name scene
  local a="pbrt:layering=standard pbrt:pixelSamples=32 pbrt:maxDepth=8 pbrt:device=$DEVICE pbrt:threads=${THREADS:-8}"
  for s in live:1,0,1,0 on:1 off:0 default:-; do
    t=$O/tmp_$1_${s%%:*}; rm -rf "$t"; mkdir -p "$t"
    run PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR="$t" hython "$here/live.py" "$2" "$O/$1.${s%%:*}" "${s#*:}" $a \
      > "$O/$1.${s%%:*}.log" 2>&1 || echo "FAILED $1 ${s%%:*}: $(tail -n 1 "$O/$1.${s%%:*}.log")"
    rm -rf "$t"
  done
  for v in 1 0; do
    cat > "$O/$1.husk$v.usda" <<U
#usda 1.0
(
    renderSettingsPrimPath = "/Render/RenderSettings"
    subLayers = [
        @$2@
    ]
)

over "Render"
{
    over "RenderSettings"
    {
        custom bool pbrt:energyConservation = $v
        custom token pbrt:layering = "standard"
        custom int pbrt:pixelSamples = 32
        custom int pbrt:maxDepth = 8
        custom string pbrt:device = "$DEVICE"
    }
    over "Product"
    {
        over "Var"
        {
            string driver:parameters:aov:name = "C"
            token driver:parameters:aov:format = "color4f"
        }
    }
}
U
    rm -f "$O/$1.husk$v.exr"
    run husk -R HdPunkRayRendererPlugin -s /Render/RenderSettings -f 1 -n 1 -o "$O/$1.husk$v.exr" "$O/$1.husk$v.usda" \
      > "$O/$1.husk$v.log" 2>&1
    [ -f "$O/$1.husk$v.exr" ] || echo "FAILED $1 husk$v: $(tail -n 1 "$O/$1.husk$v.log")"
  done
}
[ "$DEVICE" = cpu ] && par=3 || par=1   # one job at a time on the GPU
for m in pbr/generalized_schlick_bsdf pbr/dielectric_layer open_pbr/feature_coat; do
  one "$(basename $m)" "$(realpath "$SUITE/materials/$m.usda")" &
  [ $par = 1 ] && wait
done; wait
python3 "$here/check.py" "$O"
