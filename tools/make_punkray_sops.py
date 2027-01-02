# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Makes houdini/otls/punkray_sim_fields.hda (CLOSUREPLAN V7):  hython tools/make_punkray_sops.py

Punk Ray Simulation Fields: whitewater particles and pyro volumes in, the VDBs of the
field contract out (docs/manual/volumes.md), each kind with its own USD volume path.
The particles' total is kept: Volume Rasterize Attributes gives "density" the integral
sum(density * pscale^3) whatever the voxels (tests/volumes/houdini_sim.py checks it)."""
import os
import re
import hou

out = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'houdini', 'otls', 'punkray_sim_fields.hda')
geo = hou.node('/obj').createNode('geo', 'make')
net = geo.createNode('subnet', 'sim_fields')
for c in net.children(): c.destroy()
water, pyro = net.indirectInputs()[:2]

def make(kind, name, *inputs, **parms):
    n = net.createNode(kind, name)
    for i, x in enumerate(inputs):
        if x is not None: n.setInput(i, x)
    for k, v in parms.items():
        if isinstance(v, str) and v.startswith('='): n.parm(k).setExpression(v[1:], hou.exprLanguage.Hscript)
        else: n.parm(k).set(v)
    return n

NAMES = '''s@usdvolumepath = chs("../usdpath") + "/" + kind;
s@path = s@usdvolumepath + "/" + s@name;'''
nothing = make('add', 'nothing')  # (so that an input may be left empty)
points = make('merge', 'whitewater', nothing, water)
ends = []
for kind in ('bubble', 'foam', 'spray'):
    share = make('attribwrangle', kind + '_share', points)
    share.parm('snippet').set(f'''// A packed simulation has one particle per pscale^3.
float share = (hasattrib(0, "point", "{kind}") ? f@{kind} : 0) * chf("../{kind}amount");
if (!chi("../{kind}on") || share <= 0 || f@pscale <= 0) removepoint(0, @ptnum);
f@density = share;
v@v = v@v * chi("../velocities");  // (units per second; 0 without a v)''')
    vdb = make('volumerasterizeattributes', kind + '_vdb', share, attributes='density v', voxelsize='=ch("../voxelsize")')
    name = make('attribwrangle', kind + '_name', vdb, points, **{'class': 'primitive'})
    name.parm('snippet').set(f'if (s@name == "v" && (!chi("../velocities") || !haspointattrib(1, "v"))) {{ removeprim(0, @primnum, 1); return; }}\nstring kind = "{kind}";\ns@name = s@name == "v" ? "vel" : "{kind}_fraction";\n{NAMES}')
    most = make('volumewrangle', kind + '_most', name)
    most.parm('snippet').set(f'f@{kind}_fraction = clamp(f@{kind}_fraction, 0, 1);')
    ends.append(most)
volumes = make('merge', 'pyro', nothing, pyro)
vdbs = make('convertvdb', 'pyro_vdb', volumes, conversion='vdb')
keep = make('attribwrangle', 'pyro_name', vdbs, **{'class': 'primitive'})
keep.parm('snippet').set(f'''string soot = chs("../sootfield"), heat = chs("../heatfield");
int moves = chi("../velocities") && (s@name == "vel" || match("vel.?", s@name));
if (!chi("../sooton") || (s@name != soot && s@name != heat && !moves)) {{ removeprim(0, @primnum, 1); return; }}
if (!moves) s@name = s@name == soot ? "soot_fraction" : "temperature";
s@usdvolumepath = chs("../usdpath") + "/soot";
s@path = s@usdvolumepath + "/" + s@name;''')
units = make('volumewrangle', 'pyro_units', keep)
units.parm('snippet').set('''f@soot_fraction = clamp(f@soot_fraction * chf("../sootamount"), 0, 1);
f@temperature = f@temperature * chf("../heatscale") + chf("../heatoffset");''')
ends.append(units)
allof = make('merge', 'fields', *ends)
done = make('output', 'output0', allof)
net.layoutChildren()

group = hou.ParmTemplateGroup()
F, T, S = hou.FloatParmTemplate, hou.ToggleParmTemplate, hou.StringParmTemplate
def folder(name, label, *parms): group.append(hou.FolderParmTemplate(name, label, parms, folder_type=hou.folderType.Simple))
def number(name, label, value, top, text, unless=None, low=0):
    p = F(name, label, 1, (value,), low, top, help=text)
    if unless: p.setConditional(hou.parmCondType.DisableWhen, '{ %s == 0 }' % unless)
    return p
group.append(S('usdpath', 'USD Path', 1, ('/sim',), help='Each kind becomes a volume under this path: /sim/bubble, /sim/foam, /sim/spray, /sim/soot.'))
group.append(T('velocities', 'Velocities', True, help="vel, for motion blur: from the particles' v and the simulation's vel, in units per second."))
folder('ww', 'Whitewater',
       number('voxelsize', 'Voxel Size', .05, 1, 'About the whitewater scale of the solver, or half of it. The amounts do not depend on it.', low=.001),
       T('bubbleon', 'Bubbles', True, help='bubble_fraction: air in water. Put it inside the water surface.'),
       number('bubbleamount', 'Air Where Packed', .1, 1, 'The share of space that is air where the bubble particles are packed (one per pscale cubed).', 'bubbleon'),
       T('foamon', 'Foam', True, help='foam_fraction: a pile of foam.'),
       number('foamamount', 'Foam Where Packed', 1, 1, 'The share of space that is foam where the foam particles are packed.', 'foamon'),
       T('sprayon', 'Spray', True, help='spray_fraction: drops of water in air.'),
       number('sprayamount', 'Water Where Packed', .001, .01, 'The share of space that is water where the spray particles are packed.', 'sprayon'))
folder('py', 'Pyro',
       T('sooton', 'Fire and Soot', True, help='soot_fraction and temperature: fire with its real colour and brightness.'),
       S('sootfield', 'Soot Field', 1, ('density',)),
       number('sootamount', 'Soot at Density 1', 1e-6, 1e-5, 'The share of space that is soot where the field is 1. A candle flame has about 0.000001.', 'sooton'),
       S('heatfield', 'Temperature Field', 1, ('temperature',)),
       number('heatscale', 'Kelvin per Unit', 1800, 3000, 'The field times this is kelvin: for a field of 0 to 1, the heat of the hottest part.', 'sooton'),
       number('heatoffset', 'Kelvin at 0', 0, 300, 'Added after the scale.', 'sooton'))
net.setParmTemplateGroup(group)
if os.path.exists(out): os.remove(out)
asset = net.createDigitalAsset('punkray::sim_fields', out, 'Punk Ray Simulation Fields', min_num_inputs=0, max_num_inputs=2)
d = asset.type().definition()
d.setParmTemplateGroup(group)
d.setIcon('SOP_volumerasterizeattributes')
d.addSection('Help', '= Punk Ray Simulation Fields =\n\n"""Makes the fields that Punk Ray renders as bubbles, foam, spray and fire."""\n\n'
             'Input 1: the particles of a Whitewater Solver. Input 2: the volumes of a pyro simulation.\n\n'
             'Write the result to disk (File Cache, VDB) and bring it into Solaris with a SOP Import. No other settings are needed.')
d.setExtraInfo(''); labels = d.sections()['DialogScript'].contents()
for i, t in ((1, 'Whitewater Particles'), (2, 'Pyro Volumes')):

    labels = re.sub(r'inputlabel\s+%d\s+"[^"]*"' % i, f'inputlabel {i} "{t}"', labels)
d.addSection('DialogScript', labels)
print('wrote', out, os.path.getsize(out), 'bytes')
