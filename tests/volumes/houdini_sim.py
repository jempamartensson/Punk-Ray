# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# CLOSUREPLAN V7: simulation fields that need no settings, and the Houdini tool that makes them.
#
#   hython tests/volumes/houdini_sim.py DIR [--mode cpu|cpu-wf|gpu]
#
# Particles and pyro volumes -> Punk Ray Simulation Fields -> VDB on disk -> SOP Import -> husk. Each kind by its name alone
# must give the picture of the same field as "density" with the settings written out. Exit 0 on pass.
import argparse, os, re, subprocess, sys
import numpy as np
import OpenImageIO as oiio

ap = argparse.ArgumentParser()
ap.add_argument('dir'); ap.add_argument('--mode', default='cpu', choices=['cpu', 'cpu-wf', 'gpu'])
a = ap.parse_args(); D = os.path.abspath(a.dir); os.makedirs(D, exist_ok=True)
env = dict(os.environ, PUNKRAY_DEBUG='1', PUNKRAY_DEVICE='gpu' if a.mode == 'gpu' else 'cpu',
           PUNKRAY_INTEGRATOR_MODE='wavefront' if a.mode == 'cpu-wf' else 'volpath')
P = [(x, y, z) for z in (-1.5, .5) for y in (-3, 3) for x in (-3, 3)]
FILE = 'named.vdb'
field = lambda name, grid: f'''    def OpenVDBAsset "{name}" {{
        asset filePath = @{D + '/' + FILE}@
        token fieldName = "{grid}"
    }}
'''
scene = '''#usda 1.0
( upAxis = "Z"
  metersPerUnit = 1 )
def Scope "Render" {
    def RenderSettings "Settings" {
        rel camera = </cam>
        int2 resolution = (128, 128)
        int pbrt:pixelSamples = 64
        int pbrt:maxDepth = 40
        bool pbrt:denoise = 0
        string pbrt:exportPath = "%(f)s.pbrt"
    }
}
def Camera "cam" {
    float focalLength = 100
    float horizontalAperture = 10
    float verticalAperture = 10
    float2 clippingRange = (0.01, 1000)
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
def Mesh "wall" {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-9, -9, -2), (9, -9, -2), (9, 9, -2), (-9, 9, -2)]
    uniform token subdivisionScheme = "none"
    color3f[] primvars:displayColor = [(0.5, 0.5, 0.5)]
}
def DomeLight "sky" {
    float inputs:intensity = 1
}
%(volume)s'''

# 1. The tool: particles in a slab, a box of pyro.
import hou
hou.hda.installFile(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'houdini', 'otls', 'punkray_sim_fields.hda'))
bad = 0
def check(text, ok):
    global bad
    bad += not ok; print('ok   ' if ok else 'WRONG', text, flush=True)
g = hou.node('/obj').createNode('geo', 'g')
def node(kind, *inputs, **parms):
    n = g.createNode(kind)
    for i, x in enumerate(inputs): n.setInput(i, x)
    for k, v in parms.items(): n.parm(k).set(v)
    return n
points = node('attribwrangle', node('scatter', node('box'), npts=8000), snippet='f@pscale = .05; f@bubble = .8; f@foam = .3; f@spray = .6;')
gas = node('merge', node('volume', name='density', initialval1=1.), node('volume', name='temperature', initialval1=.75))
tool = node('punkray::sim_fields', points, gas, sootamount=1e-6, heatscale=2000., bubbleamount=.001, foamamount=.01, sprayamount=.0002)
made = tool.geometry(); got = {}
for p in made.prims():
    h = p.voxelSize(); got[p.attribValue('name')] = sum(p.voxelRange(p.activeVoxelBoundingBox())) * h[0] * h[1] * h[2]
for kind, share in (('bubble', .8 * .001), ('foam', .3 * .01), ('spray', .6 * .0002)):
    want = 8000 * .05 ** 3 * share; check(f'{kind}: {got[kind + "_fraction"]:.5g} of space, the particles hold {want:.5g}', abs(got[kind + '_fraction'] / want - 1) < .005)
check('soot and kelvin', abs(got['soot_fraction'] / 1e-6 - 1) < .01 and abs(got['temperature'] / 1500 - 1) < .01)
# Velocities: the particles' v, the simulation's vel; none without them, or switched off.
check('no velocities without a v', 'vel' not in [p.attribValue('name') for p in made.prims()])
fast = node('punkray::sim_fields', node('attribwrangle', points, snippet='v@v = set(3, -12, 10 * @P.x);'), node('merge', gas, *[node('volume', name='vel.' + i, initialval1=2.) for i in 'xyz']))
at = node('attribwrangle', node('add'), fast, snippet='''for (int i = 0; i < nprimitives(1); i++) if (prim(1, "name", i) == "vel") append(v[]@moves, volumesamplev(1, i, {.3, .5, .1}));'''); at.parm('class').set('detail')
moves = np.array(at.geometry().attribValue('moves')).reshape(-1, 3); names = [p.attribValue('name') for p in fast.geometry().prims()]
check(f'the particles\' velocities: {moves.round(2).tolist()}', moves.shape == (3, 3) and abs(moves - [3, -12, 3]).max() < .3)
check('the velocities of the pyro simulation', {'vel.x', 'vel.y', 'vel.z'} <= set(names))
fast.parm('velocities').set(0); check('switched off', not any(p.attribValue('name').startswith('vel') for p in fast.geometry().prims()))
# A radius in metres, and the same fields under a plain name.
radius = node('attribwrangle', node('blast', tool, group='@name=bubble_fraction', negate=1), snippet='s@name = "bubble_radius"; s@path = s@usdvolumepath + "/bubble_radius";'); radius.parm('class').set('primitive')
sized = node('volumewrangle', radius, snippet='f@bubble_radius = .0003;')
node('merge', tool, sized).geometry().saveToFile(D + '/named.vdb')

