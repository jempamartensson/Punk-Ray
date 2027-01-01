# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""hdPunkRay parameters on Houdini nodes: shader nodes, and LOPs made before an update.

update_lop_parms() gives existing LOP nodes the parameters of the installed Punk Ray
(the "Update Punk Ray Parameters" shelf tool).

Houdini has no renderer property file for materials, so the pbrt properties
are spare parameters on the surface shader VOPs, tagged as shader parameters:
Houdini's USD translation writes them as inputs on the USD shader
(inputs:pbrt:irReflectance), where hdPunkRay reads them. New nodes get them from
scripts/vop/<type>_OnCreated.py; for existing nodes run

    import punkray_houdini; punkray_houdini.add_material_parms(hou.selectedNodes())
"""
import os
import re

import hou

SHADER_TYPES = ('mtlxstandard_surface', 'mtlxopen_pbr_surface', 'usdpreviewsurface',
                'mtlxsurface')
# The parm names keep their pre-rename hdpbrt_ prefix: they are invisible, and
# renaming them would leave duplicate folders on existing nodes.
FOLDER = 'hdpbrt_folder'
TOGGLE = 'hdpbrt_ir'
IR = 'hdpbrt_irReflectance'
EDGE = 'hdpbrt_irEdge'
FILTER = 'punkray_filterNormals'
WATER = 'punkray_water'
FOAM = 'punkray_foamAmount'
IR_DEFAULT, IR_OFF, EDGE_DEFAULT = 0.6, -1.0, 720.0

# A parm at its default value isn't written to USD, and Houdini's activation
# toggles don't apply to spare parms. So the checkbox sets the values: off puts
# them back at their defaults (nothing written), on writes the reflectance.
_CALLBACK = ('import punkray_houdini; punkray_houdini.toggle_ir(kwargs["node"])')


def _shader_tags(usd_name, usd_type='float'):
    return {'sidefx::shader_isparm': '1', 'sidefx::shader_parmname': usd_name,
            'sidefx::shader_parmtype': usd_type}


def _filter_parm():
    return hou.ToggleParmTemplate(
        FILTER, 'Filter Normal Map', default_value=False,
        tags=_shader_tags('pbrt:filterNormals', 'int'),
        help='Bumps smaller than a pixel make the surface rougher instead of sparkling '
             '(pbrt:filterNormals). For normal map images with even, fine bumps: skin, hammered '
             'metal, water. Not for flat parts with edges, such as tiles or panels: their '
             'reflections would blur from afar.')


def _water_parms():
    hide = {hou.parmCondType.HideWhen: '{ %s == "" }' % WATER}
    kinds = [('', 'Off'), ('pure', 'Pure'), ('I', 'Ocean I (clearest)'), ('IA', 'Ocean IA'), ('IB', 'Ocean IB'),
             ('II', 'Ocean II'), ('III', 'Ocean III'), ('1C', 'Coast 1C'), ('3C', 'Coast 3C'), ('5C', 'Coast 5C'),
             ('7C', 'Coast 7C'), ('9C', 'Coast 9C (murkiest)')]
    f = lambda name, label, usd, default, top, text: hou.FloatParmTemplate(
        'punkray_' + name, label, 1, default_value=(default,), min=0, max=top, conditionals=hide,
        tags=_shader_tags('pbrt:' + usd), help=text)
    return [
        hou.StringParmTemplate(
            WATER, 'Water', 1, default_value=('',), menu_items=[k[0] for k in kinds],
            menu_labels=[k[1] for k in kinds], tags=_shader_tags('pbrt:water', 'string'),
            help='Makes a refracting material (transmission 1) real water: measured index and '
                 'absorption per wavelength, by depth (pbrt:water). Its colour, IOR and depth '
                 'settings are not used then. The kinds are Jerlov\'s water types.'),
        f('waterChlorophyll', 'Chlorophyll (mg/m3)', 'waterChlorophyll', 0, 20,
          'Algae on top of the kind\'s own: clear ocean 0.05, coast 1-5, bloom 10 and more. Greener.'),
        f('waterDissolved', 'Dissolved Matter (1/m)', 'waterDissolved', 0, 5,
          'Humus from land, as its absorption at 440 nm: coast 0.1-1, brown lakes 5 and more. Yellow to brown.'),
        f('waterSediment', 'Sediment (g/m3)', 'waterSediment', 0, 100,
          'Clay and silt: coast 1-10, muddy river 100 and more. Milky.'),
        f('waterMetersPerUnit', 'Metres per Unit', 'waterMetersPerUnit', 1, 1,
          'How long a scene unit is: 0.01 for centimetres. Water\'s colour depends on real depth.')]


def _foam_parms():
    hide = {hou.parmCondType.HideWhen: '{ %s == 0 }' % FOAM}
    f = lambda name, label, usd, default, top, text, **more: hou.FloatParmTemplate(
        'punkray_' + name, label, 1, default_value=(default,), min=0, max=top,
        tags=_shader_tags('pbrt:' + usd), help=text, **more)
    return [
        f('foamAmount', 'Foam', 'foamAmount', 0, 1,
          'The share of the surface that foam covers: bubbles that touch, lying on it as a thin layer. '
          'For piles of foam use a volume instead (Density Is: foam).'),
        hou.StringParmTemplate(
            'punkray_foamAttribute', 'Foam Attribute', 1, default_value=('',), conditionals=hide,
            tags=_shader_tags('pbrt:foamAttribute', 'string'),
            help='A point attribute from 0 to 1, say from a simulation, that multiplies Foam.'),
        f('foamThickness', 'Foam Thickness (mm)', 'foamThickness', 5, 50,
          'How thick the foam is where it lies. Thin foam lets the surface show through.', conditionals=hide),
        f('foamBubbleSize', 'Bubble Size (mm)', 'foamBubbleSize', 1, 10,
          'How large the bubbles are across. Smaller bubbles are whiter.', conditionals=hide),
        f('foamLiquid', 'Foam Liquid', 'foamLiquid', .05, .3,
          'The share of the foam that is water: fresh 0.1-0.3, drained 0.01-0.05. Wetter is whiter.',
          conditionals=hide)]


def _folder():
    f = hou.FolderParmTemplate(FOLDER, 'Punk Ray', folder_type=hou.folderType.Collapsible)
    f.addParmTemplate(hou.ToggleParmTemplate(
        TOGGLE, 'Infrared Reflectance', default_value=False, script_callback=_CALLBACK,
        script_callback_language=hou.scriptLanguage.Python,
        tags={'sidefx::shader_isparm': '0'},  # UI only, not a shader input
        help='Give the diffuse reflectance its own value above the red edge, for infrared '
             'renders (pbrt:sensor bands on the camera). RGB colors otherwise just continue '
             'their red end into the infrared, so foliage stays dark; real leaves reflect about '
             '0.5-0.6 there (the Wood effect). The visible image is unchanged.'))
    hide = '{ %s == 0 }' % TOGGLE
    f.addParmTemplate(hou.FloatParmTemplate(
        IR, 'IR Reflectance', 1, default_value=(IR_OFF,), min=0, max=1,
        conditionals={hou.parmCondType.HideWhen: hide}, tags=_shader_tags('pbrt:irReflectance'),
        help='Diffuse reflectance above the red edge (pbrt:irReflectance).'))
    f.addParmTemplate(hou.FloatParmTemplate(
        EDGE, 'Red Edge (nm)', 1, default_value=(EDGE_DEFAULT,), min=650, max=1000,
        conditionals={hou.parmCondType.HideWhen: hide}, tags=_shader_tags('pbrt:irEdge'),
        help='Where the reflectance switches to the infrared value (60 nm wide transition; '
             'pbrt:irEdge). Vegetation: about 700-730.'))
    f.addParmTemplate(_filter_parm())
    for p in _water_parms() + _foam_parms():
        f.addParmTemplate(p)
    return f


def add_material_parms(nodes):
    """Adds the Punk Ray folder to surface shader VOPs, or what an older one lacks."""
    if isinstance(nodes, hou.Node):
        nodes = [nodes]
    for node in nodes:
        if node.type().category() != hou.vopNodeTypeCategory() or \
                node.type().nameComponents()[2] not in SHADER_TYPES:
            continue
        g = node.parmTemplateGroup()
        if node.parm(TOGGLE):  # made before the normal map filter or water
            missing = [p for p in [_filter_parm()] + _water_parms() + _foam_parms() if not node.parm(p.name())]
            if not missing:
                continue
            for p in missing:
                g.appendToFolder(g.containingFolder(TOGGLE), p)
        else:
            g.append(_folder())
        node.setParmTemplateGroup(g)


def toggle_ir(node):
    on = node.evalParm(TOGGLE)
    node.parm(IR).set(IR_DEFAULT if on else IR_OFF)
    if not on:
        node.parm(EDGE).set(EDGE_DEFAULT)


# LOP nodes: Houdini gives a new Render Settings, light, camera or Render Geometry
# Settings LOP a tab per renderer from soho/parameters/<renderer>_<page>.ds, and
# nodes keep the tab they were made with.
LOP_RENDERER = 'HdPunkRayRendererPlugin'
LOP_TAB = 'Punk Ray'
LOP_OLD_TABS = ('pbrt',)  # the tab's name before the rename


def _lop_page(node):
    """Which renderer parameters a LOP takes ("Global", "Light", ...), or None."""
    t = node.type().parmTemplateGroup().find('initforedit')
    if not isinstance(t, hou.ButtonParmTemplate):
        return None
    # The node type's own menu script names it: createInitializeParametersMenu(..., 'Light').
    m = re.search(r"createInitializeParametersMenu\(.*,\s*['\"](\w+)['\"]\s*\)",
                  t.itemGeneratorScript(), re.S)
    return m.group(1) if m else None


def _lop_templates(page):
    for d in hou.houdiniPath('HOUDINI_SOHO_PATH'):
        path = os.path.join(d, 'parameters', '%s_%s.ds' % (LOP_RENDERER, page))
        if os.path.exists(path):
            g = hou.ParmTemplateGroup()
            with open(path) as f:
                g.setToDialogScript(f.read())
            return g.parmTemplates()
    return None


def _script(templates):
    g = hou.ParmTemplateGroup()
    for t in templates:
        g.append(t)
    return g.asDialogScript()


def update_lop_parms(nodes):
    """Gives existing LOPs the installed Punk Ray's parameters.

    Values, expressions and Set / Do Nothing choices stay, and so do parameters that Punk Ray
    doesn't have any more. Other renderers' tabs aren't touched. Returns (node, names of the added
    parameters, error or None) for every node changed or failed.
    """
    result, pages = [], {}
    with hou.undos.group('Update Punk Ray Parameters'):
        for node in nodes:
            if node.type().category() != hou.lopNodeTypeCategory() or \
                    (node.isInsideLockedHDA() and not node.isEditableInsideLockedHDA()):
                continue
            page = _lop_page(node)
            if not page:
                continue
            if page not in pages:
                pages[page] = _lop_templates(page)
            if not pages[page]:
                continue
            try:
                added = _update_lop(node, pages[page])
            except hou.Error as e:
                result.append((node, [], e.instanceMessage() or str(e)))
                continue
            if added is not None:
                result.append((node, added, None))
    return result


def _update_lop(node, latest):
    g = node.parmTemplateGroup()
    tabs = [t for t in g.entries() if isinstance(t, hou.FolderParmTemplate) and
            t.label() in (LOP_TAB,) + LOP_OLD_TABS]
    old = [t for tab in tabs for t in tab.parmTemplates()]
    had = {t.name() for t in old}
    # Parameters that were moved out of the tab stay where they are.
    new = [t for t in latest if t.name() in had or g.find(t.name()) is None]
    names = {t.name() for t in latest}
    new += [t for t in old if t.name() not in names]
    if len(tabs) == 1 and tabs[0].label() == LOP_TAB and _script(old) == _script(new):
        return None

    # A changed default must not change what a node writes.
    keep = {}
    for t in old:
        for parm in node.parmTuple(t.name()) or ():
            if not parm.keyframes() and not parm.isLocked():
                keep[parm.name()] = parm.unexpandedString() if isinstance(
                    parm.parmTemplate(), hou.StringParmTemplate) else parm.eval()

    folder = hou.FolderParmTemplate(tabs[0].name() if tabs else 'punkray_folder', LOP_TAB,
                                    folder_type=hou.folderType.Tabs)
    for t in new:
        folder.addParmTemplate(t)
    if tabs:
        for t in tabs[1:]:
            g.remove(t.name())
        g.replace(tabs[0].name(), folder)
    else:
        last = [t for t in g.entries() if isinstance(t, hou.FolderParmTemplate) and
                t.folderType() == hou.folderType.Tabs and not t.isHidden()]
        if last:
            g.insertAfter(last[-1].name(), folder)
        else:
            g.append(folder)
    node.setParmTemplateGroup(g)
    for name, value in keep.items():
        parm = node.parm(name)
        now = parm.unexpandedString() if isinstance(value, str) else parm.eval()
        if now != value:
            parm.set(value)
    return [t.name() for t in new if t.name() not in had]


def _lop_network():
    """The LOP network of the network editor in front, else /stage."""
    for pane in hou.ui.currentPaneTabs():
        if isinstance(pane, hou.NetworkEditor):
            node = pane.pwd()
            while node and not node.isNetwork():
                node = node.parent()
            while node and node.childTypeCategory() == hou.lopNodeTypeCategory():
                if isinstance(node, hou.LopNetwork):
                    return node
                node = node.parent()
    return hou.node('/stage')


def update_lop_parms_tool(kwargs):
    """The shelf tool: the whole LOP network; Ctrl-click: the selected nodes."""
    if kwargs.get('ctrlclick'):
        nodes, where = hou.selectedNodes(), 'the selected nodes'
    else:
        net = _lop_network()
        nodes, where = net.allSubChildren(recurse_in_locked_nodes=False), net.path()
    result = update_lop_parms(nodes)
    lines, failed = [], 0
    for node, added, error in result:
        if error:
            failed += 1
            lines.append('%s: FAILED: %s' % (node.path(), error))
            continue
        labels = [node.parmTuple(n).parmTemplate().label() for n in added
                  if not hou.text.decodeParm(n).endswith('_control')]
        lines.append('%s: %s' % (node.path(), 'added ' + ', '.join(labels) if labels
                                 else 'tab, help or ranges updated'))
    if not result:
        text = 'Punk Ray parameters are up to date in %s.' % where
    else:
        text = 'Punk Ray parameters updated on %d node(s) in %s.' % (len(result) - failed, where)
        if failed:
            text += ' %d failed.' % failed
    hou.ui.displayMessage(text, title='Punk Ray', details='\n'.join(lines) or None,
                          details_expanded=bool(lines),
                          severity=hou.severityType.Warning if failed else hou.severityType.Message)
