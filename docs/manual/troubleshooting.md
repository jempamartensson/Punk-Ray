# Troubleshooting

[Manual](README.md)

## Read the log

Punk Ray says what it couldn't use and what it did instead. Messages start with `hdPunkRay:` or `Punk Ray:` and name the prim. They are in the terminal
Houdini or Blender was started from, and in husk's output.

## The picture is wrong

| You see | Likely cause | Do this |
|---|---|---|
| Glass is dark or black | paths too short | raise Max Depth to 32 or more |
| Clouds are grey | paths too short | Max Depth 64 or more, Max Volume Bounces -1 |
| All colours slightly off | the application isn't in ACEScg | [set up colour](getting-started.md#set-up-colour) |
| Everything far too bright | Real Brightness without a camera exposure | set ISO, shutter and f-stop, or turn it off |
| Everything lit evenly in white | no light in the scene | add one |
| A 6500 K light is bluish | ACEScg's white is warmer | use White Balance on the camera |
| Coats, fuzz or sheen changed after an update | layers are exact since 2026-12-30 | Material Layers `standard` gives the old look |
| A dark or bright rim where liquid meets glass | surfaces that almost match | let them overlap and use [priorities](materials.md#liquid-in-a-glass) |
| No displacement | the mesh has no uvs | add them; the log names the mesh |
| Displacement looks coarse | the triangle budget | raise Dicing Max Triangles, or lower Dicing Rate |
| No motion blur | no shutter length or time samples | see [Motion blur](geometry.md#motion-blur) |
| A volume is missing | it is in memory, or instanced | write it to disk; copy it instead of instancing |
| Things behind glass are smeared | the denoiser | more samples, or Denoise off |

## It's too slow or too noisy

See [Quality and speed](quality.md). For numbers: `husk -V 3`, or `PUNKRAY_TIMING=1` for the viewport.

## It renders on the CPU though I chose the GPU

Punk Ray warns once when it falls back. The usual reasons: it was built without `GPU=1` or `CUDA=1`, or it was built for another card (`GPU_TARGETS`, `CUDA_ARCH`).

## A new setting isn't on my node

Nodes keep the tabs they were made with: use the shelf tool **Update Punk Ray Parameters**.

## The viewport goes black or the renderer crashes

Houdini and Blender stay up when the renderer crashes, because it runs as its own process. If it happens again and again after edits, start with
`PUNKRAY_PERSISTENT=0`. If that helps, please report it.

## Reporting a problem

Include:

- the device (CPU or which GPU), the integrator and the Houdini or Blender version;
- the messages in the terminal;
- the smallest scene that shows it, or the file from Export .pbrt Scene To;
- whether it also happens with `PUNKRAY_PERSISTENT=0`.
