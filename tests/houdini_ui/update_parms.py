"""The "Update Punk Ray Parameters" shelf tool (houdini/scripts/python/punkray_houdini.py).

    rez env houdini-22 hdpbrt -- hython tests/houdini_ui/update_parms.py

Makes nodes as earlier versions left them and updates them with this checkout's script: new
parameters arrive; values, expressions, locks and the USD the nodes write stay.
"""
import os
import sys

import hou

repo = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
sys.path.insert(0, os.path.join(repo, 'houdini', 'scripts', 'python'))
import punkray_houdini as pr

enc = hou.text.encodeParm
stage = hou.node('/stage')
fails = 0
NEW = ('pbrt:adaptiveSampling', 'pbrt:adaptiveMinSamples')


def check(name, ok):
    global fails
    fails += not ok
    print('PASS ' if ok else 'FAIL ', name, flush=True)


def tabs(node):
    return [t.label() for t in node.parmTemplateGroup().entries()
            if isinstance(t, hou.FolderParmTemplate)]


def older(node, label='Punk Ray', drop=NEW, change=None):
    """The node's tab as an earlier version made it."""
    g = node.parmTemplateGroup()
    tab = g.findFolder('Punk Ray')
    f = hou.FolderParmTemplate(tab.name(), label, folder_type=hou.folderType.Tabs)
    for t in tab.parmTemplates():
        if hou.text.decodeParm(t.name()).replace('_control', '') not in drop:
            f.addParmTemplate(change(t) if change else t)
    g.replace(tab.name(), f)
    node.setParmTemplateGroup(g)


def usd(node):
    return node.activeLayer().ExportToString()


def edit(node):
    for name, value in (('pbrt:pixelSamples', 77), ('pbrt:exportPath', '$HIP/a.pbrt')):
        node.parm(enc(name + '_control')).set('set')
        node.parm(enc(name)).set(value)
    node.parm(enc('pbrt:maxDepth_control')).set('set')
    node.parm(enc('pbrt:maxDepth')).setExpression('$F+3')
    node.parm(enc('pbrt:threads')).lock(True)


def kept(node):
    p = lambda n: node.parm(enc(n))
    return (p('pbrt:pixelSamples').eval() == 77 and p('pbrt:pixelSamples_control').eval() == 'set' and
            p('pbrt:exportPath').unexpandedString() == '$HIP/a.pbrt' and
            p('pbrt:maxDepth').expression() == '$F+3' and p('pbrt:threads').isLocked())


def has(node, names=NEW):
    return all(node.parm(enc(n)) and node.parm(enc(n + '_control')) for n in names)


# A new node has nothing to update.
for kind in ('rendersettings', 'light', 'camera', 'domelight', 'rendergeometrysettings'):
    n = stage.createNode(kind)
    check('new %s: up to date' % kind, n.parmTemplateGroup().findFolder('Punk Ray') is not None
          and pr.update_lop_parms([n]) == [])
    n.destroy()

# A node from before the new settings, from before the rename, and one split in two tabs.
for label in ('Punk Ray', 'pbrt'):
    n = stage.createNode('rendersettings')
    order = tabs(n)
    older(n, label)
    edit(n)
    before, missing = usd(n), not any(n.parm(enc(x)) for x in NEW)
    r = pr.update_lop_parms([n])
    check('tab "%s": the new parameters arrive' % label, missing and has(n) and len(r) == 1 and
          r[0][2] is None and sorted(r[0][1]) == sorted(enc(x + c) for x in NEW for c in ('', '_control')))
    check('... one Punk Ray tab, where it was', tabs(n) == order)
    check('... values, expression, lock stay', kept(n))
    check('... the USD it writes stays', usd(n) == before and 'pbrt:pixelSamples' in before)
    n.parm(enc(NEW[0] + '_control')).set('set')
    n.parm(enc(NEW[0])).set(1)
    check('... a new parameter works', 'bool pbrt:adaptiveSampling = 1' in usd(n))
    check('... a second update changes nothing', pr.update_lop_parms([n]) == [])
    n.destroy()

