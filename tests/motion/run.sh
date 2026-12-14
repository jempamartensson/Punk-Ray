#!/bin/bash
# Motion blur per object (primvars pbrt:motionBlur, pbrt:xformSamples, pbrt:geoSamples and Karma's
# karma:object:mblur, xformsamples, geosamples) through husk: the keys of every object in the
# exported scene, and the image where blur is off.
# Then the same changed in a live session, on a hidden display (live.py).
#   [HUSK=...] [HYTHON=...] [HYTHON_PLUGIN=...] [OUT=dir] tests/motion/run.sh
set -uo pipefail
tests=$(cd "$(dirname "$0")/.." && pwd)
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
HYTHON_PLUGIN=${HYTHON_PLUGIN:-"rez env houdini-22 hdpbrt -- hython"}
keep=${OUT:+1}
out=${OUT:-$(mktemp -d)}
mkdir -p "$out" && cd "$out" || exit 1
. "$tests/motion/mk.sh"
off='bool pbrt:motionBlur = 0'
over() { printf 'over "%s"\n{\n%s\n}\n' "$1" "$2"; }
P='custom bool primvars:pbrt:motionBlur'
K='custom bool primvars:karma:object:mblur'
mk plain "" ""
mk global_off "$off" ""
mk red_off "" "$(over red "$P = 0")"
mk red_off_karma "" "$(over red "$K = 0")"
mk red_on_karma "$off" "$(over red "$K = 1")"
mk pbrt_wins "" "$(over red "$P = 1
$K = 0")"
mk flag_off "" "$(over flag "$P = 0")"
mk flag_on "$off" "$(over flag "$P = 1")"
mk disabled "bool disableMotionBlur = 1" "$(over red "$P = 1")"
mk samples "" "$(over red 'custom int primvars:pbrt:xformSamples = 5')
$(over flag 'custom int primvars:karma:object:geosamples = 4')"
mk samples_one "" "$(over red 'custom int primvars:karma:object:xformsamples = 1')
$(over flag 'custom int primvars:pbrt:geoSamples = 1')"
mk cubes_off "" "$(over cubes "$(over proto "$(over cube "$P = 0")")")"
mk inherited "" "$P = 0"
mk cam "" "" "$tests/camera_motion.usda"
mk cam_off "$off" "" "$tests/camera_motion.usda"
for f in *.usda; do render "${f%.usda}"; done
$HYTHON "$tests/motion/check.py" "$tests"; fail=$?
"$tests/viewport/hidden.sh" $HYTHON_PLUGIN "$tests/motion/live.py" "$tests/motion_scene.usda" 2> live.log | grep -E "^(PASS|FAIL)" > live.txt
cat live.txt
[ "$(grep -c ^PASS live.txt)" = 8 ] || { echo "FAIL  live: not all 8 steps passed"; tail -5 live.log; fail=1; }
[ -z "$keep" ] && rm -rf "$out"
exit $fail
