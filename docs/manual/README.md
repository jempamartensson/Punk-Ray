# Punk Ray manual

Punk Ray is a physically based spectral renderer for Houdini 22 Solaris and Blender 5.3. It follows light by
wavelength, not as red, green and blue, so dispersion, coloured glass, real lamps, camera sensors, film and
infrared come out of the same calculation.

![A material library rendered with Punk Ray](../../examples/shaderballs/shaderballs.png)

## Read this first

1. [Getting started](getting-started.md): install, the first picture in Houdini, Blender and husk, colour setup.
2. [Quality and speed](quality.md): samples, noise, bounces, denoising, CPU and GPU.

## Making pictures

- [Materials](materials.md): shaders, layers, textures, node graphs, glass and liquids, skin, hair.
- [Lights](lights.md): brightness, colour, shaping, linking, light groups, fire.
- [Cameras](cameras.md): exposure, depth of field, real lenses, sensors, white balance, film, infrared.
- [Geometry](geometry.md): subdivision, displacement, curves, points, splats, motion blur.
- [Volumes](volumes.md): smoke, clouds, fire, overlapping volumes.

## Output

- [Passes](passes.md): AOVs, light path expressions, light groups, passes through glass.
- [Batch rendering](batch.md): husk, time limits, checkpoints, path caches, texture baking.

## Look things up

- [Settings reference](settings.md): every setting, its default and what it does.
- [Environment variables](environment.md): caches, devices, debugging.
- [Troubleshooting](troubleshooting.md): from what you see to what to do.

## How Punk Ray thinks

**Correct first.** The defaults are the physically correct choice. Anything that trades correctness for speed or
convenience is a setting you turn on, and its help says what it costs. More samples always bring you closer to the
same picture.

**It works like Karma, not looks like Karma.** Karma's material nodes, dielectric priorities, bake LOP and light path
expressions work, so scenes carry over. The pictures aren't matched to Karma's: where the two differ, Punk Ray follows
the physics or the MaterialX and USD specifications.

**It tells you what it can't do.** An unsupported input is reported in the log by prim name, with what is used
instead. If something looks wrong, [read the log](troubleshooting.md#read-the-log) first.

## The example scenes

Each has the scene, a script that renders it and an explanation of what to look for.

| Scene | Shows |
|---|---|
| [shaderballs](../../examples/shaderballs/README.md) | twelve OpenPBR materials and a measured one |
| [transmission](../../examples/transmission/README.md) | clear, frosted and coloured glass, opal, soap bubble |
| [nested](../../examples/nested/README.md) | whisky and ice: overlapping glass and liquid |
| [prism](../../examples/prism/README.md) | dispersion |
| [skin](../../examples/skin/README.md) | subsurface scattering |
| [hair](../../examples/hair/README.md) | the Chiang hair shader on curves |
| [displacement](../../examples/displacement/README.md) | procedural displacement with motion blur |
| [volumes](../../examples/volumes/README.md) | a cloud and a fire |
| [linking](../../examples/linking/README.md) | light and shadow linking |
| [lens](../../examples/lens/README.md) | real lenses and bokeh shapes |
| [sensors](../../examples/sensors/README.md) | what different cameras see |
| [film](../../examples/film/README.md) | shooting and developing film |
| [infrared](../../examples/infrared/README.md) | infrared photography |
| [splats](../../examples/splats/README.md) | Gaussian splats with CG |
| [vdbsample](../../examples/vdbsample/README.md) | reading `.vdb` files in a surface shader |
| [dive_bar](../../examples/dive_bar/README.md) | a whole room of node-graph materials |

For developers: [build notes](../BUILD_NOTES.md), [path cache format](../PATH_CACHE.md).
