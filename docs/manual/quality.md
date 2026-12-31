# Quality and speed

[Manual](README.md) · [Settings reference](settings.md)

## The settings that matter most

| Setting | Start with | Change it when |
|---|---|---|
| Pixel Samples (`pbrt:pixelSamples`) | 256 | the picture is noisy; four times the samples halve the noise |
| Max Depth (`pbrt:maxDepth`) | 5 | there is glass, smoke or skin: see below |
| Device (`pbrt:device`) | `cpu` | you have a supported GPU |
| Denoise (`pbrt:denoise`) | off | you want a clean preview, or the last bit of noise gone |

## Bounces

**Max Depth** is the length of a light path. The default of 5 suits solid objects. Too low a value loses light, and the
picture gets darker, not noisier:

- **Glass** uses a bounce for every surface: a glass takes two to enter and leave, and a tumbler with ice many more.
  The examples use 32 to 48.
- **Clouds and smoke** use one per scattering. A white cloud needs 64 or more; with 5 it is grey.

**Limits by type** stop paths earlier: Max Diffuse, Reflections, Refractions, Volume and SSS Bounces. They count as Karma
does (0 is direct light only) and a fraction is allowed: 1.5 gives half the paths 1 and half 2. They are off (-1)
by default. Use Karma's Limits takes the ones the scene has for Karma. Each can be set
[per object](settings.md#object-settings) too; the first object the camera sees decides for the whole path.

To see what limits by type cost you, add the render var `punkray:limitLoss`: it holds the light they removed.

## Noise

First find out where it comes from, then pick the tool.

- **Everywhere, evenly:** more samples.
- **In a few hard places:** Adaptive Sampling. Pixel Samples becomes the average, noisy pixels get up to 4 times that and
  easy ones less. Raise Adaptive Minimum Samples if small bright details go missing.
- **Light through a door gap, or into fog:** Path Guiding learns where the light comes from. It costs about 1.5 times as
  much per sample, so it only pays where light is hard to find. CPU with `volpath` only.
- **Single bright dots (fireflies)** near glass and metal: Regularize BSDFs softens sharp reflections after the first
  diffuse bounce. That changes the picture a little: caustics get blurred.
- **Sparkling fine bumps** far from the camera: [filter the normal map](materials.md#normal-and-bump-maps).

## Denoising

Denoise runs Intel OpenImageDenoise on the finished picture. In the viewport you see the noisy picture while it
refines and the clean one at the end. Every colour pass is denoised as well; data passes never are.

- Lamps and backgrounds seen directly, or in mirrors and clear glass, stay as rendered.
- What is seen *through* glass gets blurred, because the denoiser is guided by the glass surface.
- The untouched picture is in the render var `punkray:rawBeauty`.

## CPU or GPU

| | CPU | GPU |
|---|---|---|
| Integrators | all | one: the wavefront path tracer |
| Path guiding | yes | no |
| Cards | | AMD (ROCm), NVIDIA (CUDA and OptiX) |
| Memory | the computer's | the card's |

Set Device to `gpu`. Without a usable card Punk Ray warns once and renders on the CPU. GPU Device picks a card when
there are several; -1 prefers a separate card over a built-in one. The two give the same picture apart from noise.

On the CPU, Threads 0 leaves two cores free for the application.

**Accelerator** (CPU): `embree` is the default, and 1.3 to 1.4 times faster on large meshes than `bvh`.

## Integrators

Stay with `volpath`. It is the only one with everything in this manual: volumes, light linking and passes. The others come from
pbrt and are for special cases:

| Integrator | For |
|---|---|
| `bdpt` | caustics and light that is hard to reach, such as the [prism](../../examples/prism/README.md) |
| `sppm`, `mlt` | caustics; they ignore time limits and checkpoints |
| `ambientocclusion` | a clay look |
| `path`, `simplepath`, `simplevolpath`, `lightpath`, `randomwalk` | comparing and testing |

## Faster previews

- **Material Layers** `standard` instead of `exact`: on a scene with 29 test materials `exact` takes 2.3 times (CPU) to
  2.5 times (AMD GPU) as long. Coats, fuzz and sheen [look different](materials.md#layers).
- **Dicing Rate** 4 or 8 for displaced meshes; **Freeze Dicing** while you place lights.
- **Subdivision Level** 1 or 0.

## In the viewport

Punk Ray keeps the scene loaded between edits. Moving the camera, or changing a light, material or texture, doesn't
load the geometry again. Displaced meshes are the exception: they are diced again when the camera has moved
far enough (Dicing Camera Tolerance).

The first render of new geometry or textures also fills [caches on disk](environment.md#caches); the next session
starts faster.
