"""Writes a hip's /stage (its display node) as one flat USD file.

hython export_stage.py scene.hiplc out.usdc [samples per pixel]
"""
import sys

import hou

hou.hipFile.load(sys.argv[1], suppress_save_prompt=True, ignore_load_warnings=True)
stage = hou.node("/stage").displayNode().stage().Flatten()
if len(sys.argv) > 3:
    from pxr import Usd

    s = Usd.Stage.Open(stage)
    s.GetPrimAtPath("/Render/rendersettings").GetAttribute("pbrt:pixelSamples").Set(int(sys.argv[3]))
stage.Export(sys.argv[2])