# 2. Through SOP Import: a volume for each kind.
disk = node('file', file=D + '/named.vdb')
imp = hou.node('/stage').createNode('sopimport'); imp.parm('soppath').set(tool.path()); stage = imp.stage()
vols = {str(p.GetPath()): sorted(r.GetName()[6:] for r in p.GetRelationships() if r.GetName().startswith('field:')) for p in stage.Traverse() if p.GetTypeName() == 'Volume'}
check(f'SOP Import: {vols}', vols == {'/sim/bubble': ['bubble_fraction'], '/sim/foam': ['foam_fraction'], '/sim/spray': ['spray_fraction'], '/sim/soot': ['soot_fraction', 'temperature']})
imp.parm('soppath').set(disk.path()); print('from a .vdb on disk:', disk_vols := {str(p.GetPath()): sorted(r.GetName()[6:] for r in p.GetRelationships() if r.GetName().startswith('field:')) for p in imp.stage().Traverse() if p.GetTypeName() == 'Volume'}); check('the same, and the radius', disk_vols == {**vols, '/sim/bubble': ['bubble_fraction', 'bubble_radius']})

# 3. husk: by name alone against the settings written out.
def render(name, fields, more={}):
    lines = ''.join(f'    {"string" if isinstance(v, str) else "float"} primvars:pbrt:{k} = {chr(34) + v + chr(34) if isinstance(v, str) else v} ( interpolation = "constant" )\n' for k, v in more.items())
    volume = 'def Volume "v" {\n' + ''.join(f'    rel field:{n} = </v/{n}>\n' for n in fields) + lines + ''.join(field(n, grid) for n, grid in fields.items()) + '}\n'
    f = f'{D}/sim_{name}'; open(f + '.usda', 'w').write(scene % dict(f=f, volume=volume))
    if os.path.exists(f + '.exr'): os.remove(f + '.exr')
    r = subprocess.run(['husk', '-R', 'HdPunkRayRendererPlugin', '-s', '/Render/Settings', '-f', '1', '-o', f + '.exr', f + '.usda'], env=env, capture_output=True, text=True); log = r.stdout + r.stderr
    said = [l[:160] for l in log.split('\n') if re.search('hdpbrt failed|rror:|several simulation', l)]
    if said: print('   ', name, *said[:2])
    return oiio.ImageInput.open(f + '.exr').read_image(oiio.FLOAT)[40:88, 40:88, :3].astype(float).mean((0, 1)), ' '.join(said)
one = lambda n: {n: n}
pairs = {'bubble': (one('bubble_fraction'), {'particleAmount': 'volumefraction', 'particle': 'bubble', 'particleDiameter': 1000}),
         'spray': (one('spray_fraction'), {'particleAmount': 'volumefraction', 'particle': 'water', 'particleDiameter': 200}),
         'foam': (one('foam_fraction'), {'particleAmount': 'foam', 'particleDiameter': 1000}),
         'soot': ({**one('soot_fraction'), **one('temperature')}, {'particleAmount': 'soot'}),
         'sized': ({**one('bubble_fraction'), **one('bubble_radius')}, {'particleAmount': 'volumefraction', 'particle': 'bubble', 'particleDiameter': 1000, 'particleSizeField': 'bubble_radius'})}
jobs = {}
for k, (fields, settings) in pairs.items():
    jobs[k] = (fields, {}); jobs[k + '_hand'] = ({('density' if n.endswith('fraction') else n): n for n in fields}, settings)
jobs |= {'own': (one('bubble_fraction'), {'particleDiameter': 300}), 'off': (one('bubble_fraction'), {'particleAmount': 'none'}), 'plain': ({'density': 'bubble_fraction'}, {}),
         'two': ({**one('bubble_fraction'), **one('spray_fraction')}, {}), 'empty': (one('foam_fraction'), {'particleAmountScale': 0.})}
from concurrent.futures import ThreadPoolExecutor
with ThreadPoolExecutor(1 if a.mode == 'gpu' else 4) as pool: done = dict(zip(jobs, pool.map(lambda k: render(k, *jobs[k]), jobs)))
pic = {k: v[0] for k, v in done.items()}; empty = pic['empty']
far = lambda x, y: abs(x / y - 1).max()
for k in pairs:
    check(f'{k}: {pic[k].round(4)} by its name, {pic[k + "_hand"].round(4)} by hand; {100 * far(pic[k], empty):.0f}% from nothing there', far(pic[k], pic[k + '_hand']) < 1e-4 and far(pic[k], empty) > .02)
check('the radius field counts', far(pic['sized'], pic['bubble']) > .01)
check(f'a setting of its own holds: {pic["own"].round(4)}', far(pic['own'], pic['bubble']) > .01)
check('"none": plain smoke', far(pic['off'], pic['plain']) < 1e-4 and far(pic['off'], pic['bubble']) > .01)
check('two kinds in one volume: a warning', 'several simulation' in done['two'][1])
sys.exit(bad > 0)
