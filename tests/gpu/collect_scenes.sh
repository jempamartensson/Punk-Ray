#!/bin/bash
# Collect pbrt scenes for the backend comparison (compare_backends.py):
# hdPunkRay writes each USD test scene as a .pbrt (PUNKRAY_SCENE_API=0: the file
# path; kept with PUNKRAY_KEEP_TMP, PLYs and textures beside it), plus the pbrt-only
# scenes of tests/instanced_lights.
#
#   OUT=<work dir> [SUITE=<typhoon-test-suite>] [PYRO_SCENE=<pyro_scene.usda>] \
#   [MOORELANE=<shot.usda over Intel's Moore Lane>] \
#   tests/gpu/collect_scenes.sh
#
# Writes $OUT/scenes/<name>/... and $OUT/scenes.txt ("name path" per line).
# HYTHON as elsewhere (default "rez env houdini-22 hdpbrt -- hython"). With
# SUITE, the Typhoon material fixtures (pbr, open_pbr, standard_surface) are
# included too.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tests=$(cd "$here/.." && pwd)
: "${OUT:?}"
HYTHON=${HYTHON:-"rez env houdini-22 hdpbrt -- hython"}
mkdir -p "$OUT/scenes" "$OUT/gen"
list="$OUT/scenes.txt"
: > "$list"

# One USD scene -> its last written pbrt scene. $1 name, $2 usda, $3 "rs"
# (RenderSettings: render_hdpbrt.py) or "cam" (render_settings.py, /World/cam),
# $4 frame (default 1).
collect() {
  local name=$1 usd=$2 mode=$3 frame=${4:-1}
  local dir="$OUT/scenes/$name"
  rm -rf "$dir"; mkdir -p "$dir"
  if [ "$mode" = rs ]; then
    PUNKRAY_SCENE_API=0 PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR="$dir" $HYTHON "$tests/typhoon/render_hdpbrt.py" "$usd" $frame:$frame \
      "$dir/img" pbrt:maxDepth=16 pbrt:pixelSamples=1 > "$dir/collect.log" 2>&1
  else
    PUNKRAY_SCENE_API=0 PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR="$dir" $HYTHON "$tests/render_settings.py" "$dir/img.png" "$usd" $frame \
      pbrt:pixelSamples=1 > "$dir/collect.log" 2>&1
  fi
  local scene
  scene=$(ls -t $(find "$dir" -name 'scene_*.pbrt') 2>/dev/null | head -1)
  if [ -n "$scene" ]; then echo "$name $scene" >> "$list"; else echo "no scene: $name"; fi
}

