#!/bin/bash
# UsdLux spot and distant lights: Punk Ray vs Karma CPU, both through husk
# (PERFPLAN P7 UsdLux conformance check; scenes from make_scenes.py).
#
#   OUT=<work dir> tests/usdlux_karma/run.sh
#
# HUSK_ENV (default "rez env houdini-22 hdpbrt --"), OCIO_CG (Houdini's ACES
# cg-config), SPP (256). compare.py prints, per scene, the frame mean and
# ring means around the light's axis (Punk Ray / Karma) and the analytic
# value where there is one.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${OUT:?work dir}"
HUSK_ENV=${HUSK_ENV:-"rez env houdini-22 hdpbrt --"}
OCIO_CG=${OCIO_CG:-$(ls /opt/hfs22.0.508/packages/ocio/cg-config-*.ocio | head -1)}
SPP=${SPP:-256}
python3 "$here/make_scenes.py" "$OUT"
mkdir -p "$OUT/karma" "$OUT/punkray"
cat > "$OUT/husk.sh" <<EOS
#!/bin/bash
cd "$OUT"
for s in *.usda; do
  n=\${s%.usda}
  for r in karma:BRAY_HdKarma punkray:HdPunkRayRendererPlugin; do
    d=\${r%%:*}; p=\${r#*:}
    [ -f \$d/\$n.exr ] || OCIO="$OCIO_CG" husk -R \$p --res 200 200 -f 1 -c /World/cam \
        --pixel-samples $SPP -o \$d/\$n.exr \$s > \$d/\$n.log 2>&1 || echo "\$d \$n failed"
  done
done
EOS
chmod +x "$OUT/husk.sh"
$HUSK_ENV "$OUT/husk.sh"
$HUSK_ENV hython "$here/compare.py" "$OUT"