n = stage.createNode('rendersettings')
g = n.parmTemplateGroup()
tab = g.findFolder('Punk Ray')
half = tab.parmTemplates()
a = hou.FolderParmTemplate(tab.name(), 'pbrt', folder_type=hou.folderType.Tabs)
b = hou.FolderParmTemplate('second', 'Punk Ray', folder_type=hou.folderType.Tabs)
for i, t in enumerate(half):
    (a if i < 40 else b).addParmTemplate(t)
g.replace(tab.name(), a)
g.append(b)
n.setParmTemplateGroup(g)
edit(n)
before = usd(n)
pr.update_lop_parms([n])
check('split in two tabs: one again', tabs(n).count('Punk Ray') == 1 and 'pbrt' not in tabs(n))
check('... nothing lost', kept(n) and has(n) and usd(n) == before)
n.destroy()


# A default that changed between versions, and a parameter Punk Ray no longer has.
def change(t):
    if t.name() == enc('pbrt:maxDepth'):
        t.setDefaultValue((9,))
    return t


n = stage.createNode('rendersettings')
older(n, change=change)
g = n.parmTemplateGroup()
tab = g.findFolder('Punk Ray')
g.appendToFolder(tab, hou.IntParmTemplate(enc('pbrt:gone'), 'Gone', 1, default_value=(1,)))
n.setParmTemplateGroup(g)
n.parm(enc('pbrt:gone')).set(5)
n.parm(enc('pbrt:maxDepth_control')).set('set')
before = usd(n)
pr.update_lop_parms([n])
check('changed default: the node keeps writing its value',
      n.parm(enc('pbrt:maxDepth')).eval() == 9 and usd(n) == before)
check('a parameter that is gone stays, with its value', n.parm(enc('pbrt:gone')) is not None and
      n.parm(enc('pbrt:gone')).eval() == 5)
check('... and a second update changes nothing', pr.update_lop_parms([n]) == [])
n.destroy()

# A parameter moved out of the tab stays there; no tab at all gets one.
n = stage.createNode('rendersettings')
older(n)
g = n.parmTemplateGroup()
t = g.find(enc('pbrt:pixelSamples'))
g.remove(t.name())
g.insertBefore(g.entries()[0], t)
n.setParmTemplateGroup(g)
pr.update_lop_parms([n])
check('a moved parameter stays where it is',
      n.parmTemplateGroup().entries()[0].name() == enc('pbrt:pixelSamples') and has(n))
g = n.parmTemplateGroup()
g.remove(g.findFolder('Punk Ray').name())
n.setParmTemplateGroup(g)
pr.update_lop_parms([n])
check('a node without the tab gets it', 'Punk Ray' in tabs(n) and has(n))
n.destroy()

# A whole network: lights and cameras too, inside subnets, other nodes left alone.
sub = stage.createNode('subnet')
nodes = [sub.createNode('light'), sub.createNode('camera'), stage.createNode('rendergeometrysettings')]
older(nodes[0], drop=('pbrt:lightGroup',))
older(nodes[1], drop=('pbrt:lensFile',))
older(nodes[2], drop=('primvars:pbrt:curveSides',))
others = [stage.createNode('sphere'), stage.createNode('karmarenderproperties'),
          stage.createNode('sopcreate'), stage.createNode('materiallibrary')]
alone = [x.parmTemplateGroup().asDialogScript() for x in others]
r = pr.update_lop_parms(stage.allSubChildren(recurse_in_locked_nodes=False))
check('network: light, camera and geometry settings, also in a subnet',
      sorted(x[0].path() for x in r) == sorted(x.path() for x in nodes) and not any(x[2] for x in r) and
      has(nodes[0], ('pbrt:lightGroup',)) and has(nodes[1], ('pbrt:lensFile',)) and
      has(nodes[2], ('primvars:pbrt:curveSides',)))
check('... other nodes untouched', alone == [x.parmTemplateGroup().asDialogScript() for x in others])

# The shelf file.
hou.shelves.loadFile(os.path.join(repo, 'houdini', 'toolbar', 'punkray.shelf'))
tool = hou.shelves.tool('punkray_update_lop_parms')
shelf = hou.shelves.shelves().get('punkray')
check('the shelf has the tool', tool is not None and shelf is not None and
      [t.name() for t in shelf.tools()] == ['punkray_update_lop_parms'] and
      'update_lop_parms_tool' in tool.script())
print('failed:', fails)
sys.exit(fails > 0)
