# Punk Ray: pbrt-v4 as a Hydra render delegate (Houdini 22 + Blender 5.3)

Built 2026-11-22 by Claude. CPU only (pbrt-v4 has no ROCm/HIP backend; its GPU path is CUDA/OptiX).

There was no existing open-source pbrt Hydra delegate (searched the web and GitHub for
Punk Ray / "pbrt hydra" / "pbrt usd delegate"), so `Punk Ray/` is new code. It borrows small
pieces (render buffer, instancer, implicit-surface scene index plugin) from USD's hdEmbree.

## Use it

- **Houdini Solaris:** pick **pbrt** in the LOP viewport's renderer menu.
  Package: `~/dev/houdini_packages/hdpbrt_pkg/hdpbrt.json` (listed in HOUDINI_PACKAGE_DIR in
  `~/.config/environment.d/houdini.conf`). Turn it on/off with `hdelegate pbrt` / the
  Render Delegates shelf tool, then restart Houdini.
- **rez:** `rez env houdini-22 hdpbrt -- houdini` (package in `~/dev/rez_packages/hdpbrt/0.1.0`).
- **Blender 5.3:** Preferences > Add-ons > enable **Hydra pbrt render engine**, then choose
  **Hydra pbrt** as the render engine. Settings are in Render Properties > pbrt.
  The add-on is a symlink in `~/.config/blender/5.3/scripts/addons/hydra_punkray`.
  It only works in Blender 5.3 (the build is tied to Blender's USD 26.08).
- **Render settings** (Houdini: Render Settings LOP custom attributes or viewport delegate
  options; Blender: the add-on panel): `pbrt:pixelSamples` (256), `pbrt:maxDepth` (5),
  `pbrt:integrator` (volpath), `pbrt:sampler` (zsobol), `pbrt:threads` (0 = all but two),
  `pbrt:regularize`, `pbrt:denoise` (false; OpenImageDenoise), `pbrt:splatIntensity` (1), `pbrt:timeLimit` (0), `pbrt:cpuHoursLimit` (0), `pbrt:checkpoint` (none), `pbrt:resume` (true), `pbrt:checkpointInterval` (300), `pbrt:depthOfField` (true), `pbrt:motionBlur` (true), `pbrt:xformSamples` (2), `pbrt:geoSamples` (2),
  `pbrt:exportPath` (also write the .pbrt scene there).
- **Husk:** not testable here: the Apprentice licence refuses third-party delegates in husk.

## How it works

The delegate does not link pbrt. Linking pbrt-v4 in-process was rejected because pbrt is
built around process-wide state (`Options`, a global thread pool, global buffer caches and
`Triangle::allMeshes` that only grow, image caches) and calls `exit()` on any scene error,
which would kill Houdini/Blender.

Instead:
1. Prims sync into a light copy of the scene. Each mesh is triangulated (`HdMeshUtil`) and
   written to a binary PLY in a temp dir as soon as it syncs (only changed meshes are
   rewritten). Face-varying normals/UVs are unwelded; indexed primvars are expanded.
2. When the scene, camera, settings or viewport size changes, the render pass writes a
   `.pbrt` scene that references the PLYs, kills the running pbrt, and starts
   `pbrt --display-server 127.0.0.1:<port> scene.pbrt` (restarts are debounced to 100 ms
   while tumbling).
3. pbrt streams its progressive image (waves of 1, 2, 4, ... 64 spp) over its tev
   display-server protocol to a socket the delegate listens on. The final image is read
   from the PFM pbrt writes when it exits.
4. pbrt is patched (branch `punkray` in `src/pbrt-v4`; see `patches/`) to exit when its parent
   process dies (`PBRT_PARENT_PID`), so a Houdini crash doesn't leave renders running.
   The delegate strips `LD_LIBRARY_PATH` when it starts pbrt so Houdini's/Blender's
   bundled libraries don't leak into it.

Temp files go to `$PUNKRAY_TMPDIR` or `/tmp/punkray-<pid>-XXXXXX`, removed when the delegate
is destroyed; dirs of dead processes are cleaned at the next start.
The scene goes to pbrt through the scene API (`punkray --serve --api`; SCENEAPI.md): the
delegate still builds the .pbrt text, and `punkray::TextScene` (pbrt's `punkraybuilder.cpp`,
built into the delegate from `-DPBRT_SOURCE`) turns it into API calls, sending only the view
on a camera move. `PUNKRAY_SCENE_API=0`, `PUNKRAY_PERSISTENT=0` or a build without
`-DPBRT_SOURCE` write `scene_N.pbrt` files instead. `pbrt:exportPath` writes the text either way.
A changed world (anything beyond the view) goes to the running pbrt
(`TextScene::Replace`; pbrt frees the old world, PERFPLAN P1.1), on the CPU and the GPU.
`PUNKRAY_WORLD_IN_PLACE=0` takes a new process instead (on the GPU, the warm spare).
`PUNKRAY_IN_PROCESS=1` (PERFPLAN P1.8) runs the same server in the host's process instead:
`lib<executable>.so` next to pbrt's executable (`libpunkray.so`, `libpunkray-hip.so`; or the
variable's value as a path) is loaded once and its `punkray_inproc_serve` runs on a thread of
the delegate's session, over a socket pair. Its symbols stay inside (only
`punkray_inproc_*` is exported). pbrt is initialized once per process: another device or
thread count needs a new host process. No warm spare; pbrt's output goes to the host's
stdout and stderr. Ignored inside Houdini's interactive application (a pbrt crash would end
the session); meant for render servers (Punk-Manager, ARCHITECTURE.md A1).
When only lights, materials' parameters or textures changed, pbrt keeps the world (shapes,
BVH) and makes only the changed ones again, on the CPU and on the GPU (SCENEAPI.md steps 6a
to 8; not with `--gpu-memory device`). Textures used for displacement still rebuild.
pbrt keeps image textures (their MIP maps) from one world to the next while the file's
modification time and size are unchanged; textures the last world didn't use are dropped,
oldest first, while the cache is over `PUNKRAY_TEXTURE_CACHE_MB` (default a quarter of the
RAM). With `--gpu-memory device` each world loads its own. `PUNKRAY_TIMING=1` prints where an
edit's time goes.
Debug: `PUNKRAY_KEEP_TMP=1` keeps them (scene_N.pbrt, mesh_N.ply, pbrt.log);
`PUNKRAY_DEBUG=1` prints each mesh's primvars. `PUNKRAY_PBRT_EXECUTABLE` overrides pbrt's path
(default: `pbrt` next to hdPunkRay.so).

