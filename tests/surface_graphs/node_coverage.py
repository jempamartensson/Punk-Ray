# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Which of Karma's shader nodes Punk Ray's graph compiler takes (GPUPLAN L17 step 5).

  hython tests/surface_graphs/node_coverage.py <work dir> [<only: substring>]

Every node Houdini's shader registry lists for Karma (source type "kma": MaterialX's ND_* nodedefs and
Karma's own kma_*) that has a numeric output gets a material of its own: the node, with no input set, on a
standard_surface's base colour. One render; what the delegate and pbrt report per material is the verdict.
Writes <work dir>/coverage.json and prints a summary. A node that passes here compiles and runs with its
defaults; whether it gives Karma's values is for the Karma cards (karma.sh).
"""
import collections, glob, json, os, re, subprocess, sys, time
import xml.etree.ElementTree as ET
from pxr import Sdr, Usd, UsdImagingGL, Gf, CameraUtil, Tf

out = sys.argv[1]
only = sys.argv[2] if len(sys.argv) > 2 else ''
os.makedirs(out, exist_ok=True)
USD = {'float': 'float', 'color3': 'color3f', 'vector3': 'vector3f', 'vector2': 'float2', 'color4': 'color4f',
       'vector4': 'float4', 'integer': 'int', 'boolean': 'bool'}

# MaterialX types of the ND_* outputs (the registry only says color / float).
types = {}
for f in glob.glob(os.path.join(os.environ['HFS'], 'houdini/materialx/libraries/**/*.mtlx'), recursive=True):
    try:
        root = ET.parse(f).getroot()
    except ET.ParseError:
        continue
    for nd in root.iter('nodedef'):
        o = [(e.get('name'), e.get('type')) for e in nd if e.tag == 'output']
        types[nd.get('name')] = (nd.get('node'), o or [('out', nd.get('type'))], os.path.basename(f))

reg = Sdr.Registry()
nodes = []
for i in sorted(reg.GetShaderNodeIdentifiers()):
    n = reg.GetShaderNodeByIdentifier(i)
    if not n or n.GetSourceType() != 'kma' or n.GetContext() != 'kma' or only not in i:
        continue
    if i in types:
        cat, outs, lib = types[i]
    else:
        sdr = {'color': 'color3', 'float': 'float', 'int': 'integer'}
        outs = [(o, sdr.get(str(n.GetShaderOutput(o).GetType()), str(n.GetShaderOutput(o).GetType())))
                for o in n.GetShaderOutputNames()]
        cat, lib = i, 'karma'
    nodes.append(dict(id=i, category=cat, lib=lib, outs=outs))

have = set(types)
def to_color(t):
    """Nodes from a value of type t to a color3 (name, id, input type)."""
    chain = {'float': ['ND_convert_float_color3'], 'vector3': ['ND_convert_vector3_color3'],
             'color4': ['ND_convert_color4_color3'], 'vector4': ['ND_convert_vector4_color4', 'ND_convert_color4_color3'],
             'vector2': ['ND_convert_vector2_vector3', 'ND_convert_vector3_color3'],
             'integer': ['ND_convert_integer_float', 'ND_convert_float_color3'],
             'boolean': ['ND_convert_boolean_float', 'ND_convert_float_color3']}.get(t, [])
    return chain if all(c in have for c in chain) else []

lines = ['#usda 1.0\n(\n    upAxis = "Z"\n    metersPerUnit = 1\n)\ndef Xform "World" {',
         '  def Camera "cam" {\n    float focalLength = 50\n    float horizontalAperture = 36\n    float verticalAperture = 36\n'
         '    float2 clippingRange = (.1, 1000)\n    matrix4d xformOp:transform = ((1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,40,1))\n'
         '    uniform token[] xformOpOrder = ["xformOp:transform"]\n  }',
         '  def DomeLight "dome" {\n    float inputs:intensity = 1\n  }']
skipped, tested = [], []
side = int(len(nodes) ** .5) + 1
for k, n in enumerate(nodes):
    name, t = n['outs'][0] if n['outs'] else ('', '')
    if t not in USD:
        n['verdict'] = 'not a pattern (%s)' % (t or 'no output')
        skipped.append(n)
        continue
    conv = to_color(t) if t != 'color3' else []
    src, s = '</World/m%d/n.outputs:%s>' % (k, name), ''
    for j, c in enumerate(conv):
        ctype = types[c][1][0][1]
        s += '      def Shader "c%d" {\n        uniform token info:id = "%s"\n        %s inputs:in.connect = %s\n        %s outputs:out\n      }\n' % (
            j, c, USD[t if j == 0 else types[conv[j - 1]][1][0][1]], src, USD[ctype])
        src = '</World/m%d/c%d.outputs:out>' % (k, j)
    x, y = (k % side - side / 2) * 1.2, (k // side - side / 2) * 1.2
    lines.append('''  def Material "m%d" {
      token outputs:mtlx:surface.connect = </World/m%d/surf.outputs:out>
      def Shader "surf" {
        uniform token info:id = "ND_standard_surface_surfaceshader"
        color3f inputs:base_color.connect = %s
        token outputs:out
      }
      def Shader "n" {
        uniform token info:id = "%s"
        %s outputs:%s
      }
%s  }
  def Mesh "q%d" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
      rel material:binding = </World/m%d>
      int[] faceVertexCounts = [4]
      int[] faceVertexIndices = [0, 1, 2, 3]
      point3f[] points = [(%g, %g, 0), (%g, %g, 0), (%g, %g, 0), (%g, %g, 0)]
      texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] ( interpolation = "vertex" )
      uniform token subdivisionScheme = "none"
  }''' % (k, k, src, n['id'], USD[t], name, s, k, k,
                                                     x, y, x + 1, y, x + 1, y + 1, x, y + 1))
    n['mat'] = '/World/m%d' % k
    tested.append(n)
lines.append('}')
usd = os.path.join(out, 'coverage.usda')
open(usd, 'w').write('\n'.join(lines) + '\n')

if os.environ.get('COVERAGE_CHILD') != '1':
    # The render in a child, so its stderr (the delegate's and pbrt's reports) can be read.
    log = os.path.join(out, 'render.log')
    env = dict(os.environ, COVERAGE_CHILD='1', PUNKRAY_DEBUG='1', PUNKRAY_TMPDIR=out, PUNKRAY_DEVICE=os.environ.get('PUNKRAY_DEVICE', 'cpu'))
    with open(log, 'w') as h:
        rc = subprocess.call([sys.executable] + sys.argv, env=env, stdout=h, stderr=subprocess.STDOUT)
    text = open(log, errors='replace').read()
    by = collections.defaultdict(list)
    for m in re.finditer(r'_World_(m\d+)\b[^\n]*', text):  # (the delegate names materials by a valid identifier)
        if "can't be used" in m.group(0) or "aren't supported" in m.group(0) or 'rror' in m.group(0):
            by['/World/' + m.group(1)].append(m.group(0))
    for n in tested:
        msgs = by.get(n['mat'], [])
        why = ''
        for l in msgs:
            w = re.search(r"can't be used: (.*?); using the input", l)
            why = why or (w and w.group(1)) or l[len(n['mat']):].strip(': ')[:160]
        why = why.replace(n['id'], '<node>')
        n['verdict'] = 'render failed' if rc else 'ok' if not msgs else 'no: ' + why
        n['messages'] = msgs[:3]
    json.dump(dict(render_rc=rc, nodes=nodes), open(os.path.join(out, 'coverage.json'), 'w'), indent=1)
    cats = collections.OrderedDict()
    for n in nodes:
        cats.setdefault((n['lib'], n['category']), []).append(n)
    ok = [c for c, v in cats.items() if all(n['verdict'] == 'ok' for n in v)]
    part = [c for c, v in cats.items() if c not in ok and any(n['verdict'] == 'ok' for n in v)]
    print('render rc %d; nodes %d (tested %d, not patterns %d); ok %d' % (
        rc, len(nodes), len(tested), len(skipped), sum(n['verdict'] == 'ok' for n in nodes)))
    print('node kinds %d: all variants ok %d, some %d' % (len(cats), len(ok), len(part)))
    why = collections.Counter(n['verdict'] for n in nodes if n['verdict'] != 'ok' and not n['verdict'].startswith('not a pattern'))
    for w, c in why.most_common(40):
        print('%5d  %s' % (c, w[:150]))
    sys.exit(0)

W = H = 256
prm = UsdImagingGL.Engine.Parameters(); prm.rendererPluginId = 'HdPunkRayRendererPlugin'
stage = Usd.Stage.Open(usd)
e = UsdImagingGL.Engine(prm)
e.SetRendererSetting('pbrt:pixelSamples', 1)
e.SetRenderBufferSize(Gf.Vec2i(W, H))
e.SetFraming(CameraUtil.Framing(Gf.Range2f(Gf.Vec2f(0), Gf.Vec2f(W, H)), Gf.Rect2i(Gf.Vec2i(0), W, H)))
e.SetCameraPath('/World/cam')
start = time.time()
while True:
    try: e.Render(stage.GetPseudoRoot(), UsdImagingGL.RenderParams())
    except Tf.ErrorException: pass
    if e.IsConverged() or time.time() - start > 900: break
    time.sleep(.05)
sys.stderr.flush()
os._exit(0)
