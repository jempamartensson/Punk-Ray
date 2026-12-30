#!/bin/bash
# Materials with more layers than pbrt takes: rendered with the standard material and a line in the log, never no
# picture. Stacks of 3, 7 and 12 coats: all fit / the CPU only / neither.
#   OUT=<dir> [HYTHON="<hython with the delegate>"] [DEVICES="cpu gpu"] limits.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); : "${OUT:?}"; HYTHON=${HYTHON:-"rez env houdini-22 hdpbrt -- hython"}
mkdir -p "$OUT"; python3 - "$OUT/limits.usda" <<'P'
import sys
o = ['#usda 1.0\n(\n    upAxis = "Y"\n)\ndef Camera "cam" {\n    float2 clippingRange = (0.1, 100)\n    double3 xformOp:translate = (0, 0, 12)\n'
     '    uniform token[] xformOpOrder = ["xformOp:translate"]\n}\ndef DomeLight "dome" {\n    float inputs:intensity = 1\n}']
for i, n in enumerate((3, 7, 12)):
    m = [f'def Material "m{n}" {{\n    token outputs:mtlx:surface.connect = </m{n}/s.outputs:out>',
         '    def Shader "b" {\n        uniform token info:id = "ND_oren_nayar_diffuse_bsdf"\n        color3f inputs:color = (0.6, 0.3, 0.1)\n        token outputs:out\n    }']
    top = 'b'
    for k in range(n):
        m += [f'    def Shader "d{k}" {{\n        uniform token info:id = "ND_dielectric_bsdf"\n        float inputs:ior = {1.2 + .05 * k:.2f}\n'
              f'        float2 inputs:roughness = (0.1, 0.1)\n        token outputs:out\n    }}',
              f'    def Shader "l{k}" {{\n        uniform token info:id = "ND_layer_bsdf"\n        token inputs:top.connect = </m{n}/d{k}.outputs:out>\n'
              f'        token inputs:base.connect = </m{n}/{top}.outputs:out>\n        token outputs:out\n    }}']
        top = f'l{k}'
    m += [f'    def Shader "s" {{\n        uniform token info:id = "ND_surface"\n        token inputs:bsdf.connect = </m{n}/{top}.outputs:out>\n        token outputs:out\n    }}\n}}']
    o += m + [f'def Sphere "s{n}" (\n    prepend apiSchemas = ["MaterialBindingAPI"]\n) {{\n    double radius = 1\n    rel material:binding = </m{n}>\n'
              f'    double3 xformOp:translate = ({3 * (i - 1)}, 0, 0)\n    uniform token[] xformOpOrder = ["xformOp:translate"]\n}}']
open(sys.argv[1], 'w').write('\n'.join(o) + '\n')
P
bad=0
for d in ${DEVICES:-cpu}; do
  rm -f "$OUT/$d"/*.pfm; mkdir -p "$OUT/$d"
  PUNKRAY_DUMP_MATERIALS=1 timeout 90 $HYTHON "$here/../typhoon/render_hdpbrt.py" "$OUT/limits.usda" 1:1 "$OUT/$d" pbrt:pixelSamples=32 \
    pbrt:device=$d pbrt:layering=exact > "$OUT/$d.log" 2>&1
  not=$(grep -a 'hdPunkRay not layers' "$OUT/$d.log" | sed 's/.*not layers [^ ]*m\([0-9]*\): .*/\1/' | sort -nu | tr '\n' ' ')
  want=$([ $d = gpu ] && echo "7 12 " || echo "12 ")
  ls "$OUT/$d"/*.pfm > /dev/null 2>&1 && [ "$not" = "$want" ] && r=ok || { r=WRONG; bad=1; }
  echo "$r $d: standard for stacks of $not(expected $want), picture: $(ls "$OUT/$d" | tr '\n' ' ')"
  grep -a 'hdPunkRay not layers' "$OUT/$d.log" | sort -u
done
[ $bad = 0 ] && echo PASS; exit $bad