## What is translated

- **Geometry:** meshes (incl. holes, left-handed orientation), UsdGeom implicit shapes
  (converted to meshes by an `HdsiImplicitSurfaceSceneIndex` plugin), point instancers and
  nested instancers (pbrt ObjectBegin/ObjectInstance), basis curves, points and volumes. No
  camera motion blur yet.
  - **Volumes:** `Volume` rprims with `openvdbAsset` fields (and `houdiniFieldAsset` fields
    whose file is on disk; Houdini's in-memory `op:` volumes get a warning: cache them to
    disk). The field named `density` (else the first) and an optional `temperature` field
    in the same file are converted to NanoVDB by `punkray_vdb2nvdb` (next to pbrt; cached per
    file, mtime and grid), which also writes the density's world-space active-voxel bounds.
    The scene gets `MakeNamedMedium "nanovdb"` under the volume's transform and an
    outward-facing `interface` box over those bounds (pbrt picks the entered medium from
    the box normals; an inward box renders nothing). No volume materials: sigma_s =
    `pbrt:volumeAlbedo` (0.9) x displayColor, sigma_a = 1 - sigma_s, `"float scale"` =
    `pbrt:volumeDensity` (1); temperature emits only with `pbrt:volumeTemperatureScale` > 0
    (blackbody of temperature x scale). Volumes don't write depth or ids, don't move and
    aren't instanced; the camera must be outside them.
  - **punkray_vdb2nvdb** (`tools/vdb2nvdb.cpp`) is built with the Houdini flavor against
    `libopenvdb_sesi` (OpenVDB 13) and pbrt's own NanoVDB 32.3 headers
    (`-DPBRT_SOURCE`), so the file version matches pbrt's reader. pbrt's
    `OpenToNanoVDB.h` assigns OpenVDB 11+'s 64-bit `nodeCount()` to `uint32_t`, so CMake
    writes a fixed copy into the build dir. Houdini's toolkit also has a newer NanoVDB:
    pbrt's include dir must come first. The Blender install links to the Houdini one.
  - **Subdivision:** catmullClark and loop meshes are refined uniformly to
    `pbrt:subdivLevel` (default 2, max 6, 0 = off) with OpenSubdiv through USD's
    `PxOsdRefinerFactory` (creases, corners, holes and interpolation rules from
    `GetSubdivTags`, which Hydra delivers separately from the topology). Points and uvs
    (vertex, varying, face-varying; face-varying values are welded per vertex so shared
    corners refine smoothly) are refined; authored normals are ignored and smooth normals
    computed on the refined mesh. Deforming subdivision meshes refine every pose. The
    implicit spheres (catmullClark meshes from the implicit-surface scene index) come out
    round. Houdini links `libosdCPU`; Blender has `libosdCPU` 3.7 but no headers, so the
    build uses Houdini's (`OSD_INCLUDE`).
  - **Curves:** one pbrt `curve` per USD curve. bspline and cubic bezier map directly
    (periodic curves wrap, pinned bsplines get phantom end points); catmullRom (and
    centripetal, treated as uniform) and linear curves become bezier segments; hermite is
    treated as bezier. pbrt has a start and end width per curve, so vertex widths taper from
    the first to the last; no widths: 1 (Storm's fallback). With normals: `ribbon`
    (one normal per segment boundary picked from the vertices), else round `cylinder`.
    Curves don't deform (pbrt curves have no motion); transforms move.
  - **Points:** a sphere per point (diameter = width, fallback 1). Per-point colors are
    averaged like displayColor on meshes.
- **Materials:** UsdPreviewSurface, MaterialX `ND_standard_surface` and `ND_open_pbr_surface`
  (what Houdini's MtlX nodes and Blender's MaterialX export produce). pbrt has no uber
  material, so: metallic >= 0.5 -> `conductor` (reflectance = base color); transmission >= 0.5
  -> `dielectric`; else `coateddiffuse`. Roughness r is passed as GGX alpha r^2
  (`remaproughness false`). Base color, roughness and opacity can come from image textures
  (UsdUVTexture / MaterialX image): exr/png/hdr/pfm/jpg/tga, UDIM/UVTILE sets (pbrt patch 139),
  and in Houdini .tx/.tif/.rat converted with the HDK's IMG library (PERFPLAN P2).
  Opacity becomes the shape's alpha (cut-out). Emission becomes a diffuse area light on the
  mesh (not for instances). No material -> diffuse with displayColor.
- **Lights:** distant, sphere (point if treatAsPoint/radius 0), rect, disk, cylinder (emissive
  shapes with pbrt's `interface` material, so they emit but don't block or shadow anything,
  and camera rays see them only with `visibleInPrimaryRay`; pbrt patch 10), dome (`infinite`;
  lat-long textures converted once to pbrt's equal-area layout with `imgtool makeequiarea`,
  cached). intensity, exposure, color, colorTemperature (since pbrt patch 84 a black-body
  spectrum times color, `"rgb punkrayspectrumtint"`, luminance as white: `pbrt:spectrum` auto;
  image lights and `pbrt:spectrum` rgb use the Gf Planckian locus in linear Rec.709,
  normalized to luminance 1, as UsdLux/Typhoon; under ACEScg the black body is absolute,
  about 5-10% bluer than Karma's adapted RGB, the same within 1.5% under Rec.709), normalize (area lights: divide by the
  world-space area; point lights: intensity L/4 = the sphere's), rect light textures
  (`inputs:texture:file`, tinted by color; u runs from +x to -x as in Typhoon). Distant
  lights follow the UsdLux spec: intensity is the radiance (nits) of a disc of angular
  diameter `angle` (default 0.53 degrees: soft sun shadows, pbrt patch 10); normalize
  divides by pi sin^2(half angle), making intensity the illuminance in lux. Before this, a
  default distant light was ~15000x too bright. Checked against Typhoon's usdlux suite
  (326/328 frames within 5%; the 2 others are reference noise, `tests/typhoon/`).
- **Camera exposure and the shutter:** pbrt multiplies the image by (shutterclose -
  shutteropen) x iso / 100. The film gets `iso` = 100 x exposureScale / shutter length (shutter
  length 1 without motion blur), so the motion-blur shutter doesn't change the brightness and
  the image is multiplied by the camera's `HdCamera::GetLinearExposureScale()`: responsivity
  x exposure:time x (exposure:iso / 100) x 2^exposure / exposure:fStop^2 (UsdGeomCamera's
  exposure model, separate from the depth-of-field fStop). Applied when the render pass has
  exposure compensation enabled (Hydra's default) and the `enableExposureCompensation`
  render setting is on, as in Typhoon. Checked with `tests/typhoon/exposure_scene.usda`
  (Sunny 16 gives mid grey; Punk Ray and Typhoon agree to 4 decimals). Houdini's free camera
  has scale 1.
  The default lights HdxTaskController adds (GlfSimpleLight camera light at intensity 15000)
  are ignored; a scene without lights gets a uniform white environment.
- **Light shaping** (UsdLuxShapingAPI, pbrt patch 8): focus and focus tint, cone angle and
  softness, and IES profiles on sphere (area and point), rect and disk lights, applied as a
  multiplier on the emission in the light's frame (axis -z), following the spec and USD's
  reference implementation in hdEmbree. Written only for authored values; the API's
  default cone of 90 degrees limits a light to its hemisphere, as the spec says. IES files
  are parsed with Cycles' parser (`third_party/cycles_ies`), evaluated with the angle scale
  and optional normalization (divide by the average intensity over the covered
  (hemi)sphere), and tabulated into a 180x180 one-channel PFM that pbrt samples
  bilinearly. Raw candela values multiply the light's color, as in hdEmbree. Cylinder
  lights pass a `shapingframe` (their pbrt shape is rotated). pbrt's light sampling
  ignores shaping, so tight cones are noisier.
- **Light linking** (UsdLuxLightAPI `lightLink` / `shadowLink` collections, pbrt patch 9):
  Hydra resolves the collections only with `HdsiLightLinkingSceneIndex` in the scene index
  chain, which Punk Ray registers for itself (as hdPrman does). Lights then report a
  category token per non-trivial collection and geometry its categories; the delegate maps
  each token to a bit (up to 64) and writes `"integer punkraylinks"` on shapes and
  `"integer punkraylightlink"` / `"punkrayshadowlink"` on lights. In volpath (the default
  integrator; other integrators ignore links) a light skips surfaces outside its
  light-link collection, for light samples and for emission reached by BSDF sampling, and
  its shadow rays pass through surfaces outside its shadow-link collection (BSDF-sampled
  rays still stop there). Medium scattering points are lit by every light.
- **Camera:** the render pass state's view and projection (so viewport framing and window
  policy match), perspective and orthographic. Depth of field from the active HdCamera:
  fStop > 0 and focusDistance > 0 give pbrt's thin lens (`lensradius` = focalLength /
  (2 fStop), `focaldistance`; HdCamera values are in world units). Matches Karma's blur.
  Off with `pbrt:depthOfField` false or the render settings' `disableDepthOfField`.
- **Motion blur (transforms):** the camera's shutter:open/close (frames relative to the current
  time) become pbrt's `shutteropen`/`shutterclose` and `TransformTimes`. Meshes sample their
  transform, and instancers their transform and instance primvars, over a fixed window of
  +-1 frame when they sync (`HdPunkRay_SampleWindow`); the scene writer resamples them at shutter
  open and close (`ActiveTransform StartTime/EndTime`). With `pbrt:xformSamples` N > 2, the
  keys are N evenly spaced shutter times, written as pbrt patch 6's
  `Attribute "shape" "float punkraymotionxforms" [16*N] "float punkraymotiontimes" [N]` before
  an `ObjectInstance` (a moving non-instanced mesh becomes a one-instance object; emissive
  ones keep two keys because pbrt can't instance area lights). pbrt's `MotionPrimitive`
  interpolates each segment like an AnimatedTransform, so curved motion follows its curve.
  For exact sub-frame transforms, time-varying transforms are evaluated on a 1/16-frame grid
  with `SampleTransform(id, t, t + 1e-3)` (USD evaluates an interval's edges exactly; a
  zero-width interval reports nothing time-varying); interpolating authored samples of the
  composed matrix would turn an orbit into a straight line. Between grid points, transforms
  are decomposed and slerped. A shutter longer than the +-1 frame window clamps. Lights
  don't move.
- **Camera motion blur:** the camera sprim is `HdPunkRayCamera`, which samples its transform
  like the prims. The render pass turns it into views at shutter open and close
  (C(t)^-1 * C(0) * view, which keeps any extra viewport transform in `view`), and the
  scene gets pbrt's two-key camera: `TransformTimes` first (pbrt reads it when it creates
  the camera), then `ActiveTransform StartTime/EndTime` transforms. pbrt cameras have two
  keys, so camera motion is linear over the shutter. Our camera matrix flips z (USD
  cameras look down -z), and pbrt's `Transform::Decompose` didn't handle reflections
  (`XXX TODO FIXME deal with flip`): patch 7 moves the reflection into the scale, else a
  moving camera looks the wrong way. That also fixes animated mirrored objects.
