#!/bin/bash
# The values of every MaterialX node the graph compiler takes, against Karma (GPUPLAN L17 step 5), through husk.
#
#   OUT=<work dir> [MODE=cpu|gpu] [ONLY=<substring>] [SURFACE=1 SPP=256] [PLUGIN_HPATH=<test build>] tests/surface_graphs/values.sh
#
# Runs node_coverage.py first (which nodes compile), then renders their cards with Karma and Punk Ray.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
mkdir -p "$OUT/coverage"
HUSK_ENV=${HUSK_ENV:-"rez env houdini-22 hdpbrt --"}
IMGTOOL=${IMGTOOL:-punkray-imgtool}
cat > "$OUT/husk.sh" <<EOS
#!/bin/bash
set -e
cd "$OUT"
[ -n "${PLUGIN_HPATH:-}" ] && export HOUDINI_PATH='${PLUGIN_HPATH:-}:&'
export PUNKRAY_DEVICE=${MODE:-cpu}
export IMGTOOL="$IMGTOOL"
[ -f coverage/coverage.json ] && [ -z "${RECOVER:-}" ] || hython "$here/node_coverage.py" "$OUT/coverage" > coverage.log 2>&1
hython "$here/node_values.py" make "$OUT" "$OUT/coverage/coverage.json" "${ONLY:-}" | tee make.log
res=\$(sed -n 's/.*render at //p' make.log)
common="--res \$res \$res -f 1 -c /World/cam --headlight none --pixel-samples ${SPP:-64}"
export SURFACE=${SURFACE:-}
[ -f karma.exr ] && [ -z "${ONLY:-}${REKARMA:-}" ] || husk -R BRAY_HdKarma \$common -o karma.exr values.usda > karma.log 2>&1
husk -V2 -R HdPunkRayRendererPlugin \$common -o punkray.exr values.usda > punkray.log 2>&1
EOS
chmod +x "$OUT/husk.sh"
$HUSK_ENV "$OUT/husk.sh"
cd "$OUT"
for s in karma punkray; do
  "$IMGTOOL" convert --channels R,G,B --outfile $s.pfm $s.exr
done
grep -i 'hdPunkRay:\|warning\|error' punkray.log | sort -u | head -20 || true
python3 "$here/node_values.py" compare "$OUT"
