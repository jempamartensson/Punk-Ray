#!/bin/bash
# PERFPLAN P2: UDIM sets, tile files, .tx/TIFF conversion.
#   tests/textures/run.sh     (PBRT overrides the binary; HUSK=0 skips the husk part)
# pbrt: <UDIM>, <UVTILE> and %(UDIM)d sets equal a quad per tile (to float rounding;
# the missing tile reads punkraydefault); tile files cold and warm equal off.
# husk (Houdini Indie): udim.usda's tiles and missing-tile fallback against Karma;
# .tx UDIM tiles and a .tif (made with imaketx) bit-identical to their PNG sources;
# a dome light from a .tx equal to the same image as EXR.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
PBRT=${PBRT:-$root/build/pbrt/punkray}
HUSK=${HUSK:-1}
REZ=${REZ:-"rez env houdini-22 hdpbrt --"}
W=$(mktemp -d)
fails=0
check() { if "${@:2}"; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }

python3 "$here/make_scenes.py" "$W"
cd "$W"
for n in ref udim uvtile houdini; do "$PBRT" --quiet --tiled-textures 0 --outfile $n.exr $n.pbrt; done
for n in udim uvtile houdini; do
  check "pbrt: $n set equals a quad per tile" python3 "$here/compare.py" close $n.exr ref.exr
done
for m in cold warm; do "$PBRT" --quiet --tiled-textures "$W/tiles" --outfile t_$m.exr udim.pbrt; done
check "pbrt: UDIM with tile files (cold) equals off" python3 "$here/compare.py" same t_cold.exr udim.exr
check "pbrt: UDIM with tile files (warm) equals off" python3 "$here/compare.py" same t_warm.exr udim.exr

if [ "$HUSK" != 0 ]; then
  cp "$here/udim.usda" .
  husk() { $REZ husk -R "$1" -c /World/cam -o "$W/$2" --res 640 320 "$3" > "$W/$2.log" 2>&1 &&
           ! grep -q "hdpbrt failed" "$W/$2.log"; }
  export PUNKRAY_CONVERTED_IMAGES=$W/conv PUNKRAY_TILED_TEXTURES=$W/tiles
  check "husk: Punk Ray renders udim.usda" husk HdPunkRayRendererPlugin pr.exr udim.usda
  check "husk: Karma renders udim.usda" husk BRAY_HdKarma karma.exr udim.usda
  check "husk: UDIM tiles and missing-tile fallback match Karma" \
    python3 "$here/compare.py" karma pr.exr karma.exr
  # .tx and TIFF: the same images through imaketx.
  printf '%s\n' "for t in 1001 1002 1003 1011 1013; do imaketx col.\$t.png tx.\$t.tx; done" \
    "imaketx col.1001.png plain.tif" "imaketx col.1001.png dome.tx" \
    "hoiiotool dome.tx -o dome_ref.png" > mk.sh
  $REZ bash mk.sh > mk.log 2>&1
  sed 's#@./col_<UVTILE>.png@#@./col.1001.png@#' udim.usda > ref.usda
  sed 's#@./col.<UDIM>.png@#@./tx.<UDIM>.tx@#; s#@./col_<UVTILE>.png@#@./plain.tif@#' udim.usda > tx.usda
  husk HdPunkRayRendererPlugin ref.exr ref.usda
  check "husk: .tx UDIM set and .tif render as their PNGs" \
    bash -c "$(declare -f husk); REZ='$REZ' W='$W' husk HdPunkRayRendererPlugin tx.exr tx.usda && python3 '$here/compare.py' same tx.exr ref.exr"
  for f in dome.tx dome_ref.png; do
    sed "s#float inputs:intensity = 1#float inputs:intensity = 1\n        asset inputs:texture:file = @./$f@#" ref.usda > d_$f.usda
    husk HdPunkRayRendererPlugin d_$f.exr d_$f.usda
  done
  check "husk: dome light from a .tx equals its PNG" \
    python3 "$here/compare.py" same d_dome.tx.exr d_dome_ref.png.exr
fi
echo "work dir: $W"
exit $((fails > 0))