- **Deformation blur:** stock pbrt-v4 has no moving triangles (motion comes only from
  animated transforms), so patch 5 adds end-pose vertices to `TriangleMesh`: positions and
  normals blend linearly by ray time between `"float motiontimes"` [t0 t1]; bounds cover both
  poses; area and solid angle (light sampling of emissive deforming meshes) use the start
  pose. Scene syntax: `trianglemesh` `"point3 P1"`/`"normal N1"`, `plymesh`
  `"string motionfilename"` (a PLY with the same vertices). The delegate samples `points`
  over +-1 frame at sync; when they move with a constant count it writes PLYs for shutter
  open and close at scene-write time (smooth normals recomputed per pose, authored normals
  static, uvs shared). `pbrt:geoSamples` N > 2 writes N poses (`"string motionfilenames"`,
  patch 6); points between authored samples are linear, as USD interpolates them. Off with `pbrt:motionBlur` false or the render
  settings' `disableMotionBlur`. Houdini: needs authored time samples (as Karma does; a LOP
  network evaluated per frame only has the current one, use a Cache LOP). Blender 5.3's
  Hydra export sends no shutter (0..0), so no motion blur there.
  Resampling at write time matters: re-dirtying the rprims from the render pass when the
  shutter changes worked in hython but never resynced them in Houdini's viewport.
