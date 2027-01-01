# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""A VDB for run.py --vdb:  hython make_vdb.py OUT.vdb  ("density": 32 x 32 x 16 voxels of 1/16, random by depth, the same numbers
as run.py's; "gas" and "temperature": the glowing slab; "bubbles" and "radius": an amount of particles and their size)."""
import sys
import hou
import numpy as np
rng = np.random.default_rng(3); D = np.concatenate([[0], rng.random(14) * 4, [0]]); G = np.ones(16); G[[0, 1, -1, -2]] = 0
B = D; R = 6 ** np.linspace(0, 1, 16); R[[0, 1, -1]] = 0  # (times 1e-5: a share of space and metres; convertvdb drops values that small)
geo = hou.Geometry()
for name, col in (('density', D), ('gas', G), ('temperature', np.full(16, 1500.)), ('bubbles', B), ('radius', R)):
    v = geo.createVolume(32, 32, 16, hou.BoundingBox(-1, -1, -1, 1, 1, 0)); v.setAllVoxels(np.repeat(col, 32 * 32).tolist())
    geo.addAttrib(hou.attribType.Prim, 'name', '') if not geo.findPrimAttrib('name') else None; v.setAttribValue('name', name)
verb = hou.sopNodeTypeCategory().nodeVerb('convertvdb'); verb.setParms({'conversion': 1})
out = hou.Geometry(); verb.execute(out, [geo]); print([(p.type(), p.attribValue('name'), p.resolution()) for p in out.prims()]); out.saveToFile(sys.argv[1])
