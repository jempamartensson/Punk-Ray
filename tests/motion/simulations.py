# Copyright 2027 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Real simulations with motion blur: a hot plume (Pyro solver) and a water jet with its spray, foam and bubbles (FLIP and
Whitewater solvers), simulated here, taken through the Punk Ray simulation fields tool and rendered by husk.

  hython tests/motion/simulations.py DIR [--mode cpu|cpu-wf|gpu] [--keep] [--only REGEX]

Jet and limit: with the velocities lost at the edges (2027-01-02) 39-86% of the blur was off, now 9-17%.

The still pictures have no velocities: Houdini moves the gas (VDB Advect) and the particles (P + v t) to each moment.
--keep uses the files that an earlier run left in DIR. Exit 0 on pass."""
import argparse, os, re, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import numpy as np
import OpenImageIO as oiio
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu']); ap.add_argument('--keep', action='store_true'); ap.add_argument('--only', default=''); ap.add_argument('--raw', action='store_true', help='every drop with its own velocity'); ap.add_argument('--gas', type=float, default=.0104, help='half the shutter of the plume, seconds'); ap.add_argument('--jet', type=float, default=.04, help='of the jet')
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True); N = 16; R = a.gas
env = dict(os.environ, PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu', PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
# name: (the tool's volume, fields, which files, shutter in seconds (+-), (sun, sky))
CASES = {'smoke': ('soot', ['soot_fraction'], 'plume', R, (3, .3)), 'fire': ('soot', ['soot_fraction', 'temperature'], 'plume', R, (0, 0)),
         'spray': ('spray', ['spray_fraction'], 'jet', a.jet, (0, 1)), 'foam': ('foam', ['foam_fraction'], 'jet', a.jet, (0, 1)), 'bubbles': ('bubble', ['bubble_fraction'], 'jet', a.jet, (0, 1))}
reach = {'plume': R, 'jet': a.jet}; at = lambda k, r: (-1 + 2 * (k + .5) / N) * r if k < N else 0.  # N moments, and the frame itself
if not a.keep:
    import hou
    hou.hda.installFile(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'houdini', 'otls', 'punkray_sim_fields.hda'))
    g = hou.node('/obj').createNode('geo', 'g')
    def node(kind, *inputs, **parms):
        n = g.createNode(kind)
        for i, x in enumerate(inputs):
            if x is not None: n.setInput(i, *(x if isinstance(x, tuple) else (x,)))
        for k, v in parms.items():
            if not isinstance(v, tuple): n.parm(k).deleteAllKeyframes()  # (an expression would win over the value)
            (n.parmTuple(k) if isinstance(v, tuple) else n.parm(k)).set(v)
        return n
    def lock(n): n.geometry(); s = node('stash', n); s.parm('stashinput').pressButton(); return s  # (the simulated frame, kept)
    t = time.time()
    ball = node('sphere', scale=.3, t=(0, -.8, 0)); ball.parm('type').set('poly')
    hot = node('attribwrangle', node('pyrosource', ball, mode=1, particlesep=.05), snippet='f@density = 1; f@temperature = 1.5; f@pscale = .1;')
    gas = node('pyrosolver', node('volumerasterizeattributes', hot, attributes='density temperature', voxelsize=.05), divsize=.04)
    box = node('flipcontainer', particlesep=.05, sizex=2., sizey=2., sizez=2.); edge = g.createNode('flipboundary')
    for k, x in enumerate(((box, 0), (box, 1), (box, 2), (node('box', size=(.4, .5, .5), t=(-.7, 0, 0)), 0))): edge.setInput(k, *x)
    edge.parm('velocityx').set(5); edge.parm('velocityy').set(2)
    flip = node('flipsolver', (edge, 0), (edge, 1), (edge, 2))
    emit = node('whitewatersource', (flip, 0), (flip, 1), (flip, 2), speedrangemin=.5, speedrangemax=2., curvaturerangemin=1., curvaturerangemax=5., accelerationrangemin=2., accelerationrangemax=20., vorticityrangemin=2., vorticityrangemax=15., limitbydepth=0)
    water = node('whitewatersolver', (emit, 0), (emit, 1), (emit, 2))
    hou.setFrame(20); plume = lock(node('convertvdb', gas, conversion='vdb')); hou.setFrame(18); drops = lock(water)
    # (Neighbouring drops with different speeds cross, and share voxels that hold one velocity. That is the grid's limit,
    # not the blur's: --raw shows it. Otherwise neighbours move alike.)
    if not a.raw: drops = lock(node('attribwrangle', drops, drops, snippet='v@v = pcfilter(pcopen(1, "P", @P, .4, 200), "v");'))
    speed = max(abs(v) for v in drops.geometry().pointFloatAttribValues('v'))
    print(f'simulated in {time.time() - t:.0f} s:', [(p.attribValue('name'), p.activeVoxelCount()) for p in plume.geometry().prims()], f'{len(drops.geometry().points())} particles, up to {speed:.1f} units a second', flush=True)
    # (Details larger than a voxel: each still is gridded anew, which softens smaller ones.)
    settings = dict(voxelsize=.02, sootamount=2e-6, heatscale=1000., sprayamount=.02, foamamount=.05, bubbleamount=.05)
    empty = node('add'); vel = node('blast', plume, group='@name=vel*', negate=1); rest = node('vdbsmooth', node('blast', plume, group='@name=vel*'), operation='gauss', radius=2, iterations=2)
    flow = node('vdbvectormerge', vel) if len(vel.geometry().prims()) == 3 else vel
    def save(tool, file):
        for kind in {c[0] for c in CASES.values() if c[2] == file.split('_')[0]}:
            n = node('blast', tool, group=f'@usdvolumepath=/sim/{kind}', negate=1); geo = n.geometry(); names = [p.attribValue('name') for p in geo.prims()]
            geo.saveToFile(f'{D}/{file}_{kind}.vdb')
            if '_still' not in file: print('   ', file, kind, names, flush=True)
    plume = node('merge', rest, vel); save(node('punkray::sim_fields', empty, plume, **settings), 'plume'); save(node('punkray::sim_fields', drops, **settings), 'jet')
    for k in range(N + 1):
        moved = node('vdbadvectsdf', rest, flow, timestep=at(k, reach['plume']), substeps=4, advection='bfecc', limiter='clamp') if k < N else rest
        save(node('punkray::sim_fields', empty, moved, velocities=0, **settings), f'plume_still{k}')
        save(node('punkray::sim_fields', node('attribwrangle', drops, snippet=f'@P += v@v * {at(k, reach["jet"]):.9g};'), velocities=0, **settings), f'jet_still{k}')
# Every picture has the same noise, pixel by pixel: each still is taken some pixels (more than a block) to the side.
aside = lambda k: (k % 4 * 5 - 8, k // 4 * 5 - 10)
def cut(i, x, y): return i[12 + y:108 + y, 12 - x:108 - x]
def scene(name, still):
    kind, fields, file, r, sky = CASES[name]; fps = 10; spp = {'fire': 4096, 'smoke': 2048}.get(name, 512)
    asset = lambda n: (f'asset filePath.timeSamples = {{ ' + ', '.join(f'{k + 1}: @{D}/{file}_still{k}_{kind}.vdb@' for k in range(N + 1)) + ' }' if still else f'asset filePath = @{D}/{file}_{kind}.vdb@')
    places = ', '.join('%d: (%.6g, %.6g, 10)' % (k + 1, *(x / 32 for x in aside(k))) for k in range(N + 1)) if still else '1: (0, 0, 10)'
    # (The jet as plain dark smoke: lit drops are too noisy to judge, and they move by the same lookup.)
    called = lambda n: 'density' if file == 'jet' and n in fields else n.replace('.', '_')
    names = fields + ([] if still else VEL[file, kind])
    s = f'''#usda 1.0
( timeCodesPerSecond = {fps} )
def RenderSettings "rs" {{
    rel camera = </cam>
    int2 resolution = (120, 120)
    int pbrt:pixelSamples = {spp // N if still else spp}
    int pbrt:maxDepth = 30
    float pbrt:volumeDensity = {1 if file == 'plume' else 300}
    float pbrt:volumeAlbedo = 0
    bool pbrt:denoise = 0
}}
def Camera "cam" {{
    token projection = "orthographic"
    float horizontalAperture = 37.5
    float verticalAperture = 37.5
    float2 clippingRange = (.01, 100)
    double shutter:open = {0 if still else -r * fps}
    double shutter:close = {0 if still else r * fps}
    double3 xformOp:translate.timeSamples = {{ {places} }}
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
def DistantLight "sun" {{
    float inputs:intensity = {sky[0]}
    float inputs:angle = 60
    double xformOp:rotateX = -60
    uniform token[] xformOpOrder = ["xformOp:rotateX"]
}}
def DomeLight "sky" {{
    float inputs:intensity = {sky[1]}
}}
def Volume "v" {{
''' + ''.join(f'    rel field:{called(n)} = </v/{called(n)}>\n' for n in names) + ''.join(f'    def OpenVDBAsset "{called(n)}" {{\n        {asset(n)}\n        token fieldName = "{n}"\n    }}\n' for n in names) + '}\n'
    f = f'{D}/{name}{"_still" if still else ""}'; open(f + '.usda', 'w').write(s); return f
def husk(name, still):
    f = scene(name, still); n = N + 1 if still else 1; out = f'{f}_{a.mode}'
    for k in range(1, n + 1):
        if os.path.exists(f'{out}.{k}.exr'): os.remove(f'{out}.{k}.exr')
    r = subprocess.run(['husk', '--renderer', 'HdPunkRayRendererPlugin', '-s', '/rs', '-f', '1', '-n', str(n), '--headlight', 'none', '-o', out + '.$F.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    open(out + '.log', 'w').write(log)
    for l in sorted({l[:190] for l in log.splitlines() if re.search('hdpbrt failed|rror:|warning', l)})[:4]: print('   ', name, l)
    return [cut(oiio.ImageBuf(f'{out}.{k + 1}.exr').get_pixels(oiio.FLOAT)[..., :3].mean(2).astype(float), *(aside(k) if still else (0, 0))) for k in range(n)]
import hou
VEL = {(c[2], c[0]): [] for c in CASES.values()}
for file, kind in VEL:
    q = hou.Geometry(); q.loadFromFile(f'{D}/{file}_{kind}.vdb'); VEL[file, kind] = [p.attribValue('name') for p in q.prims() if p.attribValue('name').startswith('vel')]
B = lambda i: i.reshape(24, 4, 24, 4).mean((1, 3)); rms = lambda x: np.sqrt((x ** 2).mean()); bad = 0
names = [c for c in CASES if re.search(a.only, c)]; jobs = [(c, s) for c in names for s in (False, True)]
with ThreadPoolExecutor(1 if a.mode == 'gpu' else 4) as ex: got = dict(zip(jobs, ex.map(lambda j: husk(*j), jobs)))
for c in names:
    (blur,), steps = got[c, False], got[c, True]; frame = steps[N]; steps = steps[:N]; want = B(np.mean(steps, 0))
    off, motion, half = rms(B(blur) - want), rms(B(frame) - want), rms(B(np.mean([x for k, x in enumerate(steps) if k % 4 in (0, 3)], 0)) - B(np.mean([x for k, x in enumerate(steps) if k % 4 in (1, 2)], 0))) / 2
    light = blur.mean() / want.mean() - 1; wrong = off > max(.25 * motion, 2 * half) or abs(light) > .01 or motion < 3 * half; bad += wrong
    print(f'{"WRONG" if wrong else "ok   "} {c}: {100 * off / motion:.0f}% of the blur is off, {100 * light:+.2f}% light ({100 * off / want.mean():.2f}% of the light; without blur {100 * motion / want.mean():.1f}%; noise {100 * half / want.mean():.2f}%)', flush=True)
print('PASS' if not bad else f'{bad} WRONG'); sys.exit(bool(bad))
