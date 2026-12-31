# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V2: a volume's phase function through husk.
#
#   hython tests/volumes/houdini_phase.py DIR [--mode cpu|cpu-wf|gpu]
#
# DIR holds make_pyro_scene.py's output (tests/pyro). The primvars pbrt:phaseFunction,
# pbrt:particle... reach the medium, each kind renders without a complaint, also with
# settings left from another kind, and they change the picture. Exit 0 on pass.
import argparse, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir)
env = dict(os.environ, PUNKRAY_DEBUG='1',  # (husk hides warnings)
           PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
base = re.sub(r'over "materials"\n\{.*?\n\}\n', '', open(f'{D}/pyro_scene.usda').read(), count=1, flags=re.S)
base = base.replace('        rel material:binding = </materials/pyro>\n', '')
left = {'particle': '"bubble"', 'particleDiameter': 30, 'particleSpread': .2, 'particleIndex': 1.4, 'particleAbsorption': 0,
        'anisotropy': .6, 'anisotropy2': -.4, 'anisotropy2Weight': .3}
kinds = {'none': {}, 'hg': {'anisotropy': .6}, 'hg_left': left, 'doublehg': left, 'rayleigh': left, 'droplets': left, 'mie': left}
want = {'hg': '"float g" 0.6', 'doublehg': '"float g2" -0.4', 'mie': '"string particle" "bubble"'}
bad = 0; pics = {}
for name, extra in kinds.items():
    kind = name.split('_')[0]
    lines = ''.join(f'        {"string" if isinstance(v, str) else "float"} primvars:pbrt:{k} = {v}\n' for k, v in extra.items())
    if kind != 'none': lines += f'        token primvars:pbrt:phaseFunction = "{kind}"\n'
    s = base.replace('        int karma', lines + '        int karma', 1).replace('rel camera =', f'''int pbrt:pixelSamples = 64
        int pbrt:maxDepth = 4
        bool pbrt:denoise = 0
        string pbrt:exportPath = "{D}/phase_{name}.pbrt"
        rel camera =''', 1)
    f = f'{D}/phase_{name}'; open(f + '.usda', 'w').write(s)
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'],
                       env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    problems = [l for l in log.split('\n') if re.search(r'hdPunkRay problem: |warning.?\S*:|error.?\S*:', l, re.I)]
    if not os.path.exists(f + '.exr'): print(name, 'no picture', log[-300:]); bad += 1; continue
    pics[name] = oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[..., :3].astype(float)
    text = open(f + '.pbrt', errors='ignore').read()
    ok = not problems and want.get(kind, '') in text and (kind == 'none' or f'"string phase" "{kind}"' in text)
    bad += not ok; print(f'{a.mode} {name:9} mean {pics[name].mean():.5f}  {"ok" if ok else "WRONG"}', *problems[:2], flush=True)
if len(pics) == len(kinds):
    m = {k: v.mean() for k, v in pics.items()}
    same = abs(m['hg'] / m['hg_left'] - 1) < .002; differ = min(abs(m[k] / m['none'] - 1) for k in ('hg', 'doublehg', 'droplets', 'mie')) > .01
    bad += not same or not differ; print('left-over settings change nothing' if same else 'WRONG: left-over settings change hg', '; the kinds differ' if differ else '; WRONG: kinds look alike')
sys.exit(bad > 0)
