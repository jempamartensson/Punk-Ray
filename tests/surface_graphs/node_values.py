# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""The values of MaterialX nodes against Karma (GPUPLAN L17 step 5).

  hython node_values.py make <work dir> <coverage.json> [<only: substring>]   -> values.usda, values.json
  python3 node_values.py compare <work dir>                                   (karma.pfm, punkray.pfm)

Every node that node_coverage.py found to compile gets a card that only emits: its output (as a colour, x 0.25
+ 0.25 so -1..3 shows) is the emission colour, so a pixel is the node's value, without noise. The node's first
two numeric inputs are driven by the card's uv (A = (u, v, 1 - u, .8), B = (v, .6, u, .5), cut to the input's
width); the others keep their defaults. values.sh renders the stage with Karma and Punk Ray.
"""
import json, os, sys

CELL = 32
# SURFACE=1: the cards are diffuse under a white sky instead of emitting (values 0..1 only, some noise).
SURFACE = bool(os.environ.get('SURFACE'))
USD = {'float': 'float', 'color3': 'color3f', 'vector3': 'vector3f', 'vector2': 'float2', 'color4': 'color4f',
       'vector4': 'float4', 'integer': 'int', 'boolean': 'bool'}
W = {'float': 1, 'vector2': 2, 'color3': 3, 'vector3': 3, 'color4': 4, 'vector4': 4}


# Nodes whose inputs the uv ramps can't drive (the values are far outside the input's range): defaults only.
NODRIVE = {'blackbody'}
# Outputs far from 0..1 (Karma's pixels stop at 20): shown times this.
SCALE = {'hmtlxudimpatch': .001, 'gltf_iridescence_thickness': .002, 'blackbody': .05}
# What Punk Ray reports and doesn't do yet (README): listed, not failures.
KNOWN_UNSUPPORTED = ('unsupported node ND_blackbody', 'only the distance output is supported', 'only the out output is supported', 'only a weightexp of 7', 'only between linear Rec.709 and scene-linear', 'only the Euclidean metric is supported',
                     "tangents aren't supported on emission inputs", 'heighttonormal is only supported into normals',
                     "interpolation isn't supported",
                     "the keys aren't in order")
# A random number for every value of a driven input: noise, compared by its mean.
NOISY = ('ND_randomcolor_', 'ND_randomfloat_', 'case:voronoi2d', 'case:khex')
# Integer ids: random bits, nothing to compare.
SKIP_OUTPUTS = {('flake2d', 'id'), ('flake3d', 'id')}
# Where Karma (mxstd.h) and MaterialX differ, Punk Ray follows MaterialX.
KARMA_DIFFERS = {
    'ND_dodge_': "Karma's dodge is 1 - B / (1 - F), MaterialX's B / (1 - F)",
    'ND_max_color4': "Karma's max of two color4 gives the minimum",
    'ND_atan2_vector': "Karma takes the first component only",
    'ND_randomfloat_integer': "min > max on half the card",
    'ND_transformmatrix_vector2M3': "Karma's value doesn't follow the input",
    'ND_normalmap_': "the card's colours aren't a normal map (blue under .5): Karma keeps such normals above the surface",
    'ND_gltf_normalmap': "the card's colours aren't a normal map (blue under .5): Karma keeps such normals above the surface",
    'ND_UsdUVTexture_23:': "no file: Karma gives the red channel's fallback for g, b and a",
}


def make(out, coverage, only):
    import glob
    import xml.etree.ElementTree as ET
    defs = {}
    for f in glob.glob(os.path.join(os.environ['HFS'], 'houdini/materialx/libraries/**/*.mtlx'), recursive=True):
        try:
            root = ET.parse(f).getroot()
        except ET.ParseError:
            continue
        for nd in root.iter('nodedef'):
            defs.setdefault(nd.get('name'), nd)
    # A card for every numeric output.
    types = set(W) | {'integer', 'boolean'}
    nodes = [dict(n, out=o) for n in json.load(open(coverage))['nodes']
             if n['verdict'] == 'ok' and n['id'] in defs and only in n['id']
             for o in n['outs'] if o[1] in types and (n['category'], o[0]) not in SKIP_OUTPUTS]
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from value_cases import CASES
    nodes += [dict(id=c['id'], category='case', out=c['out'], outs=[c['out']], case=c) for c in CASES
              if only in 'case:' + c['label'] and (SURFACE or not c.get('surface'))]
    # The cases' images: smooth colours, and a normal map of bumps.
    import math, struct, subprocess
    def image(name, f, n=64):
        with open(os.path.join(out, name + '.pfm'), 'wb') as o:
            o.write(b'PF\n%d %d\n-1\n' % (n, n))
            for y in range(n):
                for x in range(n):
                    o.write(struct.pack('<3f', *f((x + .5) / n, (y + .5) / n)))
        subprocess.check_call([os.environ.get('IMGTOOL', 'punkray-imgtool'), 'convert', '--outfile',
                               os.path.join(out, name + '.exr'), os.path.join(out, name + '.pfm')])
    tau = 2 * math.pi
    image('tex', lambda u, v: (.5 + .4 * math.sin(tau * u), .5 + .4 * math.sin(tau * (v + .3 * math.sin(tau * u))),
                               .5 + .4 * math.cos(tau * (u + v))))
    def bump(u, v):
        x, y = .5 * math.cos(tau * u), .35 * math.sin(tau * 2 * v)
        l = math.sqrt(x * x + y * y + 1)
        return (.5 + .5 * x / l, .5 + .5 * y / l, .5 + .5 / l)
    image('nrm', bump)
    image('uvramp', lambda u, v: (u, v, 0.), 256)  # (reads a lookup's coordinates back)
    side = int((len(nodes) - 1) ** .5) + 1
    S = float(side)

    def shader(name, id, ins, out):
        return '      def Shader "%s" {\n        uniform token info:id = "%s"\n%s        %s\n      }\n' % (
            name, id, ''.join('        %s\n' % i for i in ins), out)

    lines = ['#usda 1.0\n(\n    upAxis = "Z"\n    metersPerUnit = 1\n)\ndef Xform "World" {',
             '  def Camera "cam" {\n    float focalLength = 50\n    float horizontalAperture = 25\n    float verticalAperture = 25\n'
             '    float2 clippingRange = (.1, 100000)\n'
             '    matrix4d xformOp:transform = ((1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,%g,1))\n'
             '    uniform token[] xformOpOrder = ["xformOp:transform"]\n  }' % (2 * S + .37),
             '  def DomeLight "dome" {\n    float inputs:intensity = %g\n  }' % (1 if SURFACE else .0001)]
    cards = []
    for k, n in enumerate(nodes):
        case = n.get('case')
        nd = defs[n['id']] if not case else []
        name, t = n['out']
        m = '/World/m%d' % k
        s = shader('uv', 'ND_texcoord_vector2', [], 'float2 outputs:out')
        s += shader('u', 'ND_extract_vector2', ['float2 inputs:in.connect = <%s/uv.outputs:out>' % m, 'int inputs:index = 0'], 'float outputs:out')
        s += shader('v', 'ND_extract_vector2', ['float2 inputs:in.connect = <%s/uv.outputs:out>' % m, 'int inputs:index = 1'], 'float outputs:out')
        s += shader('iu', 'ND_subtract_float', ['float inputs:in1 = 1', 'float inputs:in2.connect = <%s/u.outputs:out>' % m], 'float outputs:out')
        u, v, iu = ('float inputs:%%s.connect = <%s/%s.outputs:out>' % (m, x) for x in ('u', 'v', 'iu'))
        lanes = {'A': [u, v, iu, 'float inputs:%s = .8'], 'B': [v, 'float inputs:%s = .6', u, 'float inputs:%s = .5']}
        ins, driven, made = [], [], set()
        for el in nd:
            if el.tag != 'input' or el.get('type') not in W or el.get('defaultgeomprop') or len(driven) == 2 or n['category'] in NODRIVE:
                continue
            ty, sig = el.get('type'), 'AB'[len(driven)]
            src = '%s/%s%s' % (m, sig, ty)
            if ty == 'float':
                src = '%s/%s' % (m, 'u' if sig == 'A' else 'v')
            elif sig + ty not in made:
                made.add(sig + ty)
                s += shader(sig + ty, 'ND_combine%d_%s' % (W[ty], ty),
                            [l % ('in%d' % (i + 1)) for i, l in enumerate(lanes[sig][:W[ty]])], USD[ty] + ' outputs:out')
            ins.append('%s inputs:%s.connect = <%s.outputs:out>' % (USD[ty], el.get('name'), src))
            driven.append(el.get('name'))
        if case:
            f = dict(u=m + '/u.outputs:out', v=m + '/v.outputs:out', uv=m + '/uv.outputs:out', m=m,
                     img=os.path.join(out, 'tex.exr'), nrm=os.path.join(out, 'nrm.exr'),
                     uvramp=os.path.join(out, 'uvramp.exr'))
            for pn, pid, pins, pout in case.get('pre', []):
                s += shader(pn, pid, [l.format(**f) for l in pins], pout)
            ins = [l.format(**f) for l in case['ins']]
        s += shader('n', n['id'], ins, '%s outputs:%s' % (USD[t], name))
        src = '%s/n.outputs:%s' % (m, name)
        chain = {'color3': [], 'float': ['ND_convert_float_color3'], 'vector3': ['ND_convert_vector3_color3'],
                 'color4': ['ND_convert_color4_color3'], 'vector4': ['ND_convert_vector4_color4', 'ND_convert_color4_color3'],
                 'vector2': ['ND_convert_vector2_vector3', 'ND_convert_vector3_color3'],
                 'integer': ['ND_convert_integer_float', 'ND_convert_float_color3'],
                 'boolean': ['ND_convert_boolean_float', 'ND_convert_float_color3']}[t]
        prev = t
        for j, c in enumerate(chain):
            ct = [o.get('type') for o in defs[c] if o.tag == 'output'][0]
            s += shader('c%d' % j, c, ['%s inputs:in.connect = <%s>' % (USD[prev], src)], USD[ct] + ' outputs:out')
            src, prev = '%s/c%d.outputs:out' % (m, j), ct
        s += shader('sc', 'ND_multiply_color3FA', ['color3f inputs:in1.connect = <%s>' % src, 'float inputs:in2 = %g' % (.25 * (case.get('scale', 1) if case else SCALE.get(n['category'], 1)))], 'color3f outputs:out')
        s += shader('sh', 'ND_add_color3FA', ['color3f inputs:in1.connect = <%s/sc.outputs:out>' % m, 'float inputs:in2 = .25'], 'color3f outputs:out')
        if SURFACE:  # the value as a diffuse colour under a white sky: what a light's point doesn't have (tangents)
            s += shader('surf', 'ND_standard_surface_surfaceshader',
                        ['float inputs:base = 1', 'float inputs:specular = 0',
                         'color3f inputs:base_color.connect = <%s/sh.outputs:out>' % m], 'token outputs:out')
        else:
            s += shader('surf', 'ND_standard_surface_surfaceshader',
                        ['float inputs:base = 0', 'float inputs:specular = 0', 'float inputs:emission = 1',
                         'color3f inputs:emission_color.connect = <%s/sh.outputs:out>' % m], 'token outputs:out')
        i, j = k % side, k // side
        x, y = i - S / 2, j - S / 2
        lines.append('  def Material "m%d" {\n      token outputs:mtlx:surface.connect = <%s/surf.outputs:out>\n%s  }' % (k, m, s))
        lines.append('''  def Mesh "q%d" ( prepend apiSchemas = ["MaterialBindingAPI"] ) {
      rel material:binding = <%s>
      int[] faceVertexCounts = [4]
      int[] faceVertexIndices = [0, 1, 2, 3]
      point3f[] points = [(%g, %g, .37), (%g, %g, .37), (%g, %g, .37), (%g, %g, .37)]
      texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] ( interpolation = "vertex" )
      uniform token subdivisionScheme = "none"
  }''' % (k, m, x, y, x + 1, y, x + 1, y + 1, x, y + 1))
        cards.append(dict(id='case:' + case['label'] if case else n['id'] + ('' if n['out'] == n['outs'][0] else ':' + name),
                          category=n['category'], col=i, row=j, driven=driven))
    lines.append('}')
    open(os.path.join(out, 'values.usda'), 'w').write('\n'.join(lines) + '\n')
    json.dump(dict(side=side, cell=CELL, cards=cards), open(os.path.join(out, 'values.json'), 'w'))
    print('%d cards, %d x %d, render at %d' % (len(cards), side, side, side * CELL))


def compare(out):
    import numpy as np

    def rd(n):
        with open(n, 'rb') as f:
            assert f.readline().strip() == b'PF'
            w, h = map(int, f.readline().split()); f.readline()
            return np.frombuffer(f.read(), '<f4').reshape(h, w, 3).astype(float)  # (row 0 = bottom)
    k, p = rd(os.path.join(out, 'karma.pfm')), rd(os.path.join(out, 'punkray.pfm'))
    meta = json.load(open(os.path.join(out, 'values.json')))
    # Cards whose graph Punk Ray didn't take (it reports them): not supported, rather than different.
    import re
    refused = {}
    for l in open(os.path.join(out, 'punkray.log'), errors='replace'):
        m = re.search(r"_World_m(\d+): .*can't be used: (.*?); using", l)
        if m:
            refused[int(m.group(1))] = m.group(2)
    c, bad, res, untested, known = meta['cell'], [], [], [], []
    unsupported = []
    for index, card in enumerate(meta['cards']):
        y, x = card['row'] * c, card['col'] * c
        a, b = (v[y + 4:y + c - 4, x + 4:x + c - 4] for v in (p, k))
        # The value shown is 0.25 node + 0.25: differences in the node's own units. Emission can't be negative, so
        # values under -1 don't show, and a node's singular points (a division by 0 on one line of the card) aren't
        # the node: the card differs when more than a tenth of its pixels do.
        # (2 x 2 pixel means: the two renderers' pixel filters differ.)
        a, b = (v.reshape(v.shape[0] // 2, 2, v.shape[1] // 2, 2, 3).mean((1, 3)) for v in (a, b))
        # (Relative to the value where it is large.)
        size = 1 + np.abs(b - .25).max(2) * 4
        d = np.abs(a - b).max(2) * 4 / size
        # Where the value changes fast (an edge, a pole) the filters decide: allow the change to the neighbours.
        pad = np.pad(b, ((1, 1), (1, 1), (0, 0)), mode='edge')
        nb = np.stack([pad[i:i + b.shape[0], j:j + b.shape[1]] for i in range(3) for j in range(3)])
        steep = (nb.max(0) - nb.min(0)).max(2) * 4 / size
        # (That allowance hides an offset on a slope: the means have to agree as well.)
        valid = np.isfinite(a).all(2) & np.isfinite(b).all(2) & (b.min(2) > 0.005)
        if SURFACE:  # (a diffuse colour stops at 1 in Punk Ray, not in Karma)
            valid &= b.max(2) < .98
        tol = float(os.environ.get('TOL', '0.08' if SURFACE else '0.02'))
        share = float((d[valid] > tol + steep[valid]).mean()) if valid.any() else 0.
        off = float((np.abs((a - b)[valid].mean(0)) * 4 / (1 + np.abs(b[valid].mean(0) - .25) * 4)).max()) if valid.any() else 0.
        err = float(np.median(d[valid])) if valid.any() else float('nan')
        if card['id'].startswith(NOISY):  # only the mean says anything
            share, err = 0., 0.
        flat = float(np.ptp(b.reshape(-1, 3), axis=0).max()) < 1e-3
        card.update(err=err, share=share, offset=off, tested=float(valid.mean()), karma=[round(float(t), 4) for t in b.mean((0, 1))],
                    punkray=[round(float(t), 4) for t in a.mean((0, 1))], flat=flat)
        res.append(card)
        why = [w for k, w in KARMA_DIFFERS.items() if card['id'].startswith(k)]
        if index in refused:
            card['refused'] = refused[index]
            unsupported.append(card)
        elif valid.mean() < .25:
            untested.append(card)
        elif (share > .1 or off > tol or err > tol) and why:
            card['karma_differs'] = why[0]
            known.append(card)
        elif share > .1 or off > tol or err > tol:  # (the median: the allowance at steep changes can't hide a wrong pattern)
            bad.append(card)
    json.dump(res, open(os.path.join(out, 'values_result.json'), 'w'), indent=1)
    for card in sorted(bad, key=lambda c: -c['share'])[:int(os.environ.get('SHOW', '80'))]:
        print('%-44s differs on %3.0f%%, median %.3f, mean %.3f  karma %s  punkray %s  driven %s' % (
            card['id'], 100 * card['share'], card['err'], card['offset'], card['karma'], card['punkray'], ','.join(card['driven'])))
    for card in known:
        print('%-44s differs from Karma on purpose: %s' % (card['id'], card['karma_differs']))
    for card in unsupported:
        print('%-44s not supported%s: %s' % (card['id'], '' if SURFACE else ' as emission', card['refused']))
    unsupported = [c for c in unsupported if not any(k in c['refused'] for k in KNOWN_UNSUPPORTED)]
    print('not tested (Karma\'s value under -1 or not finite on most of the card): ' + ' '.join(c['id'] for c in untested))
    kinds = {}
    for card in res:
        kinds.setdefault(card['category'], []).append(card in bad)
    print('%d cards: %d match, %d differ, %d not tested; node kinds: %d all match, %d with a difference' % (
        len(res), sum('refused' not in c for c in res) - len(bad) - len(untested) - len(known), len(bad), len(untested), sum(not any(v) for v in kinds.values()), sum(any(v) for v in kinds.values())))
    print('PASS' if not bad and not unsupported else 'FAIL (%d differ, %d not supported that should be)' % (len(bad), len(unsupported)))
    sys.exit(bool(bad or unsupported))


if sys.argv[1] == 'make':
    make(sys.argv[2], sys.argv[3], sys.argv[4] if len(sys.argv) > 4 else '')
else:
    compare(sys.argv[2])
