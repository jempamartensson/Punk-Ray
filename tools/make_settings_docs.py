# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
# python3 tools/make_settings_docs.py [--check] [--source FILE]
# Writes docs/manual/settings.md from the settings lists in tools/make_houdini_ds.py, the ones
# Houdini's Punk Ray tabs are made from. Doesn't need Houdini: the lists are read, not run.
# --check: write nothing, exit 1 when the page is out of date. --source: another copy of the lists.
import argparse
import ast
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PAGE = os.path.join(HERE, '..', 'docs', 'manual', 'settings.md')

SECTIONS = [
    ('SETTINGS', 'Render settings',
     'Attributes on the RenderSettings prim. Houdini: the **Punk Ray** tab of the Render Settings LOP, and '
     "the viewport's display options. Blender has [some of them](getting-started.md#blender)."),
    ('CAMERA_SETTINGS', 'Camera settings',
     'Attributes on the camera prim. Houdini: the Punk Ray tab of the Camera LOP. Explained in [Cameras](cameras.md).'),
    ('LIGHT_SETTINGS', 'Light settings',
     'Attributes on the light prim. Houdini: the Punk Ray tab of light LOPs. Explained in [Lights](lights.md).'),
    ('GEOMETRY_SETTINGS', 'Object settings',
     'Constant primvars on geometry, for single objects. Houdini: the Punk Ray tab of the Render Geometry '
     'Settings LOP, or a SOP attribute with an underscore (`pbrt_dicingRate` for `primvars:pbrt:dicingRate`). '
     'An object without the primvar follows the render setting; the default below is where the tab starts '
     'when you switch the setting on.'),
]


def value(node):
    """A literal, also one made by adding lists."""
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return value(node.left) + value(node.right)
    if isinstance(node, (ast.Tuple, ast.List)):
        items = [value(e) for e in node.elts]
        return tuple(items) if isinstance(node, ast.Tuple) else items
    return ast.literal_eval(node)


def shown(kind, default):
    if kind == 'bool':
        return 'on' if default else 'off'
    if kind == 'float2':
        return '%g, %g' % default
    if kind == 'float':
        return '%g' % default
    return '`%s`' % default if isinstance(default, str) and default else str(default) or 'empty'


def page(source):
    with open(source, encoding='utf-8') as f:
        tree = ast.parse(f.read())
    lists = {n.targets[0].id: n.value for n in tree.body
             if isinstance(n, ast.Assign) and isinstance(n.targets[0], ast.Name)}
    out = ['<!-- Written by tools/make_settings_docs.py from tools/make_houdini_ds.py: change the help there. -->',
           '# Settings reference', '',
           '[Manual](README.md) · every setting on Punk Ray\'s tabs, with its default.', '']
    for name, title, intro in SECTIONS:
        out += ['## ' + title, '', intro, '']
        category = None
        for row in value(lists[name]):
            setting, label, kind, default, extra, group, text = row[:7]
            if group != category:
                category = group
                out += ['### %s: %s' % (title, group), '']
            notes = ['default ' + shown(kind, default)]
            if kind == 'menu':
                notes.append('one of ' + ', '.join('`%s`' % m for m in extra))
            elif extra:
                notes.append('slider %g to %g' % extra)
            if len(row) > 7:
                notes.append('with `%s` = `%s`' % row[7])
            out += ['**%s** · `%s`  ' % (label, setting), '*%s*  ' % '; '.join(notes),
                    text.replace('<', '&lt;'), '']
    return '\n'.join(out).rstrip() + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--source', default=os.path.join(HERE, 'make_houdini_ds.py'))
    args = ap.parse_args()
    text = page(args.source)
    if args.check:
        with open(PAGE, encoding='utf-8') as f:
            if f.read() != text:
                sys.exit('docs/manual/settings.md is out of date: run tools/make_settings_docs.py')
        return
    with open(PAGE, 'w', encoding='utf-8') as f:
        f.write(text)


if __name__ == '__main__':
    main()