- Motion blur per object: constant primvars `pbrt:motionBlur`, `pbrt:xformSamples`, `pbrt:geoSamples`
  (`pbrt_...` from SOPs), else `karma:object:mblur`, `xformsamples`, `geosamples`
  (`HdPunkRayGeom::_SyncMotionBlur`). An object without blur stands at the frame's own time. With
  `pbrt:motionBlur` off the shutter still opens when an object has its own blur on; the camera then
  doesn't move. `disableMotionBlur` wins over everything. One sample = no blur of that kind.
  Not read: Karma's velocity blur modes, instance samples and blur style. Test: `tests/motion/run.sh`.
- **AOVs:** color (pbrt image), depth, primId and instanceId (selection), elementId (-1).
  Ids: each mesh's Shape gets `"integer punkrayprimid" <HdRprim::GetPrimId()>`, each
  ObjectInstance is preceded by `Attribute "shape" "integer punkrayinstanceid" <i>` (i = index
  in the flattened instance list, nested instancers outer-major, as Hydra expects). The film
  (`"bool punkrayids" true`, patch 3) keeps the ids of the nearest first hit per pixel and
  streams them as display channels `primId`/`instanceId` (float values, exact up to 2^24).
  Alpha: with no dome light (and so no fallback white environment) the film also gets
  `"bool punkrayalpha" true` (patch 4): coverage of first hits, streamed as channel `A`, goes
  into the color AOV's alpha, so the host's viewport background shows through (pbrt's color
  is premultiplied, escaped rays are black). With an environment, alpha is 1.
  In Houdini the scene graph select tool then selects prims and point instances. Around a
  distant light's origin Houdini's own light guide wins the pick (Karma CPU does the same).
  Depth is real: pbrt's RGBFilm (patched, `"bool punkraydepth" true`) keeps the nearest
  first-hit camera-space z per pixel and streams it as display channel `Z`; the render pass
  turns it into NDC depth in [0, 1] with the projection matrix. **Houdini's Vulkan viewport
  wants reversed depth (1 = near, 0 = far)**: with standard depth its grid/handles vanish.
  The Houdini build reverses, Blender doesn't; `PUNKRAY_REVERSED_DEPTH=0/1` overrides.

## Layout (~/dev/pbrt_hydra)

- `src/pbrt-v4` pbrt-v4 at 20e41fd (2026-11-15) + branch `punkray` (parent-PID watchdog, RGBFilm depth, id and alpha channels, deformation blur, N-key motion, Decompose reflections, light shaping, light linking, USD light behavior, display buffer fix).
- `src/OpenUSD-26.08`, `src/oneTBB-2022.3.0`: headers for the Blender build.
  `src/usd-blender-generated/pxr/pxr.h`: pxr.h filled in for Blender's USD
  (internal namespace `pxrBlender_v26_08`, version 2608).
- `Punk Ray/`: the delegate (git repo, branch main) and `blender/hydra_punkray` add-on.
- `build/pbrt`, `build/hdpbrt-houdini`, `build/hdpbrt-blender`; `install/houdini`,
  `install/blender` (hdPunkRay.so, plugInfo.json, pbrt + imgtool symlinks).
- `houdini/dso/usd_plugins/`: what Houdini reads via HOUDINI_PATH (package hpath and rez).
- `build.sh`: full rebuild. `test/`: scenes, scripts and renders. `logs/`.

## Build

`systemd-run --user --scope -p MemoryMax=64G -p MemorySwapMax=0 bash ~/dev/pbrt_hydra/build.sh`
(-j8). pbrt-v4 builds cleanly with GCC 14; it links the system OpenEXR 3.1 (Ubuntu), which
is why pbrt runs without Houdini's LD_LIBRARY_PATH.

Gotchas:
- Houdini ignores `PXR_PLUGINPATH_NAME` set from a package (hython never saw the plugin).
  Delegates must be registered through `HOUDINI_PATH` -> `dso/usd_plugins/plugInfo.json`,
  as hdMitsuba does.
- `HdRendererPlugin::IsSupported` changed between USD 26.05 (`HdRendererCreateArgs`) and
  26.08 (`HdRendererCreateArgsSchema`); `#if PXR_VERSION` handles both.
