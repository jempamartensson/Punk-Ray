#!/bin/bash
# Renders the dive bar showcase (examples/dive_bar/dive_bar.png) from
# dive_bar.hiplc: writes its stage to dive_bar.usdc, then renders that with husk.
# GPU by default (PUNKRAY_DEVICE=cpu for the CPU); RES 1024, SPP 128.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
HYTHON=${HYTHON:-"rez env houdini-22 hdpbrt -- hython"}
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
RES=${RES:-1024}
SPP=${SPP:-128}
$HYTHON "$here/export_stage.py" "$here/dive_bar.hiplc" "$here/dive_bar.usdc" "$SPP"
PUNKRAY_DEVICE=${PUNKRAY_DEVICE:-gpu} $HUSK -V1 -R HdPunkRayRendererPlugin -s /Render/rendersettings \
    --res "$RES" "$RES" --headlight none -o "$here/dive_bar.exr" "$here/dive_bar.usdc"
$HYTHON "$here/../exr2png.py" "$here/dive_bar.exr" "$here/dive_bar.png"
rm -f "$here/dive_bar.exr" "$here/dive_bar.usdc"
