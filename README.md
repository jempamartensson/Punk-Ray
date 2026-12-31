# Punk Ray

A spectral renderer based on [pbrt-v4](https://github.com/mmp/pbrt-v4), with a Hydra delegate
(HdPunkRay) for Houdini 22 Solaris and Blender 5.3. Renders on the CPU, on AMD GPUs through HIP
and on NVIDIA GPUs through CUDA and OptiX.

**[Read the manual](docs/manual/README.md)**: getting started, materials, lights, cameras, volumes,
passes, batch rendering, every setting, and troubleshooting. This page is the short technical overview.

**Renamed from hdPbrt** (2026-11-30). What changed for users:
- Plugin id `HdPunkRayRendererPlugin`, shown as "Punk Ray" in renderer menus and Render
  Settings (husk: `-R HdPunkRayRendererPlugin`).
- Executables `punkray`, `punkray-hip`, `punkray-cuda`, `punkray-imgtool`, `punkray_vdb2nvdb`. The old names
  are still found, with a warning.
- Environment variables `PUNKRAY_*`. The old `HDPBRT_*` names are still read for now, with a
  warning.
- Scene-format extensions `punkray*` in `.pbrt` files. Files exported with the old `hdpbrt*`
  names still render, with a warning.
- The Blender add-on is `hydra_punkray`: remove `hydra_pbrt`, install and enable the new one.
  Its scene settings start from the defaults again.
- Houdini scenes keep their spare parameters (internal names unchanged).

![pbrt in the Houdini Solaris viewport](docs/images/houdini_viewport_pbrt_depth.png)

## How it works

The delegate does not link pbrt. pbrt keeps process-wide state and calls `exit()` on scene
errors, so it runs as a separate process instead:

1. Hydra prims sync into a light copy of the scene. Meshes are triangulated and written to
   binary PLY files as they change.
2. When the scene, camera, settings or viewport size change, the delegate writes a `.pbrt`
   scene, restarts pbrt (debounced while tumbling) and listens on a local socket.
3. pbrt streams its progressive image, plus first-hit depth, over its tev display-server
   protocol. The final image is read from the PFM pbrt writes when it exits.

Punk Ray's pbrt is pbrt-v4 `20e41fd` plus the commits in `patches/` (branch `punkray` in
`src/pbrt-v4`). Among them: pbrt exits when its parent process dies, its RGB film can record
and stream depth, per-pixel prim/instance ids (selection) and coverage (alpha) for the
viewport, triangle meshes can deform over the shutter (deformation motion blur), and instances
and meshes take N motion keys (curved motion blur), and animated transforms with a reflection
interpolate correctly (moving cameras), area and point lights take USD light shaping (cone,
focus, IES), and the volpath integrator does light linking and shadow linking, and lights
behave like USD's reference renderer (distant lights with an angular size, emitters hidden
from the camera and casting no shadows, textured rect lights).

Lights are checked against Typhoon, USD's reference renderer: 326 of the 328 frames of its
UsdLux regression suite match within 5%, and the other two (a tight 10-degree cone) agree
within 2.5% at high sample counts; the published references are 16 spp (`tests/typhoon/`).

## Build

```bash
scripts/build.sh                 # pbrt + Houdini flavor, into ./install/houdini
BLENDER=1 USD_SOURCE=... TBB_INCLUDE=... scripts/build.sh   # also the Blender flavor
GPU=1 scripts/build.sh           # also punkray-hip (AMD GPUs, ROCm + HIPRT 3.2)
CUDA=1 scripts/build.sh          # also punkray-cuda (NVIDIA GPUs, CUDA 13 + OptiX 9.0)
```

GPU rendering (`pbrt:device` gpu) needs `punkray-hip`, built against ROCm (HIP 7) and HIPRT 3.2
for the cards in `GPU_TARGETS` (default `gfx1151`, the Radeon 8060S). It renders with pbrt's
wavefront integrator on the GPU and matches the CPU wavefront integrator on the test scenes.
On NVIDIA cards `punkray-cuda` does the same, with OptiX finding triangles (CUDA 13, OptiX 9.0
headers from github.com/NVIDIA/optix-dev, driver 570 or newer; `CUDA_ARCH`, e.g. `sm_86`, when
the build machine has no NVIDIA GPU). RTX 50 and RTX PRO Blackwell cards (`CUDA_ARCH=sm_120`)
need CUDA 13.3.1. It matches the CPU wavefront integrator on the test scenes on a Tesla T4, an RTX 5060 Ti,
an RTX 5090 and an RTX PRO 6000 Blackwell.

The Houdini flavor builds against `$HFS` (default `/opt/hfs22.0.508`). The Blender flavor builds
against Blender's `libusd_ms.so` with OpenUSD v26.08 source headers and the generated
`pxr.h` in `third_party/usd-blender-generated`. Details and gotchas are in
[docs/BUILD_NOTES.md](docs/BUILD_NOTES.md).

## Use