- Blender: no USD headers ship with Blender. The OpenUSD v26.08 source tree works as the
  include dir once `pxr/pxr.h` is generated with Blender's namespace. Python 3.13 headers
  come from Houdini (same version). The Blender flavor links `libusd_ms.so` and leaves
  Python symbols to be resolved by Blender at load time.
- Blender meshes arrive already triangulated: `ComputeTriangulatedFaceVaryingPrimvar` then
  returns `Unchanged` (not `Success`), which must be treated as "use the input".
- pbrt's `remaproughness` maps roughness r to alpha sqrt(r), much rougher than USD's r^2.

- Houdini's viewport (HdxTaskController, Houdini VK) draws NOTHING from a delegate that
  doesn't offer a `depth` AOV, even though the color buffer is filled (fixed 2026-11-22; hython
  FrameRecorder tests don't catch this). `PUNKRAY_DEBUG=1` prints the AOV bindings per execute.
- Replace `install/houdini/hdPunkRay.so` with cp to a temp name + mv while Houdini is running
  (`ninja install` would overwrite the mapped file in place).

## GPU build (punkray-hip)

`GPU=1 scripts/build.sh`, or by hand (`build/pbrt-hip` here):

```bash
cmake -G Ninja -S src/pbrt-v4 -B build/pbrt-hip -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=/opt/rocm/llvm/bin/clang++ -DCMAKE_C_COMPILER=/opt/rocm/llvm/bin/clang \
      -DPBRT_GPU_BACKEND=HIP -DGPU_TARGETS=gfx1151 -DPBRT_HIPRT_PATH=$PWD/src/hiprt
systemd-run --user --scope -p MemoryMax=64G -p MemorySwapMax=0 ninja -C build/pbrt-hip -j8 pbrt_exe
```

- HIPRT 3.2 is built in its own checkout first (`src/hiprt`, CMake/Ninja into `build/hiprt`,
  with `patches/hiprt/*.patch` applied: geometries saved to and loaded from memory for the
  scene cache's HIPRT products, and compacted geometries keep their real size;
  `BITCODE`/`BAKE_KERNEL` off). pbrt compiles HIPRT's device library for `GPU_TARGETS` and
  device-links it; at run time libhiprt compiles its BVH-build kernels from that checkout
  (`HIPRT_PATH`, set by pbrt) and caches them (`PUNKRAY_HIPRT_CACHE`, `~/.cache/punkray/hiprt`;
  ~10 s once per builder). HIPRT 3.2.0's `BAKE_KERNEL` leaves out `hiprt_types.h`: don't use it.
- `punkray-hip --gpu` renders on the GPU; `--gpu-hybrid` traces rays on the CPU (debugging);
  `--bvh-quality fast|balanced|quality`; `PUNKRAY_HIPRT=0` uses pbrt's own BVH on the GPU.
- Checks: `pbrt_test --test-filter GPUBackend*` (kernels, atomics) and
  `tests/gpu/compare_backends.py --ref wavefront --test gpu --pbrt build/pbrt-dev/punkray
  --pbrt-test build/pbrt-hip/punkray-hip --aovs --aov-tol 0.002 --depth-tol 1e-3`.
- Time to first pixel (1 spp, gfx1151): 1.3-2.1 s vs 0.8-1.3 s on the CPU (HIP start-up).
- Render times, 256 spp, wall (2026-11-29; Strix Halo: 16-core CPU, Radeon 8060S iGPU with 20 CUs;
  GPUPLAN H5). The GPU beats CPU wavefront 2-8x and about ties volpath, the fastest CPU path;
  subsurface is slower on the GPU (the walk keeps a few rays alive for ~320 wavefront passes, each
  launching every stage kernel: launch overhead), glass 3x volpath.

| scene | volpath | CPU wavefront | GPU (punkray-hip) |
|---|---|---|---|
| test_scene | 14.1 s | 57.8 s | 14.7 s |
| volume_scene | 15.2 s | 121.7 s | 22.1 s |
| curves_points | 5.6 s | 45.6 s | 7.4 s |
| gen_displacement | 15.7 s | 51.4 s | 15.0 s |
| gen_instanced_lights_100 | 7.0 s | 30.6 s | 7.2 s |
| mat_open_pbr--glass | 3.1 s | 12.4 s | 9.7 s |
| mat_open_pbr--feature_subsurface | 7.4 s | 85.4 s | 115.0 s |
| pyro_f3 | 4.3 s | 8.7 s | 6.7 s |


## Denoising (OpenImageDenoise, GPUPLAN L3)

pbrt links OpenImageDenoise 2.5.1 (Apache-2.0) when it finds it: `PBRT_OIDN_PATH`, by default
the prebuilt release unpacked next to the pbrt checkout (`src/oidn-2.5.1.x86_64.linux` here;
`scripts/build.sh` downloads it and checks its sha256; `OIDN=0` skips it). Film parameters:
`"bool punkraydenoise"` (the delegate writes it for `pbrt:denoise`) denoises the image when it's
written; `"bool punkraydenoiseaux"` only records the guides (weighted mean first-hit albedo in the
film's color space, camera-space shading normal; escaped camera rays: clamped background color,
normal 0). `PUNKRAY_OIDN_DEVICE=cpu|hip|default` picks OIDN's device (falls back to the CPU).
OIDN 2.5.1's HIP device supports gfx1151: 640x400 in 0.018 s (CPU device 0.040 s). With
`PUNKRAY_DUMP_AOVS`, pbrt also writes `<image>.albedo.pfm`, `.normal.pfm` and (denoising)
`.noisy.pfm`. test_scene at 4 spp: relative MSE against 1024 spp 0.204 -> 0.0052 (39x), mean
within 0.1%; refraction through glass is blurred (first-hit guides).

## Render limits and checkpoints (GPUPLAN L16)