for usd in "$tests"/*.usda; do
  name=$(basename "${usd%.usda}")
  if grep -q "RenderSettings" "$usd"; then collect "$name" "$usd" rs; else collect "$name" "$usd" cam; fi
done
collect ir_scene "$tests/spectral/ir_scene.usda" cam
collect ir_scene_infrared "$tests/spectral/ir_scene_infrared.usda" cam

# Generated scenes (primvars, material inputs, instancing, displacement).
gen="$OUT/gen"
$HYTHON "$tests/primvars/make_primvar_scene.py" "$gen" > /dev/null
$HYTHON "$tests/primvars/make_curve_point_scene.py" "$gen" > /dev/null
$HYTHON "$tests/primvars/make_inputs_scene.py" "$gen" > /dev/null
$HYTHON "$tests/primvars/make_instance_primvars_scene.py" "$gen" > /dev/null
$HYTHON "$tests/instanced_lights/make_instanced_lights_scene.py" "$gen" 100 > /dev/null
$HYTHON "$tests/displacement/make_displacement_scene.py" "$gen" "$(command -v punkray-imgtool || echo punkray-imgtool)" > /dev/null 2>&1
$HYTHON "$tests/displacement/make_procedural_scene.py" "$gen" "$(command -v punkray-imgtool || echo punkray-imgtool)" > /dev/null 2>&1
$HYTHON "$tests/displacement/make_primvar_motion_scene.py" "$gen" > /dev/null 2>&1
$HYTHON "$tests/splats/make_splat_scene.py" "$gen/splat_scene.usda" > /dev/null    # L5
$HYTHON "$tests/splats/make_splat_scene.py" "$gen/splats_only.usda" --splats-only > /dev/null
$HYTHON "$tests/lens/make_lens_scene.py" "$gen/lens_singlet.usda" "$tests/lens/test_singlet.ext.dat" 4 pentagon > /dev/null  # L6
$HYTHON "$tests/film/make_film_scene.py" "$gen/film_scene.usda" > /dev/null  # L7
for s in primvars curves_points inputs_pv instance_primvars instanced_lights_100 displacement \
         procedural primvar_motion splat_scene splats_only lens_singlet film_scene; do
  [ -f "$gen/$s.usda" ] && collect "gen_$s" "$gen/$s.usda" rs || echo "not generated: $s"
done

# Karma pyro shader (fire emission as a coefficient, patch 35): PYRO_SCENE, the
# pyro_scene.usda tests/pyro/run_pyro.sh builds (frames 1-5).
if [ -n "${PYRO_SCENE:-}" ]; then
  for f in 1 2 3 4 5; do collect "pyro_f$f" "$PYRO_SCENE" rs $f; done
fi

# Typhoon material fixtures.
if [ -n "${SUITE:-}" ]; then
  for g in pbr open_pbr standard_surface; do
    for usd in "$SUITE"/materials/$g/*.usda; do
      collect "mat_${g}--$(basename "${usd%.usda}")" "$usd" rs
    done
  done
fi

# A production scene, not in this repository (13.7 M faces, about 230,000 instances, 52 lights; 860 MB
# as .pbrt): the living room, small. Its instances and light count are what the small scenes don't have.
if [ -n "${MOORELANE:-}" ]; then
  mkdir -p "$gen"
  cat > "$gen/moorelane_scene.usda" <<USDA
#usda 1.0
( subLayers = [@$MOORELANE@] )
over "Render"
{
    over "rendersettings"
    {
        rel camera = </cameras/altCams/cam_livingRoomFireplace>
        uniform int2 resolution = (480, 270)
    }
}
USDA
  collect moorelane "$gen/moorelane_scene.usda" rs
  # Leaves cut out by an opacity texture (hashed from the ray, as feature_opacity): 111 first hits of 129,600 differ
  # between the CPU integrators, all on or beside them.
  sed -i 's|^\(moorelane .*\)$|\1 aovs=stat|' "$list"
fi

# pbrt-only scenes.
python3 "$tests/instanced_lights/make_pbrt_scenes.py" "$OUT/scenes/pbrt_instlights" > /dev/null
for s in inst inst2 moving2 movingN pvinst; do
  echo "pbrt_$s $OUT/scenes/pbrt_instlights/$s.pbrt" >> "$list"
done
# Scenes that need more samples for stable statistics: fireflies (a small sun
# in a smooth coat), or a fast scene whose 64-spp noise floor is too rough.
sed -i 's|^\(terminator_scene .*\)$|\1 spp=1024|; s|^\(implicit_scene .*\)$|\1 spp=256|; s|^\(pyro_f[0-9] .*\)$|\1 spp=256|; s|^\(volume_scene .*\)$|\1 aovs=stat|' "$list"
# First hits through media or thin walls (compare_backends.py aovs=stat).
sed -i 's|^\(mat_pbr--anisotropic_vdf_volume_only .*\)$|\1 aovs=stat|; s|^\(mat_open_pbr--soapbubble .*\)$|\1 aovs=stat|; s|^\(mat_standard_surface--input_thin_walled .*\)$|\1 aovs=stat|; s|^\(mat_open_pbr--feature_opacity .*\)$|\1 aovs=stat|' "$list"
# Gaussian splats: stochastic acceptance hashed from the ray, so ulp-different GPU
# camera rays pick other splats in a few percent of pixels (as feature_opacity).
sed -i 's|^\(gen_splat_scene .*\)$|\1 aovs=stat|; s|^\(gen_splats_only .*\)$|\1 aovs=stat|' "$list"
# The film scene's small bright emitters make the 64-spp noise floor unstable between seed pairs.
sed -i 's|^\(gen_film_scene .*\)$|\1 spp=256|' "$list"
# Coverage (alpha) is only recorded without a dome: a no-dome variant of
# curves_points for the --aovs check.
cp_scene=$(awk '$1 == "curves_points" {print $2}' "$list")
if [ -n "$cp_scene" ]; then
  sed -e '/LightSource "infinite"/d' \
      -e 's/"bool punkrayids" true/"bool punkrayids" true "bool punkrayalpha" true/' \
      "$cp_scene" > "$(dirname "$cp_scene")/nodome.pbrt"
  echo "curves_points_nodome $(dirname "$cp_scene")/nodome.pbrt" >> "$list"
fi
echo "$(wc -l < "$list") scenes in $list"
