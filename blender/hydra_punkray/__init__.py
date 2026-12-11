# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Punk Ray, a spectral renderer based on pbrt-v4, for Blender: through
Blender's Hydra render engine support and the HdPunkRay render delegate (built
against Blender's USD). Formerly "Hydra pbrt" (add-on hydra_pbrt)."""

bl_info = {
    "name": "Punk Ray",
    "author": "Jens Mårtensson",
    "version": (0, 1, 0),
    "blender": (5, 3, 0),
    "description": "Punk Ray, a spectral renderer based on pbrt-v4, through Hydra",
    "category": "Render",
}

import os
import bpy

# Directory holding hdPunkRay.so + plugInfo.json (+ the punkray executables).
# Defaults to the "plugin" folder (or symlink) next to this file.
# HDPBRT_BLENDER_PLUGIN_DIR is the pre-rename name, still read for one release.
PLUGIN_DIR = (os.environ.get("PUNKRAY_BLENDER_PLUGIN_DIR")
              or os.environ.get("HDPBRT_BLENDER_PLUGIN_DIR")
              or os.path.join(os.path.dirname(os.path.realpath(__file__)), "plugin"))


_warned_working_space = set()


def _check_working_space(engine):
    """hdPunkRay renders in ACEScg: material and light colors are read as ACEScg
    and the image is ACEScg. Blender reads the render as the file's working
    space, so anything other than ACEScg shows shifted colors."""
    cs = getattr(bpy.data, "colorspace", None)
    ws = getattr(cs, "working_space", "ACEScg") if cs else "ACEScg"
    key = (bpy.data.filepath, ws)
    if ws != "ACEScg" and key not in _warned_working_space:
        _warned_working_space.add(key)
        msg = ("Punk Ray renders in ACEScg, but this file's working color space is "
               "%s: set Color Management > Working Space to ACEScg" % ws)
        print("Punk Ray:", msg)
        try:
            engine.report({'WARNING'}, msg)
        except Exception:
            pass


class PunkRayHydraRenderEngine(bpy.types.HydraRenderEngine):
    bl_idname = 'PUNKRAY'
    bl_label = "Punk Ray"
    bl_info = "Punk Ray, a spectral renderer based on pbrt-v4"

    bl_use_preview = False
    bl_use_gpu_context = False
    bl_use_materialx = True

    bl_delegate_id = 'HdPunkRayRendererPlugin'

    @classmethod
    def register(cls):
        import pxr.Plug
        pxr.Plug.Registry().RegisterPlugins([PLUGIN_DIR])

    def get_render_settings(self, engine_type):
        _check_working_space(self)
        s = bpy.context.scene.punkray
        viewport = engine_type == 'VIEWPORT'
        result = {
            'pbrt:pixelSamples': s.viewport_samples if viewport else s.samples,
            'pbrt:maxDepth': s.max_depth,
            'pbrt:integrator': s.integrator,
            'pbrt:device': s.device,
            'pbrt:gpuDevice': s.gpu_device,
            'pbrt:sampler': s.sampler,
            'pbrt:threads': s.threads,
            'pbrt:regularize': s.regularize,
            'pbrt:denoise': s.denoise,
            'pbrt:accelerator': s.accelerator,
            'pbrt:roundCurves': s.round_curves,
            'pbrt:guiding': s.guiding,
            'pbrt:guidingTrainingSamples': s.guiding_training_samples,
            'pbrt:guidingProbability': s.guiding_probability,
        }
        if not viewport:
            result['aovToken:Combined'] = "color"
            if s.export_path:
                result['pbrt:exportPath'] = bpy.path.abspath(s.export_path)
        return result

    def update_render_passes(self, scene, render_layer):
        if render_layer.use_pass_combined:
            self.register_pass(scene, render_layer, 'Combined', 4, 'RGBA', 'COLOR')