pbrt's samplers are deterministic per (pixel, sample index), and the film is plain sums. So a
render that stops at sample n and later continues from n takes the same samples as one that never
stopped. The delegate writes `Film "rgb"` parameters for batch renders: `"integer
punkrayspptarget"`, `"float punkraytimelimit"`, `"float punkraycputimelimit"` (seconds),
`"string punkraycheckpoint"`, `"bool punkrayresume"`, `"float punkraycheckpointinterval"` and
`"string punkrayscenehash"`. `PunkRayLimiter` (`src/pbrt/punkraylimits.cpp`) loads the checkpoint
(`RGBFilm::PunkRayLoadCheckpoint`: header with the film layout and scene hash, then the raw
pixel, guide and AOV arrays) and clips each wave (CPU) or pass (wavefront, GPU) to the time left.
It uses the last wave's time per sample, so every pixel always has the same sample count, which
BDPT's splat scale needs. With a checkpoint the sampler's sequence length is fixed at 65536 (or
the next power of two above the target), because zsobol and the others lay out their sequences
by sample count. Writes go to a temp file and a rename. The summary line `Punk Ray: limits: ...`
in pbrt's log becomes the render stats' `punkray_limits` and the EXR's `punkray:limits`.
`tests/limits/run.sh` checks it.

## Gaussian splats (GPUPLAN L5)

