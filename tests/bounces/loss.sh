#!/bin/bash
# punkray:limitLoss through husk: see loss.py.
#
#   OUT=<work dir> [MODES="cpu cpu-wf gpu"] [HUSK=...] [HYTHON=...] tests/bounces/loss.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:?set OUT}
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
MODES=${MODES:-"cpu cpu-wf gpu"}
mkdir -p "$OUT" && cd "$OUT" || exit 1
rm -f ./*.exr
python3 "$here/loss.py" write "$OUT" $MODES || exit 1
for f in *_free.usda *_loss.usda *_cut.usda; do
  $HUSK -R HdPunkRayRendererPlugin -s /LossRender/r -f 1 -n 1 -V3 "$f" > "${f%.usda}.log" 2>&1
done
$HYTHON "$here/loss.py" check "$OUT" $MODES