class PunkRaySceneProperties(bpy.types.PropertyGroup):
    samples: bpy.props.IntProperty(
        name="Render Samples", description="Samples per pixel for final renders",
        default=256, min=1, soft_max=8192)
    viewport_samples: bpy.props.IntProperty(
        name="Viewport Samples", description="Samples per pixel in the viewport",
        default=64, min=1, soft_max=4096)
    max_depth: bpy.props.IntProperty(
        name="Max Bounces", default=5, min=1, max=128)
    device: bpy.props.EnumProperty(
        name="Device",
        description="GPU renders with punkray-hip on an AMD GPU (wavefront integrator); "
                    "without punkray-hip or a GPU it falls back to the CPU",
        items=[('cpu', "CPU", ""), ('gpu', "GPU", "")],
        default='cpu')
    gpu_device: bpy.props.IntProperty(
        name="GPU Device", description="Which GPU; -1 picks automatically",
        default=-1, min=-1, max=16)
    integrator: bpy.props.EnumProperty(
        name="Integrator",
        items=[('volpath', "Volumetric Path", ""),
               ('path', "Path", ""),
               ('bdpt', "Bidirectional Path", ""),
               ('simplepath', "Simple Path", ""),
               ('lightpath', "Light Path", ""),
               ('ambientocclusion', "Ambient Occlusion", "")],
        default='volpath')
    sampler: bpy.props.EnumProperty(
        name="Sampler",
        items=[('zsobol', "Z-Sobol", ""), ('sobol', "Sobol", ""), ('halton', "Halton", ""),
               ('pmj02bn', "PMJ02BN", ""), ('paddedsobol', "Padded Sobol", ""),
               ('independent', "Independent", "")],
        default='zsobol')
    threads: bpy.props.IntProperty(
        name="Threads", description="0 = all cores but two", default=0, min=0)
    denoise: bpy.props.BoolProperty(
        name="Denoise",
        description="Denoise the finished image with OpenImageDenoise",
        default=False)
    regularize: bpy.props.BoolProperty(
        name="Regularize", description="Roughen near-specular paths to reduce fireflies",
        default=False)
    accelerator: bpy.props.EnumProperty(
        name="Accelerator",
        description="How the CPU finds what rays hit: Intel Embree (faster on large scenes) or "
                    "pbrt's BVH (the same hits within rounding). The GPU always uses HIPRT",
        items=[('embree', "Embree", ""), ('bvh', "BVH", "")],
        default='embree')
    round_curves: bpy.props.BoolProperty(
        name="Round Curves",
        description="With Embree: curves are round tubes instead of ribbons facing each ray "
                    "(same shading; shadows between strands follow the tubes; slower)",
        default=False)
    guiding: bpy.props.EnumProperty(
        name="Path Guiding",
        description="Learn where light comes from while rendering and send rays there "
                    "(CPU volumetric path only; pays off where light is hard to find)",
        items=[('off', "Off", ""), ('surface', "Surfaces", ""), ('volume', "Volumes", ""),
               ('both', "Surfaces and Volumes", "")],
        default='off')
    guiding_training_samples: bpy.props.IntProperty(
        name="Training Samples", description="Samples per pixel that train the guiding field",
        default=128, min=0, soft_max=1024)
    guiding_probability: bpy.props.FloatProperty(
        name="Guiding Probability", default=0.5, min=0.0, max=1.0)
    export_path: bpy.props.StringProperty(
        name="Export .pbrt", description="Also write the pbrt scene file here on final renders",
        subtype='FILE_PATH', default="")


class PUNKRAY_RENDER_PT_settings(bpy.types.Panel):
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = 'render'
    bl_label = "Punk Ray"
    COMPAT_ENGINES = {PunkRayHydraRenderEngine.bl_idname}

    @classmethod
    def poll(cls, context):
        return context.engine in cls.COMPAT_ENGINES

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True
        layout.use_property_decorate = False
        s = context.scene.punkray
        col = layout.column(align=True)
        col.prop(s, "viewport_samples")
        col.prop(s, "samples")
        layout.prop(s, "device")
        if s.device == 'gpu':
            layout.prop(s, "gpu_device")
        layout.prop(s, "max_depth")
        row = layout.row()
        row.enabled = s.device == 'cpu'
        row.prop(s, "integrator")
        layout.prop(s, "sampler")
        layout.prop(s, "threads")
        layout.prop(s, "regularize")
        row = layout.row()
        row.enabled = s.device == 'cpu'
        row.prop(s, "accelerator")
        row = layout.row()
        row.enabled = s.device == 'cpu' and s.accelerator == 'embree'
        row.prop(s, "round_curves")
        col = layout.column()
        col.enabled = s.device == 'cpu' and s.integrator == 'volpath'
        col.prop(s, "guiding")
        if s.guiding != 'off':
            col.prop(s, "guiding_training_samples")
            col.prop(s, "guiding_probability")
        layout.prop(s, "denoise")
        layout.prop(s, "export_path")


def _compat_panels():
    exclude = {'RENDER_PT_stamp', 'DATA_PT_light', 'DATA_PT_spot', 'NODE_DATA_PT_light',
               'DATA_PT_falloff_curve', 'RENDER_PT_post_processing', 'RENDER_PT_simplify',
               'SCENE_PT_audio', 'RENDER_PT_freestyle'}
    eevee = {'MATERIAL_PT_preview', 'EEVEE_MATERIAL_PT_context_material',
             'EEVEE_MATERIAL_PT_surface', 'EEVEE_MATERIAL_PT_volume',
             'EEVEE_MATERIAL_PT_settings', 'EEVEE_WORLD_PT_surface'}
    for cls in bpy.types.Panel.__subclasses__():
        compat = getattr(cls, 'COMPAT_ENGINES', None)
        if compat is None:
            continue
        if ('BLENDER_RENDER' in compat and cls.__name__ not in exclude) or \
           ('BLENDER_EEVEE' in compat and cls.__name__ in eevee):
            yield cls


_classes = (PunkRayHydraRenderEngine, PunkRaySceneProperties, PUNKRAY_RENDER_PT_settings)


def register():
    for c in _classes:
        bpy.utils.register_class(c)
    bpy.types.Scene.punkray = bpy.props.PointerProperty(type=PunkRaySceneProperties)
    for cls in _compat_panels():
        cls.COMPAT_ENGINES.add(PunkRayHydraRenderEngine.bl_idname)


def unregister():
    for cls in _compat_panels():
        cls.COMPAT_ENGINES.discard(PunkRayHydraRenderEngine.bl_idname)
    del bpy.types.Scene.punkray
    for c in reversed(_classes):
        bpy.utils.unregister_class(c)