- **Houdini:** put a `dso/usd_plugins/plugInfo.json` that includes the install dir on
  `HOUDINI_PATH` (Houdini ignores `PXR_PLUGINPATH_NAME` set from a package), then pick
  **Punk Ray** in the LOP viewport's renderer menu. Put the install dir itself on `HOUDINI_PATH`
  too: its `soho/parameters/HdPunkRayRendererPlugin_*.ds` add a **Punk Ray** tab to the Render
  Settings LOP (`pbrt:*` attributes on the RenderSettings prim, used by the viewport and husk)
  and its settings to the viewport's display options; `UsdRenderers.json` names it in the
  renderer menu.
  Nodes made before an update keep the parameters they had: the shelf tool **Update Punk Ray
  Parameters** (shelf Punk Ray, from `toolbar/`) gives the Render Settings, light, camera and Render
  Geometry Settings LOPs of the current network the new ones; values stay. Ctrl-click: only the
  selected nodes.
- **Blender 5.3:** install `blender/hydra_punkray` as an add-on (its `plugin` folder points at
  the Blender build) and choose **Punk Ray** as the render engine.

Render settings: `pbrt:pixelSamples`, `pbrt:maxDepth`, `pbrt:maxDiffuse`, `pbrt:maxReflection`,
`pbrt:maxRefraction`, `pbrt:maxVolume`, `pbrt:maxSSS` (limits per bounce type, counted as Karma does:
0 = direct light only, 1.5 = half the paths 1 and half 2, -1 = no limit, the default; light through
translucent sheets counts as SSS), `pbrt:useKarmaLimits` (take them from the scene's
`karma:object:*limit` settings, or Karma's defaults; off by default; a `pbrt:max*` wins, `pbrt:maxDepth`
grows to fit while it is at its default, 5, limits on single objects are followed too; see below), `pbrt:integrator`, `pbrt:sampler`,
`pbrt:threads`, `pbrt:regularize`, `pbrt:accelerator` (`embree`, default: Intel Embree finds the CPU's ray hits, 1.3-1.4x faster on large meshes; or `bvh`: pbrt's own, the same hits within rounding; the GPU always uses HIPRT), `pbrt:roundCurves` (with `embree`: curves are round tubes instead of pbrt's ribbons facing each ray; the same shading, shadows and occlusion between strands follow the tubes; slower to trace), `pbrt:guiding` (path guiding with Open PGL: `off` (default),
`surface`, `volume` or `both`; CPU volpath only, the GPU renders unguided; less noise where light
arrives through small openings or into fog, ~1.5x the time per sample; the field is kept across
camera moves and edits, and in checkpoints), `pbrt:guidingTrainingSamples` (128),
`pbrt:guidingProbability` (0.5), `pbrt:depthOfField` (default on),
`pbrt:motionBlur` (default on),
`pbrt:xformSamples` / `pbrt:geoSamples` (motion keys over the shutter, default 2); all three can be
set per object too, as constant primvars of the same name (on the Render Geometry Settings LOP's
Punk Ray tab; `pbrt_motionBlur` and so on as SOP attributes) or with Karma's `karma:object:mblur`,
`xformsamples` and `geosamples`: an object can stand still in a blurred scene, or blur alone with
the render setting off,
`pbrt:subdivLevel` (uniform subdivision of catmullClark/loop meshes, default 2, 0 = off),
`enableExposureCompensation` (apply the camera's exposure, default on),
`pbrt:volumeDensity` (1), `pbrt:volumeAlbedo` (0.9), `pbrt:volumeTemperatureScale` (0: no emission),
`pbrt:fireLights` (pyro fire sampled as a light, default on),
`pbrt:displacement` (true displacement, default on), `pbrt:dicingRate` (displaced triangle edge
length in pixels, default 2), `pbrt:dicingMaxTriangles` (per displaced mesh, default 20M),
`pbrt:dicingCameraTolerance` (how far the camera moves before displaced meshes are diced again,
default 0.25; 0 = at every camera change), `pbrt:dicingCamera` (a camera prim whose view dices
displaced meshes in the viewport and in husk, so tumbling never dices again; empty: the render
camera; Karma's `karma:global:dicingcamera` is read when it is empty), `pbrt:freezeDicing`
(displaced meshes keep their current dicing while the camera moves, e.g. to tumble while placing
lights; default off),
`pbrt:energyConservation` (on: rough glass and metal keep the light that bounces more than once inside
the rough surface; off: the darker look before patch 231, for shows in progress; works only with
`pbrt:layering` `standard`, the exact and albedo layers always keep that light),
`pbrt:materialPreview` (render materials' UsdPreviewSurface instead of their MaterialX or Karma
Material Builder graph, to compare; default off), `pbrt:exportPath`,
`pbrt:device` (`cpu` or `gpu`: `punkray-cuda` with an NVIDIA GPU, else `punkray-hip` with an
AMD GPU, next to `pbrt`; `PUNKRAY_GPU_BACKEND=cuda|hip` allows only one; wavefront integrator, so
`pbrt:integrator` doesn't apply; falls back to the CPU with one warning without either and its
GPU), `pbrt:gpuDevice` (-1: automatic, prefers a discrete GPU),
`pbrt:denoise` (OpenImageDenoise on the finished image, with albedo and normal from the first
hit; default off; the viewport shows the noisy image while it refines; refraction through
glass gets blurred, since the guides come from the glass surface; lamps and backgrounds seen
directly or through mirrors and clear glass stay as rendered, except where they are noisy and even),
`pbrt:splatIntensity` (multiplies Gaussian splat radiance, default 1).

Material layers: `pbrt:layering` sets how light gets through the layers of MaterialX materials
(coat, fuzz, paint, metal). `exact` (default) follows the light through every layer, for OpenPBR,
Standard Surface, glTF and LAMA shaders and graphs of BSDF nodes. `standard` is the fast built-in
material, the default until 2026-12-30: a scene of 29 test materials takes 2.3x (CPU) to 2.5x (AMD
GPU) as long with `exact`, and coats, fuzz and sheen look different. `albedo` only dims each layer by
those above it: a preview (1.5-2x) that can be much too bright. A material can choose for itself with
an input `pbrt:layering`. A material the layers can't express uses the standard one, and the log says
why.

Adaptive sampling: with `pbrt:adaptiveSampling` (default off) the samples go where the noise is.
`pbrt:pixelSamples` becomes the average over the image; every pixel gets `pbrt:adaptiveMinSamples`
(32) and at most 4 times the average, rounded up to a power of two (no such limit with a checkpoint).
It works with `volpath`, the CPU wavefront and on the GPU; path guiding, path caches, bakes and the other
integrators sample uniformly and say so.

Render limits and checkpoints (batch renders: husk, not the viewport): `pbrt:timeLimit`
(seconds) and `pbrt:cpuHoursLimit` (pbrt's process CPU time, all threads) stop the render
before the next pass would go past them; `pbrt:pixelSamples` stays the sample limit. The image
and AOVs are written at the samples reached. With `pbrt:checkpoint` (a path; `$F`, `$F4`: the
frame) the render also saves its state there when it stops and every `pbrt:checkpointInterval`
(300 s). A later render of the same frame with higher limits continues from it
(`pbrt:resume`, default on) instead of starting over, so a 30-minute preview can be carried on to
finals. The limits count over every session of the frame. Continuing gives exactly the image a
single render to the same samples gives. A checkpoint from a changed scene, image size or AOV
set is not used: the render starts over and says so (log, husk's problem list, the EXR's
`punkray:limits`). The scene is compared by its exported pbrt text and the contents of the
files the delegate writes; textures elsewhere count by path, so a texture changed in place
isn't noticed. A checkpoint holds the film's sums: about 60-150 bytes per pixel (1080p:
120-300 MB, more with AOVs). Every integrator and the GPU take limits except
`sppm` and `mlt`, which ignore them.

Path caches (batch renders): `pbrt:recordPaths` (a path; `$F`, `$F4`: the frame) writes the
render's camera paths instead of an image. Any light rig can be gathered from that file
afterwards, without rendering again: [docs/PATH_CACHE.md](docs/PATH_CACHE.md). About 70-130 bytes
per sample.

Environment: `PUNKRAY_EXECUTABLE`, `PUNKRAY_TMPDIR`, `PUNKRAY_KEEP_TMP=1`,
`PUNKRAY_DEVICE=cpu|gpu` (overrides `pbrt:device`), `PUNKRAY_OIDN_DEVICE=cpu|hip|default`
(where the denoiser runs; default: OIDN's choice, a supported GPU first), `PUNKRAY_HIPRT_CACHE` (HIPRT's compiled
kernels, default `~/.cache/punkray/hiprt`), `PUNKRAY_HIPRT=0` (GPU traversal without HIPRT),
`PUNKRAY_HIPRT_COMPACT=0` (HIPRT geometries keep their build's spare space; default compacted),
`PUNKRAY_HIPRT_SLICES` (parts of the shutter that fast deforming meshes are traced in on AMD GPUs, up to 32; 0: off;
default: from their motion),
`PUNKRAY_PRODUCT_CACHE` (where renders keep their expensive build results, diced meshes, large
BVHs, HIPRT geometries and dome images, so the next render of the same geometry skips those
builds; default `~/.cache/punkray/products`, `0` turns it off), `PUNKRAY_PRODUCT_CACHE_GB`
(its size cap, default 20; the least recently used go first),
`PUNKRAY_DEBUG=1` (prints AOV bindings and mesh primvars), `PUNKRAY_REVERSED_DEPTH=0/1`
(Houdini's Vulkan viewport expects reversed depth, the default in the Houdini build),
`PUNKRAY_PERSISTENT=0` (start a new pbrt for every render instead of keeping it between
camera moves), `PUNKRAY_WARM_SPARE=0` (GPU: don't keep a second pbrt started and waiting),
`PUNKRAY_SCENE_API=0` (write each render's scene as a .pbrt file for pbrt to read instead of
sending it through the scene API; also what `PUNKRAY_PERSISTENT=0` does),
`PUNKRAY_WORLD_IN_PLACE=0` (start a new pbrt when the scene changes, instead of
rebuilding it in the running one), `PUNKRAY_TEXTURE_CACHE_MB` (pbrt keeps image textures
between scene changes while their file is unchanged, up to this many MB, default a quarter
of the RAM; 0 keeps none), `PUNKRAY_TILED_TEXTURES` (on the CPU, image textures are
written once as tile files and memory-mapped after that: later renders, sessions and husk
frames load them in milliseconds and keep only what rays touch; the directory, default
`~/.cache/punkray/tiles`, or 0 for off; `PUNKRAY_TILED_TEXTURES_MB` caps it, default 20480),
`PUNKRAY_CONVERTED_IMAGES` (where dome maps in pbrt's equal-area form are kept, and in Houdini
converted `.tx`, TIFF and `.rat` textures; default `~/.cache/punkray/converted`, no cap: an 8k sky
is 220 MB), `PUNKRAY_BVH_QUALITY` (GPU: HIPRT's builder, `fast`, `balanced` (default) or `quality`), `PUNKRAY_TIMING=1` (prints each render's phases to stderr: scene
text, sent, pbrt's commit, first pixels), `PUNKRAY_IN_PROCESS=1` (pbrt runs inside the host
process as `libpunkray.so`, next to `punkray`, or the path given, instead of as a child
process: for render servers, not for an artist's application; ignored inside Houdini's).

## Supported

Meshes (catmullClark/loop subdivision with OpenSubdiv, creases, holes), implicit shapes,
3D Gaussian splat captures (`UsdVolParticleField3DGaussianSplat`: semi-transparent emitters that
occlude and shadow CG and show in its reflections; they don't receive CG light),
basis curves (bspline, bezier, catmullRom, linear; tubes or ribbons), points (spheres; with
an emissive material a light per point, with per-point colour or temperature and motion blur),
point instancers, volumes (OpenVDB fields as a pbrt NanoVDB medium); UsdPreviewSurface and MaterialX standard_surface /
open_pbr_surface (mapped to pbrt conductor, dielectric or coateddiffuse; thin-walled subsurface lets
light through as MaterialX says, for leaves and paper) with image textures
(exr, png, hdr, pfm, jpg, tga; UDIM sets as `<UDIM>`, `<UVTILE>` or `%(UDIM)d`, with the
node's fallback where a tile is missing; in Houdini also `.tx`, TIFF and `.rat`, converted
with Houdini's image library, and `op:` paths to COP nodes, updating live when the COP changes);
distant, sphere, rect, disk, cylinder and dome lights, light shaping (cone, focus, IES
profiles) on sphere, rect and disk lights, light linking and shadow linking; perspective and orthographic cameras,
depth of field from the camera's fStop and focusDistance (thin lens), camera exposure
(exposure, exposure:iso/time/fStop/responsivity, matching Typhoon), transform motion blur
over the camera shutter (meshes and point instances) and deformation blur for meshes whose
points are time-sampled, with N keys for curved motion, and camera motion (two keys);
color, depth, primId and instanceId AOVs (viewport selection, including point instances).
Render vars (husk, Render Var LOPs): first-hit P, N, Ng, albedo, uv, depth; light-path
AOVs (`C<RD>.*L`, `C<R[GS]>.*L`, ... or `punkray:diffuse`, `punkray:specularDirect`, ...; `CD.*L` and
`C[GS].*L`, or `punkray:anyDiffuse` and `punkray:anySpecular`, take reflected and transmitted light together); and
light groups: give lights a group (`pbrt:lightGroup` on the light's pbrt tab, or Karma's LPE
Tag; emissive objects through the `pbrt:lightGroup` primvar) and ask for `C.*<L.'key'>` (or
`punkray:lightgroup:key`), a group's share of a light-path AOV with `C<RD>.*<L.'key'>`, and
the rest with `punkray:lightgroupOther`. The groups sum to the beauty, so a group's AOV can be
scaled in comp to change that light's intensity exactly; a colour tint in comp is an RGB
approximation of re-rendering with a coloured light (the render is spectral). With denoising
on, every color AOV (light-path and light-group) is denoised too, with the beauty's albedo and
normal guides; lamps and backgrounds seen directly stay as rendered in them too, so the denoised
groups sum closely to the denoised beauty (each group's bounced light is still denoised on its own). Data AOVs (P, N, albedo, uv,
depth, ids) stay raw.
The render var `punkray:limitLoss` (raw) is the light that the limits per bounce type (`pbrt:maxDiffuse`
and so on) removed: the beauty plus it is the render without limits. Asking for it costs what that
render costs, so it is for checking a setup, not for production. Not in path caches.
Without a dome light the background is transparent, so the host's viewport background shows.
A dome with `visibleInPrimaryRay` off (or Karma's Render Light Geometry off, `karma:light:renderlightgeo`) lights
the scene but the camera doesn't see it: the background is transparent then too, and the colour's alpha is the
coverage. The coverage AOV (`Af`) is the geometry's coverage whatever the lights are.
The working color space is ACEScg: material and light colors are read as ACEScg and the image
is ACEScg, so use an ACEScg OCIO config in Houdini (Houdini 22's default config is linear
Rec.709; `$HFS/packages/ocio/cg-config-*.ocio` is ACEScg) and set Blender files' working space
to ACEScg. Textures are read in their own color space (file metadata or the shader's, else
sRGB/Rec.709 primaries) and converted, as Karma does.
Lights with a color temperature emit a real black-body spectrum (times their color), so film
and camera-sensor renders see true tungsten or daylight; under ACEScg (white D60) a 6500 K light
reads slightly blue, where Karma adapts it to white (`pbrt:spectrum` = `rgb` gives the RGB
version). `pbrt:realBrightness` (off by default) also gives such a light the brightness of a real
glowing body that hot, in cd/m2, times intensity and exposure and without `normalize`; use it with
the camera's ISO, shutter and f-stop. Other lights stay RGB, which only matches a real light for
the CIE observer: for film
or sensor renders, light with color temperatures. Lights and cameras can also work in
nanometers: `pbrt:spectrum` band / blackbody on lights, `pbrt:sensor` bands on cameras (e.g. infrared false color, 360-1100 nm); in Houdini they are
on the pbrt tab of Light and Camera LOPs. For infrared, a material's diffuse reflectance above
the red edge can be set with a float shader input `pbrt:irReflectance` (or per object with a
constant primvar `pbrt_irReflectance`, e.g. a detail attribute in SOPs): foliage at about 0.6
glows as on infrared film. In Houdini, MaterialX standard/OpenPBR surface and USD Preview
Surface nodes get a "pbrt" folder with an Infrared Reflectance checkbox (new nodes; for existing
ones run `punkray_houdini.add_material_parms(hou.selectedNodes())` in the Python shell), and the
Render Geometry Settings LOP has it per object. See `docs/images/infrared.png`.
Real lenses: a camera attribute `pbrt:lensFile` (a pbrt lens file) renders through that lens
with pbrt's realistic camera: the camera's fStop (pbrt finds the stop size for it) and
focusDistance, the film size from its horizontal aperture, brightness normalized to a pinhole
at the film centre (exposure stays USD's), so vignetting, distortion and bokeh are the lens's.
The lens sets the focal length (USD's focalLength is ignored; pbrt warns past 5%), and the scene
must be in meters. As USD specifies, focal length and apertures are in tenths of a scene unit
(a 50 mm lens on 36 x 24 mm film is 0.5 / 0.36 / 0.24 in a meters scene; the thin lens too). `pbrt:apertureShape`: circular, pentagon, star, square, gaussian or an image.
Lens files can carry dispersion (Abbe or Sellmeier per glass), even aspheric surfaces and
internal-focus tables (format in `docs/BUILD_NOTES.md`); `tools/lens/prescription2pbrt.py`
converts a patent/book table or a Zemax `.zmx` file, with a glass catalogue
(`tools/lens/glass.json`). Houdini: the Camera LOP's pbrt tab; Blender can't author it.
Film: `pbrt:sensor` film with `pbrt:filmStock` (a stock in `data/film`) and `pbrt:filmExposure`
(stops) renders each emulsion layer's exposure from the scene spectrum (0.18 = mid grey).
`tools/filmsim/filmsim.py` develops that (halation, MTF, characteristic curves, grain, dyes,
printing, projection) into ACEScg; `tools/filmsim/make_ocio.py` writes `punkray-film.ocio` whose
views show the look live in the viewport (no grain/halation/MTF there). The film sits behind a
lens and UV filter that cuts at `pbrt:filmUvCut` nm (410; 0 = none): without it saturated reds
turn magenta, as film sees violet the eye doesn't. Only synthetic stocks
ship for now (`data/film/README.md`).
Real cameras: `pbrt:sensor` can also be one of pbrt's published camera curves (`canon_eos_5d_mkii`,
Nikon D850, Sony A7 III, ...) or `table` with `pbrt:sensorFile` (a `wavelength_nm,r,g,b` CSV such as
the spectral rig exports; `# exposure_k:` scales to raw digital numbers); `pbrt:rawSensor` writes
camera-native RGB as in the raw file. `pbrt:whiteBalance` (kelvin, 0 = off)
and `pbrt:tint` (above 0: more magenta) set the light that comes out neutral, for these cameras and
the standard one: a grey card under that light is grey. `tools/camera/compare_raw.py` checks a ColorChecker render
against a raw photo (or the curves' prediction).
Measured materials: a shader input `pbrt:reflectanceSpectrum` (a `wavelength_nm,reflectance` CSV),
or a constant primvar of that name (`pbrt_reflectanceSpectrum` from SOPs/Blender) per object,
replaces the base colour with that spectrum.
Normal maps: an image through MaterialX's `normalmap` (with its scale) or into UsdPreviewSurface's
`normal`, on the CPU and the GPU, read at full resolution. Bump maps (`bump`, `heighttonormal`) and
node graphs into normals work too; heights are in scene units along the normal, as in Karma. One
normal serves the whole material: a coat normal of its own is reported.
Filtered normal maps: `inputs:pbrt:filterNormals = 1` on the surface shader (Houdini: "Filter Normal Map" in the shader's
Punk Ray folder) turns bumps smaller than a pixel into roughness, off by default. Highlights on finely bumped surfaces far
away get much less noisy, and light seen at a low angle is closer to that of real bumps than with the map read at points
(which loses up to a quarter of it). For even bumps (skin, hammered metal); not for flat parts with edges, such as tiles:
from afar their reflections blur, and Punk Ray warns. Normal map images only, not bump maps or node graphs. How far it is
from real geometry: `tests/normalfilter/geometry.py`.
Node graphs: MaterialX graphs (ramps, noise, math, images, primvars and nodes built from them in the
standard library) drive colour, roughness and the other inputs that can vary, on the CPU and the GPU.
Images placed by `place2d` or `UsdTransform2d`, with clamp, mirror or constant wrap modes, work too.
Images inside a graph are read unfiltered (more noise at a distance, the same average). A graph of
constants also works on inputs that only take a constant, such as IOR. Graphs also drive
emission and opacity. An opacity graph on a surface that emits light, or on a material other than
the layered one, is reported and the input's value used. On the GPU an opacity graph isn't seen by
subsurface scattering or the occlusion AOV. Reported instead: graphs that read an image's alpha.
The nodes: of the 782 pattern nodes Karma offers in a material (MaterialX's libraries, Houdini's own
`hmtlx*` nodes and Karma's `kma_*`), 778 work, on the CPU and the GPU. Among them:
colour correction and colour-space nodes, blends and compositing, logic, hex-tiled images and normal
maps (also Karma's own and its triplanar hex tiling), flakes, the view direction and facing ratio,
tangents, Houdini's ramps, the frame and the time (as of the material's last change), the
`transform*` nodes between spaces, derivatives (`kma_stderiv_*`, `kma_deriv_2d_*`, height to normal
into a colour), and of Karma's own: Karma Ramp (linear, constant, Catmull-Rom and monotone cubic
keys), Tangent Rotate, Melanin, the OCIO transform between linear Rec.709 and scene-linear, the
distances of the 3D Voronoi noise, room maps (`kma_roommap`, `kma_room_multimap`), the ray switch
(`kma_rayswitch_*`) and ray import (`kma_rayimport_*`, which gives its `in` value: rays carry
nothing). Nodes that send rays of their own from the shading point: `kma_ao` and MaterialX's
`ambientocclusion`, `kma_distance`, `kma_curvature` and `kma_roundededge` (every surface counts:
trace sets and the rounded edge's scope aren't read; the scene is traced at shutter open; a
graph met by such a ray sends none itself). Nodes Karma builds from other nodes are compiled from Karma's own graphs
(`$HFS/houdini/karmaNodeGraphs.json`). Two give the same kind
of pattern with other cells, because Karma's random numbers for them are built in: the 2D Voronoi
noise and Karma Hex Tiling (colour; its seed does nothing). Where Karma leaves MaterialX, Punk Ray
follows MaterialX: `dodge`, `max` of two color4 and `atan2` of vectors. Object-space normals are
the mesh's `normals` (the world normal where it has none); the object-space position is the `rest`
primvar, then `Pref`, then the points (prims without points: the hit in the prim's own space;
not for their instances or under motion blur); emission can't read tangents. Limits: derivatives
are differences across the pixel's footprint; room maps take position, tangent and bitangent in
world space, have no slices (images in graphs carry no alpha) and their `texcoord` output is 0;
on the CPU path tracer a ray switch into opacity reads "camera"; the hex-tiled normal map works
in tangent space only. Not there
yet, and reported when used: `blackbody` (it waits for a physically tested one), Bezier, B-spline
and Hermite ramp keys, the Voronoi noise's other metrics and its point outputs, other OCIO
transforms, matrix values other than constants (`kma_rayimport_mat*`), `kma_light_projection`
(a light filter's node) and `kma_physicallens` (a lens shader).
True displacement: a material's displacement (MaterialX `displacement` node or UsdPreviewSurface
`displacement`, driven by an image with constant scale/offset) displaces meshes with uvs, diced
in screen space (`docs/images/displacement.png`: Punk Ray left, Karma right). Vector displacement
(MaterialX `displacement` node of type vector3, an image in tangent space (dPdu, dPdv, N), as
Karma) works the same way (`docs/images/vector_displacement.png`), and so do procedural
MaterialX graphs: noise, fractal, cell and worley noise, math, position/normal/uv, images and
nodes built from them in the MaterialX standard library, with the same noise as Karma
(`docs/images/procedural_displacement.png`). Graphs can read primvars (`geompropvalue`,
`geomcolor`; constant, vertex, uniform, face-varying), so one material can displace each mesh
differently, and deforming displaced meshes are motion blurred. Dicing can be set per object with
constant primvars `pbrt:dicingRate` (pixels, overrides the render setting; `pbrt_dicingRate` as a
SOP attribute), Karma's `karma:object:dicingquality` (divides the rate: 2 = twice as fine) and
`pbrt:dicingMaxTriangles`; the Render Geometry Settings LOP has them on its pbrt tab.
Limits per object: the primvars `pbrt:maxDiffuse`, `pbrt:maxReflection`, `pbrt:maxRefraction`,
`pbrt:maxVolume` and `pbrt:maxSSS` (Render Geometry Settings LOP, Punk Ray tab; `pbrt_maxDiffuse` and so
on as SOP attributes) override the render settings, and so do Karma's `karma:object:*limit` with
`pbrt:useKarmaLimits` on. As in Karma, the first object a camera path hits, also a mirror or a pane of
glass, or smoke it scatters in, sets the limits for the whole path: an object's limit says how much light
arrives where the camera sees it, not what it passes on to its neighbours.
Texture baking: Houdini's Karma Bake LOP works with Punk Ray (render its settings with husk
`-R HdPunkRayRendererPlugin`): the low res mesh's outgoing light, lighting-only (diffuse) passes
normals/positions, ambient occlusion and coverage are baked into its uv space, one image per
UDIM tile, on the CPU or GPU, with the LOP's edge padding and normal-map ranges. So far the
"single" mode (baking the mesh itself) and high-to-low ("trace", optionally with a cage):
tangent-space normals (MikkTSpace), displacement and vector displacement maps and the high
mesh's lighting baked onto the low mesh. Cavity, curvature, thickness and shader exports come
later.
Shading from simulation data: Karma's Point Read node (Karma Material Builder) works in Punk Ray
as in Karma (nearest points of a `.bgeo`/`.pc` file around the shading position, with its falloff
and blend modes; Houdini only), and Punk Ray's own **Punk Ray VDB Sample** node reads a `.vdb` at
the shading position in one of two modes: *volume* samples a grid (float or vector, nearest or
trilinear), e.g. a surface coloured by a fluid's temperature; *points* reads VDB points with
Point Read's lookup (falloff, blend modes, a default where no point is near). VDB points need no
tree build, so they suit large point counts. Both work in object space (moving with the prim) or
world space, on the CPU and GPU. Karma can't render the VDB Sample node (Karma samples volumes
only in VEX and doesn't read VDB points).
Curves can be rendered as real tube meshes (`pbrt:curveTessellate`, on the Render Geometry
Settings LOP's pbrt tab; `pbrt:curveSides` / `pbrt:curveSteps` set the tessellation): round tubes,
or flat strips for curves with normals, with true thickness and self-shadowing up close. Curves
whose material has displacement always become tubes and displace like meshes (u around, v along
the curve); their primvars carry over.
Nested dielectrics (water in a glass, ice in the water): Karma's Dielectric Priority
(`karma:object:dielectricpriority`, on the Render Geometry Settings LOP's Karma tab; or
`pbrt:dielectricPriority`) works as in Karma: 0 is the highest priority, and where closed
glass/water objects overlap, the one with the highest priority owns the overlap. The surface of
the other one is skipped there, and the visible interface refracts by the ratio of the two IORs,
so the water can be modelled to overlap the glass wall instead of matching it exactly. Once any
object in the scene has a priority, every glass-like (dielectric) object without one counts as
0; scenes without any behave as before. A water material's interior colour (OpenPBR or
standard_surface transmission colour with a depth) is the medium inside the water only.
Not yet: volume materials other than the Karma pyro shader,
in-memory Houdini volumes (write VDBs to disk).

`punkray:rawBeauty` (raw) is the image as rendered, never denoised: the light-path passes sum to it. `punkray:residual`
(raw) is what they leave of it: black, unless light was missed (or the integrator doesn't sort its paths, as BDPT).

Any other light path expression works too (up to 16 per render), in the usual notation: `C` the camera; a
vertex `<RD>`, `<TG>`, `<R[GS]>`, `<.D>`, `V` (type R, T or V, then scattering D, G or S), or a letter alone;
the end `L` (lights and the sky), `O` (emission, also lights that are seen) or `B` (the sky alone);
`.` any vertex, `[...]` one of, `[^...]` none of, `(a|b)`, `*`, `+`, `?`, `{n,m}`. Layers have labels:
`<R.'coat'>`, `<R.'sheen'>`, `<R.'base'>`; `<T.'sss'>` is light into a
surface that scatters it inside (or through a thin leaf). Your own labels work the same way (up to 4 in a render's
expressions): `string inputs:pbrt:aov = "varnish"` on a MaterialX BSDF node gives `<R.'varnish'>`, and the primvar
`pbrt:aov = "smoke"` on a volume gives `<V.'smoke'>` for its scattering and `<O.'smoke'>` for its glow. A layer with a label
of its own stays in the ordinary passes (`coat.varnish`: a coat there), but in expressions goes by its label alone.
Light groups go on the light: `<L.'key'>`. `unoccluded;` in front
gives sampled lights without their shadows: `unoccluded;C<RD>L` (the sky's noise in the whole render
changes a little with it, not the result). Examples:
`CDS+L` caustics, `C<TS>+<RD>.*L` diffuse surfaces seen through glass, `C<R.'coat'>.*L` the coat. A wrong
expression is reported with the character where it goes wrong. As in Karma's own render vars, `C<RG>.*L` and the
other short forms with a `G` alone take mirrors too; everywhere else `G` and `S` are apart.
The coat, the sheen and the specular under them are also there as `punkray:coat`, `punkray:sheen` and
`punkray:baseSpecular` (each also `...Direct`, `...Indirect`); they add up to `punkray:specular`.

**Passes of what is behind glass.** `punkray:through:<pass>` (raw; `P`, `N`, `Ng`, `albedo`, `uv` or `depth`) holds the first
surface behind windows, water and other glass instead of the glass itself, refracted into place and blurred by rough glass.
`punkray:throughWeighted:<pass>` is the same times what the glass lets through: Fresnel losses, tint and absorption, as if the
objects behind glowed with that value. What the glass only reflects isn't in them; `pbrt:throughMirrors` (render setting) follows
mirrors and mirror-like reflections too. A material with `inputs:pbrt:transmitAovs = 0` on its surface shader stops them: they show
that glass itself. Edges against an empty background aren't premultiplied in `punkray:through:`; use the weighted
ones or the alpha there. Splats aren't in these passes.

## Troubleshooting

**The viewport crashes, freezes or goes black when you move the camera.** Since the 2026-11-30
update the delegate keeps pbrt running between renders. A change that only moves the camera
reuses the scene pbrt has already loaded, so the image comes back in about 0.2 s instead of
over a second. Two crashes in this were found and fixed before it was released, both on the
first few camera moves:

- *Scenes with spheres (or other analytic shapes) or point instancers*, on any device: pbrt
  freed the transforms of those shapes after the first render, so the next camera move read
  freed memory. The GPU faulted on the first move. Scenes made only of meshes weren't
  affected, which is why the mesh-only tests missed it.
- *CPU wavefront integrator*, any scene: the third camera move read the previous move's film
  after it had been freed, and pbrt crashed.

If you see this on a build from before the fix, or a new case of it, set
`PUNKRAY_PERSISTENT=0` before starting Houdini or Blender. Each render then starts a new pbrt as
before: slower camera moves, but the crash can't happen. When you report it, say which device
and integrator you used and whether the scene has spheres, instancers or displacement, and
include the terminal output. `tests/restart/camera_moves.py` checks this outside the viewport:
it moves the camera 12 times in a kept pbrt on the CPU, CPU wavefront and GPU and compares each
image with a fresh render.

Displaced meshes are re-diced for the camera, so scenes with them still start a new render on
every camera move. That's expected: they don't get the faster camera moves.

## Tests

`tests/`: hython and Blender render scripts and a test scene. `tests/viewport/vp_test.py`
drives a live Solaris viewport and flipbooks it (see the Tests section of the build notes for
running it in a headless compositor). `tests/textures/run.sh` checks UDIM sets (against Karma), tile files and `.tx`/TIFF conversion.
`tests/restart/camera_moves.py` checks the persistent
pbrt's camera-only fast path (no Houdini needed); `tests/restart/restart_timing.py` times camera
moves through Hydra.
`tests/soak/soak.py` is a long live session through Hydra (hython, no GUI): seeded random
edits of every kind (lights, materials, transforms, deformation, curves, instancers, camera,
visibility, prims added and removed, settings, edits during a render), each rendered to the end,
with pbrt's memory logged and a cold render of the same stage compared every `SOAK_CHECK` edits
(`SOAK_SABOTAGE=1` checks that the comparison fails when it should).
`tests/viewport/vp_edits.py` scrubs light, material, transform and deformation edits through a
live Solaris viewport; its flipbook of the last frame is compared with a session opened at that
frame.

## Third-party code

`third_party/cycles_ies`: the IES profile parser from Cycles (Apache-2.0, Blender
Foundation), as vendored in OpenUSD.

## License

Apache-2.0 (see `LICENSE`); attributions in `NOTICE`. Based on pbrt-v4 (Apache-2.0, Matt
Pharr, Wenzel Jakob and Greg Humphreys); every modified pbrt file says so in its header. Parts
of the render buffer, instancer and implicit-surface plugin are adapted from OpenUSD's
hdEmbree (Tomorrow Open Source Technology License 1.0, Pixar), and
`third_party/usd-blender-generated/pxr/pxr.h` is generated from OpenUSD; see
`third_party/openusd/LICENSE.txt`.
