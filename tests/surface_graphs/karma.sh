#!/bin/bash
# Node graphs on surface inputs against Karma (GPUPLAN L17 step 2), through husk.
#
#   OUT=<work dir> [MODE=cpu|gpu] [SPP=128] [PLUGIN_HPATH=<test build>] tests/surface_graphs/karma.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
mkdir -p "$OUT"
HUSK_ENV=${HUSK_ENV:-"rez env houdini-22 hdpbrt --"}
IMGTOOL=${IMGTOOL:-punkray-imgtool}
cat > "$OUT/husk.sh" <<EOS
#!/bin/bash
set -e
cd "$OUT"
[ -n "${PLUGIN_HPATH:-}" ] && export HOUDINI_PATH='${PLUGIN_HPATH:-}:&'
export PUNKRAY_DEVICE=${MODE:-cpu}
hython "$here/make_usd.py" "$OUT" "$IMGTOOL"
common="--res 1000 1000 -f 1 -c /World/cam --headlight none --pixel-samples ${SPP:-128}"
[ -f karma.exr ] || husk -R BRAY_HdKarma \$common -o karma.exr graphs.usda > karma.log 2>&1
husk -V2 -R HdPunkRayRendererPlugin \$common -o punkray.exr graphs.usda > punkray.log 2>&1
EOS
chmod +x "$OUT/husk.sh"
$HUSK_ENV "$OUT/husk.sh"
cd "$OUT"
for s in karma punkray; do
  "$IMGTOOL" convert --channels R,G,B --outfile $s.pfm $s.exr
done
grep -i 'hdPunkRay:\|warning\|error' punkray.log | sort -u | head -20 || true
python3 "$here/karma_compare.py" "$OUT"