`UsdVolParticleField3DGaussianSplat` (Hydra prim type `particleField`, schema in Houdini's USD
26.05) becomes pbrt's `"punkraygaussians"` shape: the delegate writes positions, orientations,
scales (standard deviations), opacities and SH coefficients (float or half) to a binary file in
the render's temp directory (format in pbrt's shapes.cpp). Each splat is a BVH primitive bounded
by its 3-sigma ellipsoid; a ray stops at the peak response with probability
alpha = min(0.99, opacity exp(-q/2)) (3DGS's cut-offs: 3 sigma, alpha >= 1/255), hashed from the
ray and the splat, which equals 3DGS front-to-back blending in expectation; shadow rays get
prod(1 - alpha). A hit adds the SH radiance (+0.5, clamped, display sRGB decoded, Bradford to the
working space, times `pbrt:splatIntensity`) and ends the path: no BSDF, no light sampling.
SH is evaluated in the capture's frame (OpenUSD's hdParticleField ignores the prim's rotation).
Volpath, CPU wavefront and HIP (CPUAggregate) handle them; not inside media in wavefront, not in
the other pbrt integrators. Checks (tests/splats/make_splat_scene.py): one splat's profile vs
the analytic Gaussian (centre 0.1%, profile 2%), two-splat blend 0.6%, SH direction exact,
shadow transmittance 0.745/0.498/0.0088 vs 0.75/0.5/0.01; wavefront = volpath, GPU within 0.05%;
vs hdParticleField (screen-space splatting) on the splats-only scene: display values 0.02 apart
inside the silhouette (pbrt slightly brighter). Section 4 collects `gen_splat_scene` and
`gen_splats_only`.

## Real lenses (GPUPLAN L6)

pbrt's `realistic` camera reads 4-column lens files (radius thickness nd aperture, mm, scene side
first, radius 0 = stop) exactly as upstream (same images to float rounding: 1% of pixels move by
under 2e-4). Files starting with `# punkray-lens 2` add per row `vd=<Abbe>` (Cauchy fit through nd),
`sellmeier=B1,B2,B3,C1,C2,C3` (C in um^2), `k=<conic>`, `a=A4,A6,...,A16` (even aspheric terms, per
mm), and lines `# focus <distance m|inf> <row>=<thickness mm> ...` (internal focusing: the gaps are
interpolated in 1/distance; the film distance is still pbrt's thick-lens focus). Dispersion:
camera rays trace the hero wavelength and drop the others (more colour noise, real lateral and
longitudinal colour); exit pupils cover 400-700 nm. Aspheres: Newton iteration on the sag from the
spherical hit, in double. Camera parameters: `"float punkrayfstop"` (stop size for that f-number
from a paraxial trace; wide open if the lens can't), `"float punkrayfocallength"` (warns when the
lens differs by more than 5%), `"bool punkraynormalizeexposure"` (film centre as bright as a
pinhole).

`tools/lens/prescription2pbrt.py` (CSV/TSV or Zemax `.zmx` -> `.dat` and `.ext.dat`; paraxial focal
length, f-number, real-ray image circle, `--plot` cross-section) and `tools/lens/glass.json` (756
SCHOTT/OHARA/HOYA glasses: 378 with Sellmeier, the rest nd/vd; built by
`build_glass_catalog.py` from the refractiveindex.info database, CC0, at a pinned commit; the
numbers come from the makers' Zemax catalogues). pbrt's sample lenses (pbrt-v4-scenes/lenses)
carry no licence: the tests download them (`src/dl-lenses`, pinned commit and sha256) and never
commit them. `tests/lens/test_singlet.csv` (our own: stop + aspheric N-SF11 biconvex) feeds
section 4 (`gen_lens_singlet`, via `tests/lens/make_lens_scene.py`).

Checks: dgauss 50 mm: converter focal length 50.358 mm = pbrt's 50.3577, f/2.03; f/4 -> stop
8.679 mm = f/4.000 by the converter, and the same image as that diameter given directly.
Dispersion (N-SF11 singlet, spectral film): edges at 456 / 531 / 643 nm 22 px (130 um) apart at the
corner, as an independent chief-ray trace predicts in size; none without dispersion. Aspheres:
plano-convex f = 50 mm, spot RMS 118 um spherical -> 6.3 um with k = -n^2 (exact hyperboloid),
5.9 um with the same surface as sphere + A4..A16, bit-identical image for k = 0 vs the spherical
path. Converted `.zmx` (N-BK7, k = -nd^2): 2.7 um without dispersion, 97 um with (longitudinal
colour). Focus tables: identical to the plain lens at the table's far entry; at 1.5 m the framing
changes (breathing). Exposure normalization: film centre 0.99 / 1.00 of a perspective camera at
f/2 / f/8. CPU wavefront = GPU (0.09% on the spot test, otherwise 1e-5).

## Film simulation (GPUPLAN L7)

pbrt: `"string sensor" "punkrayfilm"` with `"float punkrayfilmsensitivity" [lambda r g b ...]`
(linear layer sensitivities) and `"float punkrayfilmilluminant"` (CCT; < 4000 K blackbody, else
daylight): each layer is scaled so the reference illuminant at 1 nit reads 1, so 18% grey at
the right exposure is 0.18 in every layer; raw layer exposures out (identity matrix),
wavelengths uniform over the layers' support. The delegate writes these from the stock JSON
(camera `pbrt:sensor film`, `pbrt:filmStock`, `pbrt:filmExposure` -> `iso`), parsed with
`pxr/base/js`.

`tools/filmsim/filmsim.py` (numpy): halation and MTF at exposure level -> characteristic
curves -> grain (density-dependent, 30% correlated, seeded by --frame) -> a 64^3 LUT over layer
densities: dyes -> spectral transmittance -> negative: 3200 K printer lamp -> print stock
(printer lights balanced so 18% grey prints at the print's mid; --printer-lights offsets in
0.025 log E points) -> print dyes -> 6000 K projector (synthetic stocks; real ones: below); reversal: its viewing light ->
CIE 1931 -> ACEScg with the developed base as white. Input: the layer EXR/PFM, or
`--spectral` pbrt spectral-film EXR (bands / CIE_Y_integral x bucket width, integrated against
the stock). `make_ocio.py` bakes curves+LUT into .cube files (input log2(E/0.18) in [-8, 8])
and an OCIO v2 config (views "Film / <stock>", sRGB display). `plot_stock.py` for checking data.

Checks (`tools/filmsim/test_filmsim.py`, synthetic stocks): grey ramp densities = curves; 18%
grey at the mid log H; print-layer densities equal for greys -3..+3 stops (0.038 spread);
reversal densities equal and falling; D-min is display white (Y 1.001); 3200 K reads 1,1,1 on
the tungsten stock, daylight reads 0.64/1.10/2.32; 4K frame in 6 s. Spectral round trip
(test_scene, 47 bands): in-post layers = in-render within 0.2% (mean), 0.3% (4x4 blocks). OCIO
view = filmsim (no spatial effects) within 0.0007 mean (OCIO 2.5, config validates). Delegate:
film line, +1 stop = 2.000x. Section 4 collects `gen_film_scene` (tests/film/make_film_scene.py).
Real stocks (Jens 2026-11-29: spektrafilm data from a local download, not shipped):
`tools/filmsim/import_spektrafilm.py` converts its 28 profiles (Vision3 50D/250D/200T/500T, 2383,
2393, Portra, Ektar, Ektachrome, Fuji, ...) into a directory outside Punk Ray (`../film-stocks`;
`PUNKRAY_FILM_DIR`). Conventions: log exposure 0 = 0.184 grey (mid_grey_log_exposure =
log10(0.18/0.184)), density curves above D-min, illuminants T -> CIE A, D5x -> CIE daylight
(pbrt's formula, CIE tables from pbrt in tools/filmsim/cie_data.py), print lamp TH-KG3 from its
KG3 data. Printing follows spektrafilm's colour enlarger: dichroic C/M/Y filters (its analytic
erf model), exposure normalized by the geometric mean of the mid-grey print exposure, magenta and
yellow solved so mid grey projects neutral (spektrafilm's table is for its fuller develop model
with couplers; used as the start), plus a printer UV filter edge (`--printer-uv-cut`, 410 nm,
an assumption: without it violet/UV, which 2383's layers see and real printers block, halves
the blue printing contrast and greys go 18-100% off). Vision3 -> 2383 greys: mid < 0.2% chroma,
-1..+3 stops <= 6.7%, -2/-3 stops (0.4-2% of white) 12-21% (test_filmsim.py with PUNKRAY_FILM_DIR).
Not done: spektrafilm's coupler/interlayer develop model (GPL code: would be a reimplementation),
MTF/grain/halation from data (defaults), EXR metadata from the delegate (Hydra AOVs carry
none; pass --stock), importance sampling of wavelengths by sensitivity, scan path (ADX/Cineon),
B&W and infrared (Aerochrome) stocks, gate weave/flicker.

## Camera sensors (GPUPLAN L8)

pbrt's named sensors (`canon_eos_5d_mkii` and 16 more, Wētā PhysLight curves) and
`"string sensor" "punkraytable"` + `"string punkraysensorfile"` (CSV `wavelength_nm,r,g,b`, `#`
comments, `# exposure_k: <DN per unit>` multiplies the output): `"bool punkrayrawsensor"` writes
camera-native RGB (default on for tables, off for named sensors, which otherwise get pbrt's
XYZ fit). Raw, band and film sensors sample wavelengths from a tabulated pdf: the channel curves
each normalized to unit area, summed (90%) plus uniform (10%); for Vision3 500T this cuts the
per-sample std by 15-25% in every layer against uniform (a plain sum starved the red layer:
+44%). Delegate: camera `pbrt:sensor` (named, `table`), `pbrt:sensorFile`, `pbrt:rawSensor`.
Checks: table CSV of the built-in 5D Mark II = named raw (0.02%; through hython 0.04%);
exposure_k 2 -> 2.000x; film sensor still unbiased (3200 K at 1 nit: 0.9996/0.9998/1.0001).
`tools/camera/compare_raw.py`: ColorChecker (BabelColor spectra read from pbrt's source at run
time, not copied) rendered raw vs the curves' prediction under 3200 K / 5500 K: one k, greys
0.01%, colours 0.09%. With `--raw photo --patches boxes.json` (needs rawpy) it is the L8.4 check
against a real 5D Mark II shot (Jens).

## Spectral rig groundwork (GPUPLAN L9, hardware-free parts)

`pbrt:reflectanceSpectrum` (L9.2): shader input (string or asset) or constant primvar with a CSV
path; the material line gets `"spectrum reflectance" [lambda v ...]` (clamped to [0, 1]) instead
of the base colour (not with a base-colour texture; dielectrics ignore it). Check through hython:
a red-step spectrum renders ACEScg (1.10, 0.30, 0.04), a flat 0.3 one neutral within 0.2%.

`tests/target/render_target.py` (L9.3, synthetic): the spectral rig's calibration dodecahedron
from `cad/target.py`'s geometry (face frames copied: target.py needs build123d) and
`target_layout.csv` (55 chips), greys spectrally flat at their design values, colours as RGB
approximations, a CIE daylight (D50/D65) or blackbody sky plus a sun of given CCT, direction and
share of the horizontal illuminance, raw 5D Mark II images from several views, and `truth.json`
(camera poses, exposure, lighting incl. order-2 SH of the radiance and each face's relative
irradiance, chip centres and normals). No ArUco stickers yet (pose from truth.json). Waiting for
the rig: L9.1 (its curves and film data), L9.4 (CG insert vs a real capture), and T3/T4
acceptance with measured spectra.

## SYCL build (pbrt-sycl, GPUPLAN S2/S3)

Backend layer only: SYCL builds compile the backend's kernels, not the wavefront
integrator (S2b), and need Embree's GPU aggregate (S4, Intel card) to render. DPC++ v7.2.0 is
built from source into `build/dpcpp/install` (no sudo):

    cmake -S src/pbrt-v4 -B build/pbrt-sycl -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=$PWD/build/dpcpp/install/bin/clang \
      -DCMAKE_CXX_COMPILER=$PWD/build/dpcpp/install/bin/clang++ \
      -DPBRT_GPU_BACKEND=SYCL -DPBRT_SYCL_TARGETS=native_cpu
    ninja -C build/pbrt-sycl -j8 pbrt_exe pbrt_test

Tests run on the SYCL CPU device only (an `amd_gpu_gfx1151` build hung the iGPU and the desktop
with it):

    LD_LIBRARY_PATH=$PWD/build/dpcpp/install/lib ONEAPI_DEVICE_SELECTOR=native_cpu:cpu \
      build/pbrt-sycl/pbrt_test --test-filter 'GPUBackend*'

GPU image textures are filtered in software on every backend (S3, pbrt's MIPMap in managed
memory); `PUNKRAY_GPU_TEXTURES=hardware` brings back CUDA/HIP texture objects.

## Tests (test/)

- `tests/typhoon/run_usdlux.sh`: Typhoon's usdlux regression suite (328 frames of every
  light type, intensity, exposure, color temperature, normalize, shaping, IES and visible
  geometry) rendered with Punk Ray and compared with Typhoon's reference images. The script's
  header lists what it needs.
- `hython tests/hydra_render.py HdPunkRayRendererPlugin out.png tests/motion_scene.usda 1`: the
  test scene with a moving sphere and point instances and a deforming quad, shutter 0..1,
  rendered at frame 1
  (`docs/images/motion_blur.png`).
- `hython tests/render_settings.py out.png tests/curved_scene.usda 1 pbrt:xformSamples=9
  pbrt:geoSamples=9` (with `PUNKRAY_KEEP_TMP=1 PUNKRAY_TMPDIR=<dir>`): an orbiting ball and a
  quad that rises and falls within the shutter. `docs/images/curved_motion.png` shows 2
  samples (chord, no deformation) next to 9 (arc, rise and fall).
- Live viewport test without touching the user's desktop: `test/viewport/` (vp_test.py,
  run_real.sh). **Not on a desktop in use: the second gnome-shell breaks its IBus (dead keyboard,
  2026-12-14).** For interface tests use `tests/viewport/hidden.sh`. Viewport pictures: start a
  private headless compositor with an X server:
  `dbus-run-session` running `gnome-shell --headless --virtual-monitor 1920x1080 --wayland
  --no-x11 --wayland-display=wl-hdtest` and `WAYLAND_DISPLAY=wl-hdtest Xwayland :7 -geometry
  1920x1080 -fullscreen -ac`, then Houdini on DISPLAY=:7 with its own HOUDINI_USER_PREF_DIR and
  a 123.py that builds a scene, picks the renderer and flipbooks the viewport.
  (Rootless Xwayland of headless gnome-shell hangs; use the rootful one. Kill by PID, not pkill -f.)
