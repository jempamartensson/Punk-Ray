# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V1: overlapping volumes through husk.
#
#   hython tests/volumes/houdini_overlap.py DIR [--mode cpu|cpu-wf|gpu] [--spp N]
#
# DIR holds make_pyro_scene.py's output (tests/pyro). Two volumes of half the
# density and half the fire in the same place must look like one of full
# strength: fire alone, and smoke with fire under a sun. Also: the primvar
# pbrt:insideDielectrics reaches the medium. Exit 0 on pass.
import argparse, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
ap.add_argument('--spp', type=int, default=1024)
a = ap.parse_args(); D = os.path.abspath(a.dir)
env = dict(os.environ, PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
base = open(f'{D}/pyro_scene.usda').read()
base = re.sub(r'over "materials"\n\{.*?\n\}\n', '', base, count=1, flags=re.S)
vol = re.search(r'    def Volume "smoke".*?\n    \}\n', base, re.S).group(0)
N = 240


def render(name, smoke, k, count):
    look = f'''over "materials"
{{
    over "pyro"
    {{
        over "pyro"
        {{
            int inputs:enablesmoke = {int(smoke)}
            int inputs:enablefire = 1
            int inputs:firecolormode = 1
            float inputs:fireintscale = {4 * k}
            float inputs:densityscale = {2 * k}
            color3f inputs:smokecolor = (0.5, 0.5, 0.5)
        }}
    }}
}}
'''
    vols = ''.join(vol.replace('"smoke"', f'"smoke{i}"').replace('/smoke/', f'/smoke{i}/')
                   .replace('        int karma', '        bool primvars:pbrt:insideDielectrics = 1\n        int karma', 1 if i else 0)
                   for i in range(count))
    s = base.replace(vol, vols).replace('def Xform "World"', look + '\ndef Xform "World"', 1)
    s = s.replace('rel camera =', f'int pbrt:pixelSamples = {a.spp}\n        int pbrt:maxDepth = 9\n'
                  f'        bool pbrt:denoise = 0\n        string pbrt:exportPath = "{D}/{name}.pbrt"\n        rel camera =', 1)
    open(f'{D}/{name}.usda', 'w').write(s)
    out = f'{D}/{name}.{a.mode}.exr'
    if os.path.exists(out): os.remove(out)
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1',
                        '-o', out, f'{D}/{name}.usda'], env=env, capture_output=True, text=True)
    log = r.stdout + r.stderr
    open(f'{D}/{name}.{a.mode}.log', 'w').write(log)
    if not os.path.exists(out): sys.exit(f'{name}: no picture\n{log[-600:]}')
    return oiio.ImageInput.open(out).read_image(oiio.FLOAT)[..., :3].astype(float).mean(2)


bad = 0
for what, smoke in (('fire', False), ('smoke_fire', True)):
    one, two = render(what + '_one', smoke, 1, 1), render(what + '_two', smoke, .5, 2)
    B = lambda i: i.reshape(8, N // 8, 8, N // 8).mean((1, 3))
    x, y = B(one), B(two); lit = x > .02 * x.max()
    mean = (two.mean() / one.mean() - 1) * 100; block = np.abs(y / x.clip(1e-9) - 1)[lit].max() * 100
    ok = one.mean() > 1e-3 and abs(mean) < .5 and block < 3
    bad += not ok
    print(f'{a.mode} {what:11} one {one.mean():.5f}  two {two.mean():.5f}  {mean:+.2f}%  worst block {block:.2f}%  {"ok" if ok else "WRONG"}', flush=True)
t = open(f'{D}/smoke_fire_two.pbrt', errors='ignore').read() if os.path.exists(f'{D}/smoke_fire_two.pbrt') else ''
n, m = t.count('"bool punkrayindielectric" true'), t.count('MakeNamedMedium')
print(f'inside dielectrics: {n} of {m} media {"ok" if (n, m) == (1, 2) else "WRONG"}'); bad += (n, m) != (1, 2)
sys.exit(bad > 0)
