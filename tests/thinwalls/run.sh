#!/bin/bash
# Thin-walled subsurface through husk against Karma, on the CPU, the CPU wavefront and the GPU.
#
#   OUT=<work dir> [SPP=256] [HUSK=...] [HYTHON=...] tests/thinwalls/run.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
fail=0
for r in karma cpu cpu-wf gpu; do
  [ $r = karma ] && { d=BRAY_HdKarma; m=cpu; } || { d=HdPunkRayRendererPlugin; m=$r; }
  python3 "$here/thin_sheets.py" write "$OUT/$r" "${SPP:-256}" $m || exit 1
  (cd "$OUT/$r" && rm -f ./*.exr && for f in *.usda; do $HUSK -R $d -s /Render/r -f 1 "$f" > "${f%.usda}.log" 2>&1; done)
  [ $r = karma ] || { echo "== $r"; $HYTHON "$here/thin_sheets.py" compare "$OUT/$r" "$OUT/karma" || fail=1; }
done
exit $fail