- Selection: `vp_pick.py` (same setup) adds a point instancer, switches to the
  `scenegraphselect` state, clicks the viewport surface (the `RE_WindowWindow` QWindow) with
  QTest and logs `PICK ok/FAIL` per target to `$VPT_OUT.log`: instancer, ground, background,
  sphere, and the three point instances with `setSelectionPointInstances(True)`. All pass with
  pbrt; the build before patch 3 selects nothing.

- `hython test/hydra_render.py HdPunkRayRendererPlugin out.png test/test_scene.usda`
  (UsdAppUtils.FrameRecorder; `make_scene.py` builds the scene: checker texture, glass via
  MaterialX, gold metal, emissive panel, point-instanced cubes, rect + sphere lights,
  lat-long dome with colored quadrants). 640x467 at 256 spp: about 12 s. `t_pkg.png` was
  rendered with only the Houdini package loaded.
- `hython test/interactive_test.py test/test_scene.usda`: 40 camera moves in 1.3 s with
  restarts, converges, no pbrt processes left behind.
- `blender -b --factory-startup --python test/blender_test2.py -- test/`: the same Blender
  scene in Hydra pbrt and Cycles (`bl_compare.png`, pbrt on top). Camera, HDRI orientation,
  texture orientation and the metal match. pbrt's coateddiffuse is darker, more saturated
  and noisier than Cycles' Principled diffuse.
