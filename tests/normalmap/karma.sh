#!/bin/bash
# Normal maps against Karma (GPUPLAN L17), through husk.
#
#   OUT=<work dir> [MODE=cpu|gpu] [SPP=256] [PLUGIN_HPATH=<test build>] tests/normalmap/karma.sh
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
for s in ${SCENES:-maps flat}; do
  hython "$here/make_usd.py" "$OUT" \$s
  common="--res 800 400 -f 1 -c /World/cam --headlight none --pixel-samples ${SPP:-256}"
  [ -f karma_\$s.exr ] || husk -R BRAY_HdKarma \$common -o karma_\$s.exr \$s.usda > karma_\$s.log 2>&1
  husk -R HdPunkRayRendererPlugin \$common -o punkray_\$s.exr \$s.usda > punkray_\$s.log 2>&1
done
EOS
chmod +x "$OUT/husk.sh"
$HUSK_ENV "$OUT/husk.sh"
cd "$OUT"
for s in karma_maps karma_flat punkray_maps punkray_flat; do
  "$IMGTOOL" convert --channels R,G,B --outfile $s.pfm $s.exr
done
python3 "$here/karma_compare.py" "$OUT"
