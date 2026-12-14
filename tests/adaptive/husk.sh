#!/bin/bash
# PERFPLAN P4: pbrt:adaptiveSampling through husk. Per device: the image differs from the uniform
# one and has the same brightness, no warnings; with path guiding it warns and still renders.
#   [MODES="cpu cpu-wf gpu"] [HUSK=...] [HYTHON=...] tests/adaptive/husk.sh
set -uo pipefail
HUSK=${HUSK:-"rez env houdini-22 hdpbrt -- husk"}
HYTHON=${HYTHON:-"rez env houdini-22 -- hython"}
MODES=${MODES:-"cpu cpu-wf gpu"}
keep=${OUT:+1}
out=${OUT:-$(mktemp -d)}
mkdir -p "$out" && cd "$out" || exit 1
rm -f ./*.exr
scene() {  # name mode extra settings
    local dev
    case $2 in cpu) dev='';; cpu-wf) dev='string pbrt:integratorMode = "wavefront"';; gpu) dev='string pbrt:device = "gpu"';; esac
    cat > "$1.usda" <<U
#usda 1.0
(
    upAxis = "Y"
    metersPerUnit = 1
)
def Scope "Render" {
  def RenderSettings "s" {
    int2 resolution = (320, 240)
    rel products = </Render/p>
    rel camera = </cam>
    int pbrt:pixelSamples = 64
    $dev
    $3
  }
  def RenderProduct "p" {
    token productName = "$1.exr"
    rel orderedVars = </Render/c>
  }
  def RenderVar "c" {
    token dataType = "color4f"
    string sourceName = "C"
    token sourceType = "raw"
    string driver:parameters:aov:name = "C"
    token driver:parameters:aov:format = "color4f"
  }
}
def Camera "cam" {
  float focalLength = 0.35
  float horizontalAperture = 0.36
  float verticalAperture = 0.27
  float2 clippingRange = (0.1, 1000)
  double3 xformOp:translate = (0, 1, 5)
  uniform token[] xformOpOrder = ["xformOp:translate"]
}
def DomeLight "dome" {
  float inputs:intensity = 0.4
}
def SphereLight "key" {
  float inputs:radius = 0.25
  float inputs:intensity = 40
  double3 xformOp:translate = (1.5, 2.6, 0.5)
  uniform token[] xformOpOrder = ["xformOp:translate"]
}
def Sphere "ball" {
  double radius = 0.6
  double3 xformOp:translate = (0, 0.6, 0)
  uniform token[] xformOpOrder = ["xformOp:translate"]
}
def Mesh "floor" {
  int[] faceVertexCounts = [4]
  int[] faceVertexIndices = [0, 1, 2, 3]
  point3f[] points = [(-5, 0, 5), (5, 0, 5), (5, 0, -5), (-5, 0, -5)]
  uniform token subdivisionScheme = "none"
}
U
    $HUSK -R HdPunkRayRendererPlugin -s /Render/s -f 1 -n 1 -V3 "$1.usda" > "$1.log" 2>&1
}
on="bool pbrt:adaptiveSampling = 1"
for m in $MODES; do scene $m-u $m ""; scene $m-a $m "$on"; done
scene guided cpu "$on
    string pbrt:guiding = \"surface\""
cat > check.py <<'P'
import os, re, sys
import numpy as np, OpenImageIO as oiio
fail = False
def check(name, ok):
    global fail
    fail |= not ok; print('PASS ' if ok else 'FAIL ', name, flush=True)
def rd(n):
    f = oiio.ImageInput.open(n + '.exr')
    return None if not f else np.asarray(f.read_image('float'))[..., :3].astype(float)
for m in sys.argv[1:]:
    u, a = rd(m + '-u'), rd(m + '-a')
    check(m + ': both render', u is not None and a is not None)
    if u is None or a is None: continue
    check(m + ': adaptive differs from uniform', not np.array_equal(u, a))
    r = a.mean() / u.mean() - 1
    check('%s: brightness %+.2f%%, within 1%%' % (m, 100 * r), abs(r) < .01)
    check(m + ': no warning', not re.search('sampling\\s+uniformly', open(m + '-a.log').read()))
check('path guiding: says it samples uniformly', bool(re.search('sampling\\s+uniformly', open('guided.log').read())))
check('path guiding: renders', os.path.exists('guided.exr'))
sys.exit(fail)
P
$HYTHON check.py $MODES; rc=$?
if [ -z "$keep" ] && [ $rc = 0 ]; then rm -rf "$out"; else echo "work dir: $out"; fi
exit $rc
