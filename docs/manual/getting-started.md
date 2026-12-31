# Getting started

[Manual](README.md)

## Build

There are no ready-made packages; Punk Ray is built from source on Linux.

```bash
scripts/build.sh          # the CPU renderer and the Houdini plugin, into ./install/houdini
GPU=1 scripts/build.sh    # also AMD GPUs (ROCm with HIP 7, HIPRT 3.2)
CUDA=1 scripts/build.sh   # also NVIDIA GPUs (CUDA 13, OptiX 9.0, driver 570 or newer)
```

The script builds against `$HFS` (default `/opt/hfs22.0.508`). For the GPU, name the cards you have:
`GPU_TARGETS="gfx1100"` for AMD, `CUDA_ARCH=sm_86` for NVIDIA. RTX 50 cards need `CUDA_ARCH=sm_120` and CUDA 13.3.1.
The Blender plugin needs a few more paths, listed at the top of `scripts/build.sh`.

## Houdini

Houdini has to find two things on `HOUDINI_PATH`:

1. a folder with `dso/usd_plugins/plugInfo.json` that includes the install folder, so that USD finds the
   renderer (Houdini ignores `PXR_PLUGINPATH_NAME` when a package sets it);
2. the install folder itself, for the Punk Ray tabs, shelf and shader nodes.

Restart Houdini. **Punk Ray** is now in the renderer menu of the LOP viewport.

**First picture.** Make a sphere on a grid in `/stage`, add a Dome Light and a Camera, and pick Punk Ray in the
viewport. The picture refines while you work. A scene without any light gets an even white surrounding.

**Settings.** The Render Settings LOP has a **Punk Ray** tab; it counts for the viewport and for husk. Lights,
cameras and the Render Geometry Settings LOP have one too. The viewport's display options hold the same render
settings for the viewport alone.

**After an update,** nodes made earlier keep their old tabs. Click **Update Punk Ray Parameters** on the Punk Ray
shelf to give the current network's nodes the new settings; your values stay. Ctrl-click does only the selected nodes.

**Final frames** go through husk:

```bash
husk -R HdPunkRayRendererPlugin -s /Render/rendersettings -o frame.exr scene.usd
```

Apprentice doesn't let husk use other renderers than its own. More in [Batch rendering](batch.md).

## Blender

Install `blender/hydra_punkray` as an add-on, enable it, and choose **Punk Ray** as the render engine. The build is
tied to the USD version in Blender 5.3 and doesn't load in others. The add-on's `plugin` folder must be, or link to,
the Blender build.

Render Properties > Punk Ray has the samples for the viewport (64) and for renders (256), the device, bounces,
integrator, sampler, path guiding and the denoiser. Blender doesn't pass on everything Punk Ray can use:

- no motion blur: Blender's Hydra export sends no shutter;
- no lens files, sensors or film, and no per-object settings from custom mesh attributes;
- only the combined picture, no other passes.

## Set up colour

**Punk Ray works in ACEScg.** Colours on materials and lights are read as ACEScg, and the picture is ACEScg. If the
application believes something else, every colour is slightly off.

- **Houdini:** use an ACEScg OCIO config. Houdini 22's default is linear Rec.709; ACEScg ones are in
  `$HFS/packages/ocio/`, named `cg-config-*.ocio`. Set `OCIO` to one before starting Houdini.
- **Blender:** set the file's Working Space (Color Management) to ACEScg. The add-on warns when it isn't.

Textures are converted from their own colour space: what the file or the texture node says, else sRGB for pictures.

## Next

Glass black? Noisy? Slow? Read [Quality and speed](quality.md): a few settings decide most of it.
