# PERFPLAN.md: making Punk Ray faster

Written 2026-12-03 from the theory thread, for working sessions to carry out. Same rules as
CLAUDE.md:
- builds at no more than -j8 inside `systemd-run --user --scope -p MemoryMax=64G -p MemorySwapMax=0`;
- no sudo;
- never install over a `.so` that a running Houdini has loaded;
- never `pkill -f` with a pattern that matches your own command line.

Phases marked **design first** need their design written here and Jens's OK before code, like
GPUPLAN L4 and L16.

**Principle (Jens, 2026-12-05; CLAUDE.md):** physical correctness first. Speed comes from
software, never from approximating the result: every phase here keeps the converged image
unchanged.

Two different costs are being reduced:
- **time to first pixel**, which governs interactive work and look-dev;
- **time to a clean frame**, which governs finals and the farm.

**The overall design lives in `~/dev/punk-manager/ARCHITECTURE.md`** (added 2026-12-03): render
servers, the scene API, the runtime format, the bake worker. This file holds the renderer side
of it: P1 (scene API and live edits), P10 (runtime format), P11 (light groups), P12 (deferred
procedurals). The A-phases there depend on these.

## 0. Already done (don't redo)

- **GPUPLAN L4 A, warm spare process (patch 62).** The GPU keeps a spare process ready, and
  pbrt's 250 ms progress-thread sleep is fixed for every render.
- **GPUPLAN L4 B, persistent session with a camera-only fast path (patch 63).** When only
  Film/Camera/Sampler change, the world is kept. Shaderball camera orbit: **GPU 1.42 → 0.18 s,
  CPU 1.15 → 0.18 s per move**, of which 0.1 s is the debounce.
- **Still a full restart:**
  - every other edit (light, material, object transform, geometry), about 1.1 s on the
    shaderball and far more on heavy scenes;
  - displaced meshes, on every camera move (camera-dependent dicing).
- **L4 B's texture cache is not built.** It needs a process that survives world changes, and
  pbrt never frees a scene: it keeps global Triangle/BilinearPatch mesh lists and arena
  allocations.
- **Already in place:**
  - OIDN (patch 56);
  - the per-pixel variance AOV (patch 73, "feeds adaptive sampling later");
  - render limits and checkpoints with bit-identical resume (patch 85, L16);
  - live render stats with stage times and time to first pixel (L11.1).

## 1. Decisions (proposed: Jens to confirm or change)

| Question | Proposal |
|---|---|
| Where does pbrt run? | **Never inside the artist's process.** Inside Houdini, every pbrt `CHECK`/`LOG_FATAL` abort would take the session down (Karma's problem). pbrt bundles its own OpenEXR, zlib, stb and Ptex, which clash with Houdini's versions. Its thread pool would compete with Houdini's TBB, and its HIP context with Houdini's GPU use. Two hosts: **(a) Houdini/Blender** keep a pbrt child process (as today), driven through the scene API (P1.2); **(b) Punk-Manager's render servers** are their own processes, so they link HdPunkRay and Punk Ray together (ARCHITECTURE.md 3.4). Later, Solaris can also use render servers (ARCHITECTURE A6). |
| How does a host hand the scene to pbrt? | **Through a scene API** (P1.0), modelled on RenderMan's Riley: create/edit/delete calls with handles, not pbrt text and PLY files. Live edits are API calls. The runtime format (P10) is a snapshot of what the API built. |
| Order | P0 (measure) → P1 (scene API, live edits) → P11 (light groups) → P10 (runtime format) → P4 (adaptive sampling) → P2 (texture cache) → P5 (path guiding) → P3 (Embree CPU) → P12, P6, P7, P8. P9 (XPU) is a measurement plus a one-day experiment that can run any time after P0. P0's numbers may change this order: the slowest stage goes first. Punk-Manager's A-phases interleave as in ARCHITECTURE.md section 4. |
| Correctness bar | Every speed-up is checked against a cold render of the same scene: bit-identical on the CPU where the algorithm is unchanged; otherwise within noise (mean within 0.1%, no outliers in a difference image). Section 4 of CLAUDE.md passes after every phase. |

## P0. Profile first

Goal: know where time goes, per scene and per device, before changing anything.

1. **Scenes**, under `tests/perf/` (`.usda` files plus a README with their source; large
   assets referenced from `~/dev/pbrt_hydra`, not committed):
   - the glass shaderball (L4's reference);
   - Typhoon (heavy production-like scene);
   - a pyro shot with fire (NanoVDB, emission);
   - a hair groom (curves);
   - a texture-heavy scene (at least 20 textures, at least 4K, some UDIM);
   - an interior lit through a gap (the hard light-transport case);
   - a displaced mesh.
2. **Time to first pixel, per stage:**
   - export (delegate);
   - parse;
   - texture load and MIP build;
   - shapes;
   - BVH (pbrt) / HIPRT build;
   - lights;
   - first pass.

   Through Hydra (`tests/restart/restart_timing.py` style) and standalone. Edit types: camera
   move, light intensity, material parameter, object transform, geometry deform.
3. **Throughput:**
   - samples per second at a fixed resolution;
   - `--stats` ray counts (camera/indirect/shadow), time per sample, BVH nodes visited per ray;
   - peak RSS.

   For CPU volpath, CPU wavefront and GPU.
4. **Hot spots:** `perf record -g` on CPU volpath and CPU wavefront; `rocprofv3` kernel times on
   the GPU.
5. **Output:** `tests/perf/profile.py` writes a CSV and a short Markdown table into the progress
   log below. Re-run it after every phase: that's how each phase proves its gain.
6. **Includes the P9 measurement** (CPU volpath vs CPU wavefront vs GPU samples per second, same
   scenes).

## P1. Scene API and live edits (GPUPLAN L4 C) — design first

**Goal.** Hosts build and edit pbrt's scene through an API instead of pbrt text and PLY files.
Edits other than camera moves then update the scene in place instead of starting a new pbrt.
Edits reach first pixel in about 0.1–0.3 s even on heavy scenes, and lighting edits in a
render server in about 30–60 ms (ARCHITECTURE.md 3.6).

**The fallback stays.** A full rebuild always remains available: any edit type not handled yet
simply rebuilds, as a declined edit does today. Edit types are added one by one, each a
complete, tested step.

- **P1.0 Scene API.** **Designed in `SCENEAPI.md`** (2026-12-03; Jens: start here, before
  the transport questions).
  - Summary: an entity-level API (`punkray::Scene`, internal and free to change) with handles, pbrt's own parameters
    (`Params` → `ParsedParameterVector`, so every `punkray*` feature is covered without
    per-feature code), explicit transforms, zero-copy buffers, and `Commit()` (a full rebuild
    at first, incremental per change kind later).
  - The text parser keeps `BasicSceneBuilder`; both paths meet at the same `BasicScene`
    entities, which makes bit-identity the parity test.
  - `WriteText()` keeps `pbrt:exportPath`.
  - Steps, tests, coverage checklist and open questions: SCENEAPI.md sections 7–10.
- **P1.1 Freeable worlds.** This is the base for edits and for the texture cache.
  - Each world gets its own memory resource. Extend L4 B's capture: the default pstd resource
    and `CUDATrackedMemoryResource::BeginCapture` cover the whole world.
  - Make the Triangle/BilinearPatch mesh lists per world, not global. Free GPU allocations and
    HIPRT geometry.
  - A world change frees the old one in place, and the process lives on.
  - Unlocks L4 B's **texture cache across worlds** (keyed by file, parameters and mtime;
    budget 25% of RAM; oldest first out).
  - **Check:**
    - RSS flat over 100 alternating world changes (CPU and GPU);
    - an AddressSanitizer CPU build clean;
    - a second world with the same textures skips the texture stage.
  - **Status 2026-12-04, CPU part done** (pbrt patch 92, SCENEAPI.md step 5a): CPU worlds
    freed (mesh lists cleared per world via the world-cache registry rather than made per
    world); RSS flat over 50 rebuilds; ASan clean, including 74 scenes in one process. Left:
    the GPU part and the texture cache across worlds (caches are cleared per world now).
  - **GPU part done 2026-12-05** (pbrt patch 93, SCENEAPI.md step 5b): capture sets, process
    memory, arena reset, HIPRT and texture objects freed; tracked and device memory flat over
    50 rebuilds; 74 scenes in one GPU process identical. Left: the texture cache across worlds.
  - **Texture cache done 2026-12-05** (pbrt patch 94, SCENEAPI.md step 5c): P1.1 complete.
    Shader-ball light edit: pbrt's world 1.0 -> 0.16 s CPU, 1.1 -> 0.47 s GPU (edit 0.35 s CPU,
    0.63-0.98 s GPU). Not with `--gpu-memory device` (the arena stays per world).
- **P1.2 HdPunkRay on the API.** The delegate calls the API instead of writing text and PLY
  files. Hydra's dirty bits map directly to `Edit` calls.
  - **Houdini/Blender (child process):** the API calls are serialized over the existing
    socket. Big buffers (points, normals, UVs, primvars) go through shared memory (`memfd` +
    `mmap`, file descriptor passed over the socket), not files.
  - **Render server (Punk-Manager):** the same calls, direct and in-process. Keep one code path
    with two transports (direct or serialized), not two delegates.
  - Debug mode `PUNKRAY_VERIFY_EDITS=1` renders a cold copy after every edit and compares.
  - `pbrt:exportPath` keeps working: it writes the scene text from the API's state.
- **P1.3 Lights.** This is the first edit type, because Punk-Manager's lighting work depends on
  it.
  - Change, add and remove lights.
  - Rebuild the light list, the light sampler (BVH light sampler: cheap) and the light-linking
    masks (patches 9, 31).
  - CPU and wavefront/GPU light arrays.
  - Area lights on meshes (patches 46, 47) also touch geometry: rebuild at first.
  - **For interactive drags:** keep camera-ray first hits from the last pass (positions,
    normals, material handles per pixel) and restart from them while only lights change. The
    camera rays don't change, so their traversal is skipped. Render at reduced resolution while
    a drag is in progress (a host setting) and refine on release.
- **P1.4 Materials and textures.**
  - Rebuild the edited materials (including MaterialX graphs) and swap material handles in
    place. On the CPU the primitives hold them; on wavefront/GPU, the per-geometry records do.
    Add one indirection (a material table) if swapping in place is unsafe.
  - Texture edits reuse P1.1's cache.
  - A displacement change is a geometry edit (P1.6).
- **P1.5 Object transforms.**
  - Today the delegate bakes transforms into meshes. Instead, put every non-instanced prim in
    object space under a single-instance prototype, so a transform edit is a top-level update:
    CPU top-level BVH rebuild over instances (small), HIPRT scene (top-level) rebuild.
  - **Measure first** what everything-as-instance costs in traversal. If it's more than about
    5%, keep baking for static objects and promote a prim to an instance on its first
    transform edit.
  - This layout (prototypes + instance tables) is also what the runtime format stores (P10).
  - Motion-blurred transforms use the existing N-key code (patch 6).
  - **Status 2026-12-05:** steps 9–10 (patches 100–101) keep render-space triangles with a BVH
    or HIPRT geometry per shape, rebuilding the moved shape. CPU move 0.27 s per edit (commit
    0.07 s); GPU 0.44–0.6 s (first edit 0.62 s), down from 1.64–3.0 s.
  - **P1.5a Profile the GPU move (Jens, 2026-12-05).** Break the 0.44–0.6 s into: re-creating
    the shape, HIPRT geometry build, the two HIPRT scene builds, light preprocessing, uploads,
    synchronisation and waits, first pass. Same breakdown on the CPU's 0.27 s. Log it here
    before P1.5b, so the gain is measured. **Done 2026-12-05** (Progress below).
  - **P1.5b Promote to instance on the first transform edit (Jens, 2026-12-05).** When a
    static top-level shape's transform changes for the first time, the commit:
    1. re-creates it once in object space;
    2. puts it under a single-instance prototype with the new transform as its frame (CPU:
       a pbrt `TransformedPrimitive`/instance under the top level; GPU: a HIPRT instance frame
       instead of an identity frame);
    3. leaves its geometry and BVH untouched for later moves.

    Later moves of that shape change only the frame: a top-level rebuild (CPU BVH over roots;
    HIPRT scene build) plus the lights' bounds. Expected: milliseconds per move, below the
    CPU's current 0.27 s on both devices.
    - This happens at the same moment the GPU already switches from flat geometries to
      per-shape geometries (step 10), so a session that never moves anything keeps full speed.
    - Emissive shapes (area lights) need the light's transform updated with the frame; they
      come in the same step or right after, with their own test.
    - **Test bar:** promoted shapes are no longer bit-identical to a cold build (hits are
      computed in object space). They're compared against cold builds within float tolerance
      (L4 B's tolerance), and a cold build of a scene with the shape *authored* as an instance
      must match bit-identically. The principle holds: the converged image doesn't change, only
      rounding.
    - Measure traversal cost with many promoted shapes. The 5% question (open question 3) now
      only applies to moved shapes.
- **P1.6 Geometry edits.**
  - Deformation: same topology, refit or rebuild that prototype's BVH (CPU) or geometry
    (HIPRT), then the top level.
    **Done 2026-12-06 (patch 119, SCENEAPI "P1.6"):** meshes ("trianglemesh"/"plymesh" with
    "P"/"N" buffers; not emitters, displaced, diced, graph or motion-blurred meshes). The
    first deformation remakes the shape (arrays of its own); later ones copy the new
    render-space points and normals into its mesh and refit its BVH, which is rebuilt when
    its interior area exceeds 2x the first refit's (PUNKRAY_REFIT_GROWTH). HIPRT: the first
    refit builds the geometry without spatial splits, later ones update it. 2M-triangle grid
    commit: CPU 0.17 -> 0.05 s, GPU 0.32 -> 0.11 s; shaderballs gold ball CPU 0.016 ->
    0.009 s, GPU 0.03 -> 0.021 s. Still open: deforming emitters and the cases above
    (remade as before), and the Shape::Create of the new data (about half the CPU refit's
    time) could write into the mesh directly.
  - Topology change: rebuild that prototype.
  - Displacement: re-dice past a threshold of camera change instead of on every move.
    **Done 2026-12-06 (delegate only, SCENEAPI "P1.6 dicing"):** each displaced geom keeps
    the camera it was diced for while the current one is close for its world bounds
    (`pbrt:dicingCameraTolerance`, 0.25): nearest-point pixel footprint within 1/(1+t) to
    (1+t)^2, and the new window, seen from the kept camera plus parallax, inside pbrt's 10%
    dicing margin. Displaced shaderball orbit, commit 0.24-0.31 s -> 3-7 ms; time to the new
    image CPU 0.45 -> 0.18 s, GPU 0.54 -> 0.28 s; 256-spp images with the kept dicing equal
    fresh dicing's for 1.5 degree drifts.
    **2026-12-08 (patch 128):** a dicing camera (`pbrt:dicingCamera` / Karma's
    `karma:global:dicingcamera`, viewport and husk) and `pbrt:freezeDicing` keep the dicing
    through any camera move; dicing is in world space, so re-dicing in a persistent session no
    longer measures from the first camera's render origin.
- **P1.7 Other prim types.** Volumes (NanoVDB swap), curves, points, Gaussian splats,
  implicit/subdiv. Until each is done, it rebuilds.
  **Done 2026-12-06 (patch 120, SCENEAPI "P1.7"):** a survey found curves, points, splats,
  implicits and subdivision meshes already made again alone (P1.5). Media are now made again
  in place (parameters; a move sets only the transform): pyro move commit 34 -> 2-3 ms CPU,
  ~0.12 s -> 7 ms GPU. GPU curves were slow (one managed allocation per object, a HIPRT
  geometry per curve): hair world 7.9 -> 0.2 s, edit commit 2.1 -> 0.05 s. A VDB file swap
  (a sequence's frames) never reached pbrt (the volume wasn't synced): the delegate resolves
  its fields again when writing; now a "media" commit. Open: a NanoVDB parameter edit reads
  the file again (30-40 ms on pyro); instanced prims (prototypes) and motion-blurred shapes
  still rebuild.
- **P1.8 Render-server mode.**
  - Package HdPunkRay + Punk Ray so a host process (Punk-Manager's `serve`, ARCHITECTURE A1)
    can link both and drive them with a USD stage.
  - Hide the bundled libraries pbrt carries (`-fvisibility=hidden`, version scripts), so a host
    that links OpenEXR itself isn't affected.
  - Turn pbrt's fatal errors into error returns where a server can recover. Where it can't, the
    server process dies and the app respawns it; that's acceptable, and why servers are
    separate.
  - **Not** linked into Houdini: Houdini stays on the child process until ARCHITECTURE A6
    makes it a client of a render server.
  - **Done 2026-12-06** (pbrt patch 121, SCENEAPI.md "PERFPLAN P1.8"): `libpunkray.so` /
    `libpunkray-hip.so` export only `punkray_inproc_*` and serve the scene API stream on a
    socket the host holds; HdPunkRay uses it with `PUNKRAY_IN_PROCESS=1` (not in Houdini's
    GUI). pbrt's ErrorExit during a Commit comes back as its error (bad parameters, missing
    files, unknown types; also in parallel loops and async jobs) and the next Commit builds
    the world again. Renders in-process are byte-identical to the executable's (CPU, GPU,
    and through the delegate in hython). Open: CHECK failures and errors during a render
    still end the process; the stream still goes through a socket in-process (buffers of 64
    KiB and more as memfds; direct calls if it ever measures as a cost).
- **P1.9 Prims added and removed on a kept world** (2026-12-15, patch 181).
  - Every Hydra prim add or remove rebuilt the world: shapes, materials and textures were
    named by position (a removal moved every later one) and all of them were in the world key.
    The delegate also creates a material with each new prim and deletes it with the prim.
  - Shapes are matched by id (`MatchShapes`): the world's per-shape maps are keyed again by the
    new positions, an added shape takes a new top-level slot, a removed one's slot is emptied
    (pbrt's BVH, Embree and HIPRT already skip empty roots; the CPU, wavefront and Embree root
    lists grow). A Reset (TextScene's Replace: new ids) still matches by position.
  - Textures, materials, media and prototypes keep their number from their first build on
    (Reset numbers again from 0), so a deletion renames nothing.
  - "Free" objects leave nothing in the world key: a shape made again alone without nesting,
    media, emission or splats; a texture that doesn't displace; a material without a normal
    map (not interface/none). Their type is in their own bytes: made again as another class,
    the world is built again (as before). New textures and materials are made into the kept
    world first (`PunkRayAddCPUTexture`, `PunkRayAddCPUMaterial`); on wavefront worlds a new
    material must fit the launched kernels (`PunkRayWavefrontMaterialFits`). Removed ones stay
    in the world, unused, until the next full build.
  - `--log-level verbose` names why a commit built the world again ("the world is built
    again: ...").
  - shaderballs (the edit stream, a stand-in dome image), whole commit:

    | | CPU wavefront | GPU |
    |---|---|---|
    | prim added | 0.241 -> 0.009 s | 0.994 -> 0.024 s |
    | prim removed | 0.240 -> 0.102 s | 1.111 -> 0.017 s |

    Final images pixel-identical to a full rebuild's on both. The CPU removal is Embree
    rebuilding its group of never-edited shapes (the removed one was in it; a shape's first
    edit costs that once).
  - The four P9b streams recorded again with patch 181 (their own dome images), commit time,
    median of 3, product cache on (gpu_work/p9b/timing3.md; before = timing2.md, patch 179):

    | scene, edit | CPU wavefront | GPU | CPU volpath |
    |---|---|---|---|
    | shaderballs, prim added | 0.215 -> 0.008 s | 0.850 -> 0.023 s | 0.009 s |
    | shaderballs, prim removed | 0.221 -> 0.094 s | 0.834 -> 0.017 s | 0.106 s |
    | rock, prim added | 0.144 -> 0.007 s | 0.495 -> 0.018 s | 0.008 s |
    | rock, prim removed | 0.133 -> 0.007 s | 0.507 -> 0.013 s | 0.008 s |
    | rock, texture removed | 0.143 -> 0.006 s | 0.501 -> 0.015 s | 0.008 s |
    | cubes (5000), prim added | 0.193 -> 0.030 s | 0.482 -> 0.044 s | 0.028 s |
    | cubes (5000), prim removed | 0.196 -> 0.035 s | 0.498 -> 0.045 s | 0.034 s |
    | pyro, prim added | 0.111 -> 0.008 s | 0.434 -> 0.014 s | 0.009 s |
    | pyro, prim removed | 0.110 -> 0.007 s | 0.417 -> 0.014 s | 0.009 s |

    No edit in the streams builds the world again now (only "open"). The slowest kept edit
    left is shaderballs' first rigid move (0.11 s CPU, 0.37 s GPU: the shape's first move
    promotes it to an instance of its own, and on the CPU it also leaves Embree's never-edited
    group), then rock's camera move (0.06 / 0.10 s, displacement diced again for the new
    camera).
  - GPU numbers above were taken with punkray's default `--bvh-quality quality`; the delegate
    runs `fast`. `edit_timing.py` uses `fast` now (`--bvh-quality` to change it). Again with
    `fast` (2026-12-15, gpu_work/p9b/timing4_gpu.md, median of 3, product cache on): commits
    the same or faster everywhere (opens 0.43 / 0.23 / 0.20 / 0.19 s for shaderballs / rock /
    cubes / pyro, were 0.48 / 0.26 / 0.23 / 0.21); shaderballs' first rigid move 0.372 ->
    0.202 s. Renders unchanged on rock, cubes and pyro; shaderballs 0.365 -> 0.39 s (fast's
    trees, +7%).
  - Where the GPU's first rigid move goes: the GPU world is one flat HIPRT geometry until the
    first shape edit, which builds a geometry per shape: 54 on shaderballs (13 balls x 4
    meshes of 11.5k-96k triangles), 0.17-0.30 s for the 2.9M triangles that took 0.13-0.24 s
    as one geometry. Each costs 1-9 ms with `fast` (with `quality` 12-62 ms; the product
    cache helps `quality` only: a 93k-triangle product loads in about the time `fast` builds
    it; meshes under 16k triangles have no product). Two ways down, for Jens to pick:
    (a) one `hiprtBuildGeometries` call for all of them (one temporary buffer, one sync, then
    compaction; HIPRT still runs its builders one after another above 512 primitives, so
    this saves only our per-geometry allocations and syncs); (b) the GPU twin of Embree's
    never-edited group: keep the flat geometry, build only the moved shape, and drop its old
    triangles from the flat one (collapse them and refit: `fast` builds have no spatial
    splits, so the flat geometry could be built refittable, but then isn't compacted: about
    40% more memory for it). (b) makes the first move cost about one shape's build plus a
    refit of the flat geometry (not measured).
  - Tests: PunkRayAPI.ChunkEdits adds a ball, removes one at the end and one before others,
    and remakes two chunks, all in place now (against cold builds; volpath, CPU wavefront,
    GPU).
  - Still built again: emitters, splats, shapes with nesting or media, instances and
    prototypes, motion-blurred shapes, normal-mapped materials, displacement textures, the
    L2 arena (device memory), path recorder worlds.

- **P1.10 The GPU's never-edited group** (2026-12-15, patch 182; option (b) above, Jens).
  - The first HIPRT build of an API world is still one flat geometry, now built refittable
    (and compacted: HIPRT's update works on the nodes and header alone, which compaction
    copies) with its vertices kept on the device. It stays as the group of shapes never
    edited, as Embree's on the CPU (P3.3). A shape that changes leaves it: its slots in the
    group's prims copy point at an empty BVH (a stale hit finds nothing), its triangles
    collapse to the centre of their box, its custom leaves get inverted boxes, and the
    group is refit; the shape gets geometries of its own as before. Every other path
    (promoted instances, P1.6 refits, P1.9 adds and removes) is unchanged. A whole rebuild
    (P1.7) makes a new group over every shape. Off under `--bvh-quality quality` (spatial
    splits can't be refit: the old per-shape switch) or with `PUNKRAY_HIPRT_GROUP=0`.
  - Where the collapsed triangles go decides render time. One vertex of the shape for all
    of them stretched every node mixing the shape with others across it (shaderballs
    +16-40% after the move); each triangle to its own vertex kept the dead subtree at full
    size (rock +20% after its camera move re-dices it); the centre of the shape's box is
    neutral on all four streams.
  - HIPRT instance scenes are built without spatial splits now: the quality builder cut the
    scene-wide group instance into pieces around a small cube added inside it, each
    traversed again (+15% render time). No change without the group.
  - Triangle geometries are built without an index buffer (HIPRT reads consecutive
    triples; 35 MB at 2.9M triangles), which pays for keeping the group's vertices: opens
    take as long as before (shaderballs 0.431 -> 0.432 s).
  - Four streams on the GPU, `fast`, median of 3, product cache on (gpu_work/p9b:
    timing5_gpu.md against timing4_gpu.md): shaderballs' first rigid move commit 0.202 ->
    0.049 s (first image 0.623 -> 0.460 s). Slower, by the group's refit: removing a shape
    still in the group 0.014 -> 0.031 s, rock's camera move (the first re-dice, its rocks
    leave the group) 0.099 -> 0.115 s. Other commits within 8 ms, renders no slower.
  - Tests: `pbrt_test --gpu --bvh-quality fast` (new option, as pbrt's) and without it, and
    `--gpu-memory device`, PunkRayAPI* and GPUBackend*: all pass but the three
    DeferredProcedural* tests in device mode, which fail on patch 181 too (open). Final images of the shaderballs stream pixel-identical
    with the group on and off.

- **P1.11 Dicing in parallel** (2026-12-15, patch 183; rock's camera move).
  - rock's camera step moves the camera about 0.11 units at 1.3 units from the rocks: past
    the dicing camera's tolerance, so both rocks are diced again, rightly. 0.10 of the
    0.15 s that took (CPU) was the refinement, one thread per mesh, 0.018 s the grouping
    of vertices by position.
  - Each base triangle's refinement depends on its own corners alone, so they are refined
    in parallel and then numbered in the old order; only vertices on the base mesh's edges
    need a table. Diced meshes are byte-identical to patch 182's (rock's six, and scalar
    and vector displacement in tests/displacement's first scene).
  - rock, no product cache (a camera position is new in real use; the cache only helps when
    the stream is played again), median of 3, commit: camera move GPU `fast` 0.238 ->
    0.145 s, CPU wavefront 0.180 -> 0.077 s; open 0.351 -> 0.266 / 0.196 -> 0.095 s; rigid
    move 0.159 -> 0.084 / 0.145 -> 0.056 s; deformation 0.169 -> 0.093 / 0.149 -> 0.059 s
    (gpu_work/p9b: timing5_nocache.md, timing7_nocache.md).
  - Left in the GPU's camera move: HIPRT 0.066 s (two 0.5M-triangle geometries, and the
    refit of a group whose triangles have nearly all left), pbrt's own BVH of the two
    0.033 s (needed for edge hits), dicing 0.035 s.
  - Tried, not adopted: the per-shape HIPRT builds in one batch (branch `hiprt-batch` in the
    pbrt checkout). With the group an edit builds one or two geometries, so no edit stream
    changed; 54 at once (shaderballs, group off) took 0.165 s against 0.146 s one by one.

**Checks for every step:**
- an edit vs a cold render of the edited scene: CPU volpath bit-identical apart from L4 B's
  known render-origin rounding (mean within 0.05%); wavefront CPU and GPU the same;
- RSS flat over 100 edits;
- ASan clean;
- Houdini live: drag a light, tweak a material, move an object, scrub a deforming mesh; picks
  still 7/7;
- section 4 unchanged.

## P2. Texture cache with tiled textures — design first

Goal: stop loading every texture at full resolution with its whole MIP pyramid at load. Load
only the tiles and levels that rays actually hit, inside a memory budget.

- CPU: OIIO `TextureSystem` reading tiled, pre-mipped `.tx`/tiled EXR, with mip level chosen
  from pbrt's ray differentials.
- Auto-convert: the delegate converts untiled images to `.tx` in a cache folder the first time
  it sees them (as Arnold and Karma do), keyed by path, mtime and colour-space settings.
- Keep pbrt's own `MIPMap` path as the fallback and the reference.
- **Check OIIO availability.** Houdini ships it (check the library name and version in
  `$HFS/dsolib`); the standalone `punkray` needs its own build (Apache-2.0, add to NOTICE). Pick
  one version both can use, or keep pbrt's path in the standalone.
- GPU: later, as a tile pool / virtual-texture cache. Until then the GPU uses pbrt's in-memory
  MIPMaps (with P1.1's cache, at least only once per process).
- Colour: OCIO/colour-space handling must match today's (`image colorspace`, patch 36).
- Check:
  - texture-heavy scene: load stage time and peak RSS before and after;
  - images within noise of the MIPMap path (filtering differs slightly: document it).

**P2 design (2026-12-10, proposed).**

Measured first (`texture wall`: 32 quads, each with its own 4K texture: 24 8-bit PNGs and
8 half EXRs, 1.3 GB of files; 640x400, 16 spp, CPU):

| | today |
|---|---|
| texture stage (32 threads) | 1.6 s |
| resident image maps (`--stats`) | 2.50 GiB |
| peak RSS | 7.6 GB |
| render | 0.2 s |

- Each quad covers about 70 pixels, so the render reads MIP levels around 64x64: a few KB
  per texture out of ~80 MB.
- The peak is GeneratePyramid: every image is converted to float (192 MB at 4K RGB) while
  its pyramid is built, and the loads run in parallel.
- Since P1.1 (patch 94) a process keeps textures across worlds, so what's left is the
  first load, the memory and the peak.

Two ways to do it:

- **A. OIIO TextureSystem** (the plan above).
  - Reads `.tx` and every format.
  - Filtering is OIIO's, not pbrt's EWA: images differ from the MIPMap path.
  - Houdini's OIIO is `HOIIO_v2_5` (namespaced, needs $HFS at run time). The standalone, the
    Blender flavor and in-process libpunkray would need OIIO built from source with its
    dependencies (libtiff, libjpeg, OpenEXR, ...).
  - The GPU can't use it.
- **B. Punk Ray's own tile cache (proposed).**
  - pbrt's `MIPMap` reads texels through a cache of 64x64 tiles instead of whole levels.
  - The tiles come from a tiled pyramid file that holds pbrt's own `GeneratePyramid` output.
    Texels and filtering are therefore unchanged: images bit-identical to today's, evicted
    or not.
  - Conversion happens on first sight, one image at a time, into a cache dir keyed by path,
    mtime, size, encoding, colour space and wrap mode, as Arnold and Karma do.
  - Memory budget: `PUNKRAY_TEXTURE_CACHE_MB` (P1.1's), with clock eviction and lock-free
    lookups for resident tiles.
  - No new dependency: pbrt's own readers and OpenEXR.
  - The same tiles later feed a GPU tile pool.
  - `.tx` (TIFF) input isn't read directly. The Houdini delegate can convert it with
    Houdini's OIIO, and the source image is used where there is one.

**Steps (B):**

- **P2.0:** cap concurrent pyramid builds by memory. This lowers the peak today, on its own.
- **P2.0 results (2026-12-10, pbrt patch 136, local).**
  - Done independently of the A/B choice: pyramid builds share `PUNKRAY_PYRAMID_BUDGET_MB`
    (4096 by default; an image larger than the budget is built alone).
  - Two smaller changes: `ConvertToFormat` runs its rows in parallel, and an image already
    in R, G, B order isn't copied.
  - Texture wall: peak RSS 7.8 -> 5.9 GB, texture stage 1.55 -> 1.62 s. With a 2048 MB
    budget: 5.2-5.3 GB and 1.75 s.
  - Pixels unchanged against the old binary: the wall, plus RGBA non-power-of-two PNG with
    alpha, 1-channel float EXR, float EXR with EWA filtering, gray PNG.
  - The rest of the peak is decoded originals and the pyramids themselves (2.5 GB): that
    part is P2.1-P2.3's.
- **P2.1:** tiled pyramid file plus converter (`punkray-imgtool maketiles`). Tiles must equal
  GeneratePyramid's levels.
- **P2.2:** tile-cached `MIPMap` on the CPU. Bit-identical on the 80 delegate scenes and the
  texture wall, with a tiny budget.
- **P2.1-P2.2 results (2026-12-10, pbrt patch 137, local).** Jens chose B.
  - `PUNKRAY_TILED_TEXTURES` (off by default for now; `1` = `~/.cache/punkray/tiles`, or a
    directory). The first load writes the texture's pyramid (pbrt's own levels) to a tile
    file; later loads memory-map it.
  - Levels of 64x64 and up are stored in 64x64 tiles. `Image::PunkRayExternal` gives a
    tiled `PixelOffset` over read-only pixels it doesn't own, so the lookups are pbrt's own.
  - The file is keyed by absolute path, mtime, size, encoding and wrap mode.
  - Not used on GPU runs, with `--disable-image-textures`, or for colour spaces and
    encodings without a name (those keep the in-memory path).

  | texture wall (32 4K textures) | today | tile files, first load | tile files, later loads |
  |---|---|---|---|
  | texture stage | 1.55 s | 1.78 s | 0.003 s |
  | peak RSS | 7.8 GB | 6.5 GB | 49 MB |
  | whole run | 1.85 s | 2.02 s | 0.22 s |

  - Bit-identical: the texture wall, the format variants, and the 43 delegate scenes with
    image textures (`gpu_work/scenes.txt`), each with tile files off, cold and warm.
    `PunkRayAPI` 37/37 off, cold and warm.
  - A GPU run with tile files set ignores them.
  - **Deviation from the design: no own clock-evicted budget.** The kernel keeps only the
    pages rays touch (clean, file-backed, dropped under pressure; `MADV_RANDOM`). P1.1's
    budget counts mapped textures by pixel size, so it still evicts them; re-mapping is
    ~0.1 ms.
  - Files are uncompressed: 2.6 GB on disk for the wall (1.3 GB of PNG/EXR).
  - Open:
    - The cache dir has no size cap or cleanup.
    - The first load still decodes the whole image.
    - `.tx` input, UDIMs and the delegate are P2.3.
- **P2.3:** convert at load, cache dir, UDIM tiles, delegate.
- **P2.3 results (2026-12-10, pbrt patch 138, local).**
  - pbrt: `--tiled-textures <dir|1|0>`, and a cap on the tile dir: `PUNKRAY_TILED_TEXTURES_MB`
    (20480), least recently used files first, stale temp files removed. Cap test:
    1000 MB -> 897 MB on disk, same image.
  - The delegate passes `--tiled-textures` to every pbrt it starts. It is on by default,
    under `~/.cache/punkray/tiles`, as the P10.6 product cache is; `PUNKRAY_TILED_TEXTURES=0`
    turns it off, or names another dir. Bit-identical, so on by default changes no image.
  - husk on a USD texture wall (32 4K UsdUVTextures, 640x400):

    | husk | off | cold | warm |
    |---|---|---|---|
    | wall time | 12.4 s | 12.1 s | 9.8 s |
    | peak RSS (largest process) | 6.5 GB | 6.7 GB | 0.69 GB |

    Images bit-identical; 0 "hdpbrt failed". Warm is what every later frame and session
    on the same textures gets, e.g. a farm running one husk per frame.
  - Regressions pass: `camera_moves.py` (cpu, cpu-wf, gpu), `tests/limits/run.sh` (with GPU
    and husk), `tests/guiding/run.sh`, husk on `tests/test_scene.usda` (off, cold and warm
    identical).
  - Not done, proposed as their own items (new features, not speed):
    - `.tx` input: the Houdini delegate converting it with the HDK's image library.
    - UDIM textures: the delegate reports `<UDIM>` paths and uses the input's value today.
- **P2.3b: UDIM and `.tx` (2026-12-10, pbrt patch 139, local; Jens: "textures including
  udim").**
  - pbrt: imagemap filenames with `<UDIM>`, `%(UDIM)d` or `<UVTILE>` load the matching
    tiles.
    - Each tile clamps at its edges and goes through the texture cache and tile files.
    - A missing tile reads `"float punkraydefault"`, in the working space like any
      constant.
    - GPU runs use the software path.
    - A set equals one quad per tile to float rounding (0.001% of pixels over 1e-3, at
      tile corners). CPU wavefront and GPU give the same means.
  - Delegate: `<UDIM>`/`<UVTILE>`/`%(UDIM)d` paths are accepted when a tile exists.
    UsdUVTexture `fallback` and MaterialX image `default` become the missing-tile value.
  - Against Karma (husk, `tests/textures/udim.usda`): tiles within 2.2%, and the
    missing-tile fallback within 0.5%.
  - Houdini flavor: `.tx`, `.tif`/`.tiff` and `.rat` (materials, rect and dome lights)
    are converted with the HDK's `IMG_File::copyToFile`.
    - 8- and 16-bit images become PNG, which keeps the material's encoding; half and
      float become EXR.
    - The converted files go to `~/.cache/punkray/converted` (`PUNKRAY_CONVERTED_IMAGES`),
      tile by tile for sets, and are converted again when the source is newer.
    - Results: a `.tx` UDIM set and a `.tif` render bit-identical to their PNG sources;
      a half `.tx` equals its top level as read by OIIO; a `.tx` dome is bit-identical.
    - Not converted in the Blender flavor (it warns as before).
  - Non-UDIM textures are unchanged: the 43 delegate texture scenes are bit-identical to
    patch 137.
  - Test: `tests/textures/run.sh` (pbrt and husk).
  - Open:
    - The conversion cache has no cap.
    - A tile edited during a live session is only picked up when the world is rebuilt.
    - Pre-existing: MaterialX images without a colour space are read as linear (Typhoon's
      rule); Karma decodes 8-bit PNGs as sRGB.
- **P2.4:** measurements: the texture wall, and a 200-tile UDIM set; first load, peak RSS,
  render time with a small budget.

## P3. Embree on the CPU — design first

Goal: faster CPU traversal and builds, native round curves and motion-blur BVHs.

- Embree 4 as the CPU aggregate (BVH4/8, SIMD). Triangles, bilinear patches and curves are
  native; pbrt's analytic shapes, displacement and splats go through user geometry.
- Motion blur: Embree's multi-segment motion BVH replaces patch 5's per-time-step handling on
  the CPU.
- 4.5.0 SYCL is already downloaded (`src/embree-sycl`, GPUPLAN S1) and contains the CPU
  library. Check the licence (Apache-2.0) and add it to NOTICE.
- Keep pbrt's BVH as the fallback: `pbrt:accelerator` = `bvh` or `embree`.
- Check:
  - bit-identity is not expected (different intersection order and precision); within noise;
  - hair groom and Typhoon traversal time and build time before and after;
  - light linking and the per-ray filters (patches 9, 27, 57) still work. They become Embree
    filter functions, as the HIPRT ones did (GPUPLAN L5 note).

**P3.0 measurements and design (2026-12-10).**

- Profile: CPU volpath at 32 spp, sampled with an LD_PRELOAD SIGPROF sampler (`perf` is
  blocked here: `perf_event_paranoid` 4, no sudo). Shares of CPU time:

  | scene | traversal + intersection | materials | sampling/spectra/film | media |
  |---|---|---|---|---|
  | shaderballs | 35% | 23% | 19% | 0% |
  | skin | 34% | 13% | 31% | 1% |
  | hair | 21% (+ part of the 15% unattributed) | 19% | 18% | – |
  | volumes | 12% | – | 41% | 19% |
  | transmission | 10% | 34% | 24% | 0% |

- **Found on the way: P3.0 Sobol (pbrt patch 140, done locally).** `SobolSample` was
  11-25% of all CPU time: ZSobol asks only for dimensions 0 and 1, and each call XORed one
  matrix column per index bit, with a branch per bit. Host code now uses byte tables
  (2 x 7 x 256 words), giving the same bits. Wall time at 32 spp: shaderballs 18.9 -> 17.1 s,
  hair 16.4 -> 15.1, skin 9.5 -> 7.8, transmission 6.1 -> 5.4, volumes 2.3 -> 1.8 (A/B from
  the same source). Results:
  - the 43 delegate texture scenes are bit-identical;
  - camera_moves (cpu, cpu-wf, gpu) passes;
  - tests/limits passes;
  - the sampler and PunkRayAPI tests pass.
  GPU device code keeps the loop.
- **What Embree can win:** traversal is at most a third of CPU time. Embree traversal is
  typically 1.5-3x faster than pbrt's BVH. That makes about 12-23% on shaderballs and skin,
  5-8% on transmission and volumes. Hair gains more only if its curves go native.
- **Embree build:** the downloaded 4.5.0 SYCL package's `libembree4.so` needs `libsycl`.
  Embree will instead be built from source, CPU-only:
  - static, with tasking on the oneTBB we already have;
  - ISAs SSE4.2/AVX2/AVX-512 (Zen 5 has AVX-512);
  - Apache-2.0, added to NOTICE.
- **Design:**
  - `EmbreeAggregate` is a Primitive at the root of CPU worlds. Wavefront's CPUAggregate
    uses it too; GPU worlds keep HIPRT.
  - Triangle meshes: native, sharing pbrt's vertex and index arrays (no copy). A hit maps
    geomID/primID to pbrt's GeometricPrimitive and calls the triangle's own
    `InteractionFromIntersection` with Embree's barycentrics. Shading, primvars, ids,
    nesting and the terminator lift are therefore unchanged, and pbrt's error bounds keep
    the ray offsets.
  - Bilinear patches, curves, analytic shapes and splats: user geometry calling pbrt's own
    intersection, so they look identical.
  - Alpha cut-outs and splat acceptance are intersection filters. Linking, thin walls and
    nesting stay in the integrator, as they are now.
  - Instances: Embree instances.
  - Two-key motion: Embree motion instances (quaternion decomposition, like pbrt's
    AnimatedTransform). N-key motion: N-1 time segments.
  - Deforming meshes: motion triangles, with the same linear blend as patch 5.
  - Live edits (P1.3-P1.7): one Embree geometry per top-level shape under a top scene.
    Deformation uses `RTC_BUILD_QUALITY_REFIT`. Embree BVHs can't be written to the
    product cache (patch 127); they build fast enough not to need it.
  - Selection: `pbrt:accelerator` = `bvh` | `embree`.
- **Not bit-identical:** Embree's triangle test gives different t and barycentrics in the
  last bits. Checks:
  - `tests/gpu/compare_backends.py` (RMSE within the noise floor, all 80 scenes);
  - the Typhoon suites;
  - camera_moves;
  - the soak test.
- **Estimate:** 4-6 days, as planned.
- **Decided (Jens, 2026-12-11):** build it, opt-in. `pbrt:accelerator` defaults to `bvh`
  until every comparison passes; then Jens picks the default. Curves first go through pbrt's
  own curve code as user geometry (same look); native round curves can come later as an
  explicit option.

**P3.1 Embree aggregate (2026-12-11, pbrt patch 141, local).**

- Embree 4.5.0 is built from source: CPU-only, static, TBB tasking over our oneTBB,
  AVX-512. Open PGL carries a copy of Embree's system code (68 symbols defined twice),
  so Embree's internal namespace is renamed with `-Dembree=punkray_embree`. Both
  `scripts/build.sh` (`EMBREE=0` skips it) and the local build do this. Added to NOTICE,
  together with Open PGL and oneTBB, which were missing.
- `EmbreeAggregate` (`cpu/punkrayembree.h/.cpp`) is an eighth Primitive type, laid out
  like the HIPRT traversal:
  - static alpha-free triangles are one Embree triangle geometry;
  - static instances of a BVH (pbrt's object instances) are Embree instances of their
    prototype's leaves;
  - everything else is user geometry calling the pbrt primitive's own `Intersect` and
    `IntersectP`: curves, quadrics, bilinear patches, splats, alpha, moving and N-key
    instances.
- The hit Embree finds is made again by pbrt's own code for that one primitive
  (`PunkRayFromLeaf` for instances). So shading, primvars, ids, nesting, emitters and the
  terminator lift all see pbrt's SurfaceInteraction.
  - When pbrt's watertight test misses a triangle Embree hit (an edge: 5-540 per showcase
    render), Embree's barycentrics are used (`PunkRayFinishOpaque`).
  - Shadow rays trust Embree's triangle test.
- `Accelerator "embree"` (`"string quality"` low|medium|high, `"bool instances"`). It falls
  back to `bvh` on GPU runs and in builds without Embree (with a warning).
  - Scene API worlds with Embree don't keep per-shape roots, so shape edits rebuild the
    world. Light, material and texture edits stay in place.
  - Delegate setting `pbrt:accelerator` = bvh (default) | embree, in Houdini's .ds files
    and the Blender panel.
- Results, 32 spp, wall time:

  | scene | bvh | embree | speed-up |
  |---|---|---|---|
  | skin | 7.77 s | 5.65 s | 1.38x |
  | shaderballs | 16.67 s | 12.61 s | 1.32x |
  | hair | 14.74 s | 13.51 s | 1.09x |
  | transmission | 5.35 s | 5.20 s | 1.03x |
  | volumes | 1.81 s | 1.80 s | 1.0x |

  - On the 80 delegate scenes (16 spp), at most 0.10% of pixels differ from bvh (the rest
    are bit-identical), and every image mean agrees to 1e-5.
  - The CPU wavefront integrator gives the same results.
  - Tiny scenes are up to 0.02 s slower (Embree's build).
- Checks:
  - bvh output is bit-identical to before (43 texture scenes);
  - PunkRayAPI tests and camera_moves (cpu, cpu-wf, gpu) pass;
  - the HIP build still compiles (device code: stubs);
  - the soak test with `pbrt:accelerator=embree` (150 edits, checked every 25 against cold
    renders) has 0 failures;
  - Hydra (render_settings.py): embree differs from bvh in 0.001% of pixels.
- Next (P3.2-P3.4 below are done):
  - Typhoon suites with embree;
  - then Jens picks the default.

**P3.2 Embree motion (2026-12-11, pbrt patch 142, local).**

- Deforming meshes go native: Embree motion triangles, one geometry per pose count. This
  needs the poses to be uniform over the motion range, i.e. the first moving object's
  range; the delegate writes all poses over the shutter.
- Two-key and N-key moving instances of a BVH (AnimatedPrimitive, MotionPrimitive) go
  native as Embree motion instances with quaternion keys, flipped to the shortest arc like
  pbrt's AnimatedTransform. This needs keys uniform over the range and a decomposition
  with no shear.
- Everything else stays user geometry: non-uniform times, sheared keys, and moving
  instances of a single primitive.
- Ray times map to 0..1 over the range, clamped, as pbrt clamps.
- The hit is made again by pbrt with its own interpolated transform.
- `"bool motion" false` turns this off.
- Found on the way: Embree tests a BVH whose root is a leaf without testing its box. A
  scene's only user leaf (curved_scene's moving sphere) was therefore tested by every ray
  (9.8M tests instead of 0.66M). User leaves now check their own bounds first: curved_scene
  4.1 -> 2.6 s.
- Results at 128 spp:

  | scene | bvh | embree | speed-up |
  |---|---|---|---|
  | gen_primvar_motion (43k deforming triangles) | 15.4 s | 2.3 s | 6.8x (was 0.86x as user geometry) |
  | pbrt_moving2 / pbrt_movingN | | | 1.22x |
  | motion, velocity, camera and curved scenes | | | 0.89-0.99x |

  The last row's scenes have a handful of primitives, where Embree's fixed per-ray cost
  shows.
- Checks:
  - all 80 scenes within 0.1% of pixels of bvh, every mean within 1e-5;
  - showcase unchanged (shaderballs 1.35x, skin 1.36x);
  - bvh output bit-identical (43 scenes);
  - camera_moves (cpu, cpu-wf, gpu) and PunkRayAPI pass.

**P3.3 Embree kept across shape edits (2026-12-11, pbrt patch 143, local).**

- Scene-API worlds with `embree` now keep their shapes, as `bvh` worlds do (P1.5). Before
  this, a shape edit rebuilt the whole world.
- Layout:
  - Shapes never edited and the other roots (instances, moving objects) share one group of
    Embree geometries. Until the first edit the scene has one level, so it renders as fast
    as the flat scene.
  - A shape's first edit takes it out of the group into geometries of its own. The group is
    rebuilt once, and the scene becomes two-level and dynamic. Later edits of that shape
    rebuild only its own geometries.
  - Without `RTC_SCENE_FLAG_DYNAMIC`, Embree rebuilds every structure at each commit: a move
    cost 0.05 s instead of 0.1 ms.
  - Prototype scenes stay while any geometry uses them (a moved instance keeps its
    prototype's).
- Measured and dropped: one geometry per shape from the start. Hair's 3000 overlapping curves
  rendered 1.66x slower (two-level traversal). The group alone under two levels was still 6%
  slower than one level, hence one level until the first edit.
- Shaderballs, moving one ball (`punkray-textclient` with several scenes, then `--replay`):

  | | bvh | embree |
  |---|---|---|
  | full build | 0.14 s | 0.28 s |
  | first move (promoted to an instance) | 0.005 s | 0.16 s (group rebuilt) |
  | later moves | 0.0002 s | 0.0001 s |
  | render after the edits, 16 spp | 8.9-9.2 s | 6.2-6.5 s (1.42x) |
- Also added:
  - `PUNKRAY_ACCELERATOR` overrides an API world's accelerator (tests, comparisons);
  - `PUNKRAY_EMBREE_CONFIG` is passed to Embree's device (`verbose=2` prints its build times);
  - `punkray-textclient a.pbrt b.pbrt ... out.prapi` writes a scene and its edits.
- Checks:
  - `PunkRayAPI.EmbreeEdits` (new) passes: the shape, deform, curve, medium, chunk and
    promoted-move edit tests with Embree, against cold renders;
  - all 37 API tests pass with `PUNKRAY_ACCELERATOR=embree`;
  - soak with embree: 150 edits, 0 failures, one pbrt process;
  - 80 scenes unchanged (within 0.1% of pixels of bvh);
  - bvh bit-identical (43 scenes);
  - camera_moves passes (cpu, cpu-wf, gpu);
  - API tests pass on the GPU.
- Open: a shape's first edit rebuilds the group (0.16 s on shaderballs, once per shape). A
  deformed mesh is made again as Embree geometry, not refit (refit quality is possible).

**P3.4 Embree round curves, opt-in (2026-12-11, pbrt patch 144, local).**

- How to turn it on: `Accelerator "embree" "string curves" "round"`; in the delegate,
  `pbrt:roundCurves` (with `pbrt:accelerator embree`; Houdini .ds, Blender, README).
- What becomes round: alpha-free flat and cylinder curves whose transform is a similarity.
  They become Embree round Bezier tubes (radius half the width, linear like pbrt's).
  Ribbon curves (with normals) and everything else stay on pbrt's curve code.
- Shading is pbrt's own: `Curve::PunkRayRoundHit` builds the hit as pbrt's cylinder curves
  do.
  - u is where the axis passes closest to the ray. Embree's u is where the ray meets the
    tube's surface; on a fiber inclined to the ray that is a different point. Using it first
    lost a highlight and made isolated fibers 5% darker.
  - v comes from that closest distance, and dpdv is bent as pbrt bends it.
- Self-hits: a ray leaving a round curve skips that curve (an Embree filter: a segment whose
  axis passes within 1.5 radii of the ray's origin), because the fiber's own scattering is
  already in its BSDF. Round hits use a small error bound, so new rays start at the tube.
  pbrt's ribbons offset new rays by the curve's width instead.
- Checks:
  - isolated fibers (hair BSDF; dome, front and back lights) are within 1% of pbrt's curves;
    the tubes' end caps add 1% coverage;
  - white furnace, 600 fibers in a uniform dome: 1.000 with both;
  - showcase hair: 3.9% darker with tubes (occlusion between strands as tubes rather than
    ray-facing ribbons) and 1.13x slower;
  - furnace scene: 1.3x slower (Embree's round-curve intersection);
  - Hydra `curves_points.usda`: the same picture.
- No Typhoon or Karma reference for dense hair yet. Karma and Cycles trace round curves.

**P3.5 Typhoon suites with Embree (2026-12-11).** All three suites ran through the delegate with
`PUNKRAY_ACCELERATOR=embree`, with 0 "hdpbrt failed" lines:

| suite | result | p131 baseline (bvh) |
|---|---|---|
| materials | 34 match, 8 close, 0 differ | the same |
| usdlux | 326/328 | the same |
| linking | 2 match, 2 close, 1 differs | the same |

No fixture changed category, and no mean ratio moved by more than 0.01. Jens made Embree the
delegate's default (2026-12-11): `pbrt:accelerator` defaults to `embree`; `bvh` stays a choice,
and pbrt's own default (plain pbrt files) stays `bvh`. Round curves stay off.

## P4. Adaptive sampling — design first

Goal: stop sampling pixels that have converged.

- Base: the per-pixel variance AOV (patch 73). After a few minimum passes, each pass samples
  only the pixels whose estimated relative error is above `pbrt:adaptive:threshold`, plus their
  neighbours (a dilated mask, so a lone noisy pixel doesn't stop its region early).
- CPU tile integrator: per-pixel active flag. Wavefront CPU/GPU: the pass generates camera rays
  only for active pixels (compacted queue).
- **Extending a finished render (RenderMan 28 has this for XPU):** batch mode already does it:
  patch 85 resumes from a checkpoint on the fixed sample sequence, so raising the spp target
  continues a finished render bit-identically. Missing: the same from a live session (Houdini
  viewport, Punk-Manager render server), so "256 more samples on this frame" works without a
  batch render. Small; goes with P1.8.
- **Must stay compatible with L16:**
  - the checkpoint stores per-pixel sample counts (it already can);
  - resume stays bit-identical;
  - the noise-threshold limit noted as "not in this card" in L16 becomes possible.
- With OIDN: the variance estimate is taken before denoising. The threshold is set for the
  noisy image, so default it looser when `pbrt:denoise` is on.
- Interaction with zsobol: per-pixel sample indices stay consecutive, so the sampler's
  stratification holds.
- Check:
  - equal-time comparison against uniform sampling (error map vs a 4096 spp reference);
  - the sample-count AOV shows the spend;
  - no visible pattern at the mask edges.

**P4.0 estimate (2026-12-09, no renderer change: `tests/perf/adaptive_estimate.py`).** Before
designing, what would stopping converged pixels save? Each scene rendered once on the CPU at
256 spp with `punkray:variance` + `punkray:time` and an L16 checkpoint (the AOV sums are its
last floats). Per pixel: samples needed for the error to reach a threshold t (minimum 16, 3x3
dilation), capped at N; weighted by that pixel's measured time per sample. Higher N reuses the
256-spp variance. Share of uniform sampling's **time** (sqrt metric: sqrt(var/n) / sqrt(Y),
Cycles-like; the relative metric sqrt(var/n) / Y saves less everywhere):

| scene | N=256 t=0.01 | t=0.02 | N=1024 t=0.01 | t=0.02 | N=4096 t=0.01 | t=0.02 |
|---|---|---|---|---|---|---|
| cycles_scene | 90% | 58% | 58% | 18% | 18% | 4.5% |
| test_scene | 95% | 87% | 87% | 61% | 61% | 27% |
| shaping_scene | 89% | 76% | 76% | 63% | 63% | 54% |
| shaderballs | 100% | 100% | 100% | 85% | 85% | 55% |
| skin | 100% | 98% | 97% | 90% | 90% | 85% |
| volumes (cloud) | 83% | 82% | 81% | 76% | 76% | 49% |
| hair | 99% | 94% | 94% | 88% | 88% | 78% |
| transmission | 99% | 98% | 98% | 92% | 92% | 57% |

- **At production sample counts (256-1024) on the showcase scenes, adaptive sampling saves
  0-15% of the time.** The pixels that converge early are the cheap ones (sky, background,
  flat diffuse): 80% of samples can still be 97% of the time. The expensive pixels (glass,
  hair, skin, coat highlights) are the noisy ones and want more than 1024 samples, not fewer.
- It pays on simple scenes and at high targets (4096 spp: 2-20x), i.e. as a **noise target**
  ("stop when t is reached") more than as a speed-up of a fixed spp. With OIDN the useful
  thresholds are looser (t 0.05: shaderballs 77%, skin 88%, hair 85% at 256).
- CPU tile integrator only (wavefront has no time AOV); GPU cost per pixel is flatter, so its
  savings would be closer to the sample share (samples column of the script).
- Design notes kept for whenever P4 goes ahead: check convergence at fixed sample indices
  (waves and L16 time clips end on them) so resumes stay bit-identical; a stopped pixel never
  restarts, so on resume "active" = n == current index, no extra checkpoint state beyond
  always-on variance sums; wavefront: compacted active-pixel list rebuilt at each check, and
  when few pixels remain, several sample indices per pass with the film update per pixel in
  index order (race-free, same bits).

**P4.0b trial of moving samples (2026-12-13, no renderer change: `tests/perf/adaptive_trial.py`).**
P4.0 only asked what stopping saves. This asks what the image gains when the time saved on clean
pixels goes to noisy ones, at the **same render time**. 64 independent 16-spp passes per scene
(GPU, half resolution), 256 spp on average, each pixel between 64 and 1024, cost = CPU time per
pixel. "1.4x" = uniform sampling needs 1.4x the time for the same error. Error in display space;
worst areas = 95th percentile of 8x8 blocks. Stopping decided by the other half of the samples:

| scene | average | worst areas | denoised average | denoised worst areas |
|---|---|---|---|---|
| rock | 0.95x | 1.54x | **0.83x** | **0.68x** |
| cloud | 1.35x | 1.43x | 1.36x | 1.28x |
| pyro | 2.09x | 2.13x | 3.14x | 2.51x |
| shaderballs | 1.43x | 1.89x | 1.68x | 1.72x |
| hair | 1.29x | 1.45x | 1.43x | 1.85x |
| skin | 1.25x | 1.22x | 1.51x | 1.80x |
| transmission | 1.92x | 2.22x | 1.74x | 2.41x |
| nested glass | 1.31x | 1.97x | 1.55x | 1.80x |

- **Worth building: 1.25-2.1x on seven of eight scenes, and the gain survives OIDN.** Rock, evenly
  noisy, gets worse after denoising. This replaces P4.0's reading that P4 is mainly a noise target.
- **Stopping rule:** stop on sigma / (n sqrt(Y) sqrt(cost)), which minimises the total error. The
  usual rule (stop at equal error, sigma / sqrt(n)) gives 0.8-1.4x on average.
- **Bias:** a pixel that stops by its own samples stops early if it hasn't met a bright path yet:
  skin -0.64%, nested -0.32%, hair -0.29%. Two half-buffers, each stopped by the other's noise:
  skin -0.16% (uniform -0.07%), the others within 0.04% of uniform. It costs part of the average gain
  (skin 1.60 -> 1.25x, nested 1.55 -> 1.31x), most of which was the missing bright paths.
- **Not covered:** the GPU's cost per pixel and the cost of small passes on it; the loss of zsobol's
  stratification (the passes used independent seeds); 64 spp with half-buffers; full resolution;
  why rock loses after OIDN, and whether a larger uniform share fixes it.
- Uncertainty: measuring cloud's pixel times again moved its worst areas after denoising from 1.28x
  to 1.41x, the other figures by at most 0.02x. One set of seeds per scene.
- References: two independent ones of 2048 spp, error = mean of (image - ref1)(image - ref2), so
  their noise cancels. Subtracting one reference's estimated noise went wrong on the noisy scenes.

**P4 measurements before building (2026-12-13).**
- *Small GPU passes are slow:* the same paths in 32-34 passes instead of one take 3.3x (rock) and 7.1x
  (pyro) the time; 2-5 ms per pass at 5,000 paths. So passes stay full: several samples of a pixel in one
  pass, next to each other, added to the film by one thread in index order.
- *Rock's loss after OIDN is small:* 0.83x is about 4% more error, on the flattest denoised curve
  of the set. Larger minimum, cap 2x and smoother maps don't change it, and cost the others.
- *The cost term matters* (average gain with / without: pyro 2.09 / 1.34x, transmission 1.92 / 1.49x)
  but measured time would make renders unrepeatable. 1 + mean path depth gives 1.44x and 1.72x
  (cloud 1.35x, nested 1.25x, rock 0.92x). It misses the steps through a volume: pyro has more to gain.

**P4 design (2026-12-13).**
- *Parameters:* film `"bool punkrayadaptive"`, off by default; the average is L16's
  `punkrayspptarget`, the sampler's `pixelsamples` is the most one pixel can get;
  `"integer punkrayadaptivemin"` (32) is the uniform start.
- *Halves:* half A takes the sampler's indices [0, max/2), B [max/2, max): each a prefix of its
  own stratified block. The film gets every sample (previews work as before); a second film of the same
  layout gets B's. At the end film = the equal mean of the two halves, for every weighted sum (beauty,
  alpha, guides, AOVs, light groups), so AOVs still add up to the beauty. Statistics AOVs stay sums.
- *Rounds:* after the start, rounds end at fixed average counts (+1/8, at least 8), whatever the target.
  Each round's samples go where sigma / (n sqrt(Y)) is largest (every sample counts the same, see
  below), sigma from the other half (5x5 smoothed, 3x3 dilated), counts in steps of 4. Planned on the host from sums over samples in index
  order: the same on any number of threads, and after a resume.
- *Checkpoints:* L16's, with half B and the statistics in the trailer P5.3 added. A uniform
  checkpoint doesn't continue as adaptive, or the other way round.
- *Integrators:* volpath, CPU wavefront, GPU. Not with path guiding, the path recorder, bakes.
- *Steps:* P4.1 pbrt, three modes; P4.2 checks (off = byte-identical; threads and resume
  identical; brightness against uniform; gain at equal real time on the eight scenes);
  P4.3 delegate setting, Houdini parameter, docs.

**P4 tried and removed: counting volume steps in the cost (2026-12-14).** The work of a sample was
1 + depth + c x (steps through volumes), to catch what depth misses in pyro and cloud. GPU, 256 spp on
average, gain at equal real time (average error; worst areas):

| scene | c = 0 | c = 0.0625 | c = 0.125 |
|---|---|---|---|
| pyro | 1.00x; 1.85x | 0.81x; 1.68x | 0.84x; 1.64x |
| cloud | 1.63x; 2.12x | 1.34x; 2.13x | 1.30x; 2.13x |
| skin | 1.30x; 1.43x | 1.22x; 1.21x | 1.15x; 1.08x |

It predicted the time well, but the average gain fell in all three. It's out of the code.

**P4 tried and removed: path depth in the cost (2026-12-14, Jens).** Work of a sample = 1 + mean path
depth, against every sample counting the same. GPU, 256 spp on average, gain at equal real time,
with / without:

| scene | average | worst areas | denoised average | denoised worst areas |
|---|---|---|---|---|
| pyro | 0.99 / 0.98x | 1.83 / 1.87x | 1.56 / 1.52x | 2.30 / 2.19x |
| cloud | 1.64 / 1.47x | 2.13 / 2.07x | 1.69 / 1.52x | 2.13 / 2.07x |
| skin | 1.30 / 1.29x | 1.43 / 1.49x | 1.38 / 1.39x | 1.52 / 1.61x |
| transmission | 1.34 / 1.27x | 1.59 / 1.71x | 1.49 / 1.30x | 1.73 / 1.61x |
| nested glass | 1.17 / 1.18x | 1.47 / 1.62x | 1.17 / 1.45x | 1.18 / 1.51x |
| rock | 0.83 / 0.87x | 0.85 / 0.93x | 0.69 / 0.74x | 0.73 / 0.76x |
| shaderballs | 1.28 / 1.25x | 1.47 / 1.61x | 1.38 / 1.42x | 1.29 / 1.44x |

With it the average gains about 2%, the worst areas lose about 5%. Not worth the extra code and sums.
- *Hair, timed again after the decision (both builds in one session):* with / without 1.35 / 1.08x average,
  1.76 / 1.44x worst areas, denoised 1.65 / 1.52x and 2.04 / 1.60x. The cost clearly helps hair. Over all eight
  scenes it then gives +5% on the average, -2% in the worst areas, and about even after denoising
  (+0.4%, -0.8%). Back to Jens. (Uniform took 93 and 86 s against 80 s before, so the machine wasn't
  quite quiet; the first, disturbed run had 1.11x.)
- The "without" columns are what the renderer now does. Rock still loses, so it stays off by default.

**P4 results (2026-12-14, pbrt patch 173).** Delegate settings `pbrt:adaptiveSampling` (off) and
`pbrt:adaptiveMinSamples` (32), in Houdini's parameter files. Gains: the "without" columns above.
- *Off changes nothing:* section 4's 80 scenes are bit-identical to patch 172 in the three modes (full
  floats, 8 spp); Typhoon's classes unchanged; pbrt_test 503 CPU, 504 GPU; husk tests pass. GPU time
  against 172 (median of 5): cycles_scene -1.0%, volume_scene +0.8%.
- *On:* the same image on 5 and all threads and after a resume (`tests/adaptive/run.sh`); through husk on
  three devices (`tests/adaptive/husk.sh`). On that small test scene over 16 seeds the error is 0.93x
  uniform's at 64 spp and 0.84x at 256, worst areas 0.71x and 0.61x.
- *With pbrt's independent sampler it can lose:* on the same scene 1.18x the error at 256 spp. The
  delegate uses zsobol, where it wins.
- *Brightness:* skin gets about 0.12% darker at 64 spp (8 seeds, against the references: CPU -0.12 +- 0.04%,
  uniform -0.01%; wavefront -0.12 +- 0.03%, uniform -0.03%). What the halves don't remove, as in P4.0b.
- *Open:* the path-depth cost, after hair's timing; the settings in Houdini's interface and viewport; one GPU page fault on
  2026-12-13 in a plain rock render, not seen again in 35 repeats or in these runs.

## P5. Path guiding (Open PGL) — design first

Goal: converge difficult light (interiors lit through gaps, caustics, volumes lit from inside
such as fire).

- Intel Open PGL (Apache-2.0), CPU first. Surface guiding in volpath, then volume guiding (the
  pyro case).
- Training passes first, then guided rendering, mixing with BSDF sampling through MIS.
- **Open PGL has no GPU path.** GPU guiding is a later, separate design (Cycles shows it can be
  done but it's research-grade); the CPU proves the value first.
- **Determinism:** guided renders depend on the training, which breaks L16's bit-identical
  resume unless the guiding field is saved in the checkpoint. Open PGL can serialize fields;
  include it, or document that guided resumes are statistically, not bit-wise, identical.
- Check: equal-time error maps against unguided renders on the interior and pyro scenes, and no
  bias (a converged guided render matches a converged unguided one within noise).

### P5 design (2026-12-09): for Jens to agree before any code

**Agreed (Jens, 2026-12-09):** the field is saved in L16 checkpoints (bit-identical guided
resumes); Open PGL is built from source by `build.sh`; start the P5.0 spike.

**What guiding is allowed to change.** Guiding only changes *where* directions are sampled.
Any guiding field is a valid pdf, mixed with the BSDF's by MIS, so a guided render converges to
the same image as an unguided one (PERFPLAN's correctness bar). A stale or poor field costs
noise, never bias. That needs exact BSDF pdfs at the mixed vertex. `punkraylayered`, dielectric,
conductor, diffuse and hair have analytic `f()`/`PDF()` today. CLOSUREPLAN's random-walk
layering (C2) will have estimated pdfs: C2's unbiasedness check (BSDF only, light only, MIS)
then gets guided sampling as a fourth strategy.

**Library.** Intel Open PGL (Apache-2.0), built from source by `build.sh` like OIDN and HIPRT,
statically linked, hidden symbols (P1.8's version script). It needs oneTBB; pbrt keeps its own
thread pool and TBB is capped to the same thread count. On this machine Houdini 22 ships Open PGL
0.5.0 (`libopenpgl_sidefx`, renamed) and Blender 0.6.0 (prebuilt, headers included). Proposal:
the newest release at implementation time (0.6.0 or later). The 0.6.0 API has what this design
needs: `deterministic` field arguments, `pglFieldStoreToFile` / `pglDeviceNewFieldFromFile`,
`pglFieldCompare`, path segment storage (MIS and radiance bookkeeping per path), surface and
volume distributions with a cosine product.

**Where.** CPU `volpath` only (Open PGL has no GPU path). Wavefront/GPU guiding is a separate,
later design. With guiding on and `pbrt:device` gpu, the delegate warns and renders unguided on the
GPU (not silently on the CPU).

**Training schedule (deterministic).**
- Training samples are kept in the image (as Cycles does): each wave renders with a fixed
  field, so every sample is a valid estimate.
- While training, each wave is one sample per pixel, and the field is updated after it. Training
  ends after `pbrt:guidingTrainingSamples` (default 128, at most the target). After that the
  field is frozen and waves grow as now (1, 2, 4, ... 64). One spp per update keeps a training
  wave's samples small: a 1.4 Mpixel frame at ~3 vertices per path is ~200 MB, not gigabytes.
- Same order every run: samples go to per-tile buffers and are merged in tile order before
  each update, so the thread schedule doesn't matter. Open PGL's `deterministic` flag on top.
  The P5.0 spike checks it: two trainings must give `pglFieldCompare`-equal fields, and the
  images must be byte-identical.
- L16 time clips end waves early. During training they can only end on a wave boundary (one
  sample per pixel), so training updates stay at fixed sample counts.

**Resume (the open question).** Proposal: the L16 checkpoint stores the field
(`pglFieldStoreToFile` bytes inside the checkpoint; the layout string says "guided"), so a
resumed guided render is bit-identical to an uninterrupted one, as L16 promises for unguided
ones. The P5.0 spike checks that store, load and continue-training give an equal field. If
it can't be made exact, the fallback is documenting that guided resumes are statistically, not
bit-wise, identical. That needs your OK.

**At each vertex (volpath).**
- Surfaces: BxDFs with a non-delta lobe (above a roughness floor, `pbrt:guidingRoughness`,
  default 0.05 alpha). With probability `pbrt:guidingProbability` (default 0.5) the direction
  comes from the field's distribution (cosine product), otherwise from the BSDF. pdf =
  p_g pdf_guide + (1 - p_g) pdf_bsdf, used for the throughput and for light-sampling MIS.
  Delta lobes and smooth glass are never guided.
- Volumes: medium scatter events mix the guided volume distribution with the phase function the
  same way (the pyro case: fire lighting smoke from inside).
- Training data: each path's vertices go through a path segment storage (position, direction,
  pdf, MIS flags, scattered contribution). Spectral to scalar: the contribution's
  wavelength average, as RGB (r = g = b). Cycles uses RGB luminance, which a spectral path
  doesn't have.
- Punk Ray behaviour has to stay right:
  - Light linking (an unlit vertex contributes nothing to train on, as it renders).
  - Thin-wall pass-through (patch 27: no vertex, so no segment).
  - Nested false interfaces (patch 75: skipped).
  - Interface emitters ending paths (patch 14).
  - Subsurface walks: not guided, no segments inside. The entry and exit are ordinary vertices.
  - Light-path and light-group AOVs (classification at the first vertex is unchanged).
- Guiding off: volpath is bit-identical to today (no extra sampler dimensions, no code on
  the path). Checked like patch 49 ("keeps its own copy" lesson: FMA contraction).

**Live sessions.** The field lives in world space. Camera moves keep it, so the viewport
continues guided after a move. Light, material and geometry edits keep it too, with training
restarted on the kept field, because a stale field can't bias. Later: fields as cached build
products (P10), keyed by the world description, so a re-render of the same frame skips
training.

**Settings.**
- `pbrt:guiding`: off | surface | volume | both. Default off until P5.4's measurements; then
  your call.
- `pbrt:guidingTrainingSamples`, `pbrt:guidingProbability`, `pbrt:guidingRoughness`.
- Render stat `guiding_training_seconds`.

**Steps.**
- **P5.0 spike (1-2 days, a go/no-go gate):**
  - Build Open PGL.
  - Determinism, store/load and continue checks.
  - Surface guiding in volpath without the Punk Ray edge cases.
  - Equal-time error maps on three scenes against a 4096 spp unguided reference: a room lit
    through a gap (new test scene), shaderballs, and a caustic (glass on a floor under a
    small light).
  - No go if equal-time error doesn't drop clearly on the interior scene.
- **P5.0 results (2026-12-10).** Go, guiding off by default (Jens). Spike: branch
  `p5-guiding` of the fork worktree, local only.
  - The first version gave no gain: Russian roulette used the guided throughput, so it killed
    the paths guiding sends toward the light. It must use the unguided throughput (Cycles'
    `unguided_throughput`). The field also needs small kd-tree leaves (1000 samples, not the
    default 32000).
  - Reference: Cycles 5.3 on the same gap scene cuts error 2.5x at equal spp; the spike 4.3x.
  - Equal time (40-90 s, past the 128 training spp), relMSE unguided / guided: gap room
    0.00343 / 0.00109 (3.2x better), room 0.00573 / 0.00597, caustic 0.00561 / 0.00766,
    shaderballs 0.00427 / 0.01105. Shaderballs' loss is fireflies: at deep vertices with a poor
    field the BSDF directions get half the samples, at every bounce. A guide probability of 0.2
    brings it back to unguided.
  - Cost: a guided sample after training 1.75x an unguided one (Cycles: 1.75x); a training
    sample 2.3x; field updates 0.6 s in total.
  - Unbiased; two guided runs give identical pixels. Store/load/continue not checked yet (P5.3).
  - First P5.1 step: Cycles' safeguards (guide only the diffuse share of the BSDF, RIS
    sampling) until shaderballs no longer lose.
- **P5.1 surface guiding** with every Punk Ray case above, determinism, tests:
  - off = bit-identical;
  - converged guided = converged unguided within noise;
  - BSDF / light / MIS / guided strategies agree.
- **P5.1 results (2026-12-10, pbrt patch 133, local).** volpath `"bool punkrayguiding"`
  (off), `"integer punkrayguidingtraining"` (128), `"float punkrayguidingprobability"` (0.5).
  Open PGL 0.7.1 over oneTBB 2022.3.0, both static with hidden symbols (build.sh builds
  them from source, sha256-checked; CMake `PBRT_OPENPGL_PATH`; `GUIDING=0` leaves them out,
  then guiding warns). libpunkray.so still exports its 2 symbols; punkray has no TBB
  dependency.
  - Cycles' RIS: one BSDF and one guided candidate, target = f cos x ((1 - p) / 2pi + p x
    incoming-radiance pdf); the MIS pdf (and light sampling's) is the candidates' average;
    Russian roulette follows the unguided throughput.
  - Relative MSE at 512 spp, unguided / one-sample mix / RIS: gap room 0.00439 / 0.00102 /
    0.00101, shaderballs 0.00453 / 0.00779 / 0.00503, room 0.00925 / 0.00616 / 0.00593,
    caustic 0.00642 / 0.00487 / 0.00504. RIS took most of shaderballs' loss away.
  - Equal time (long budgets), RIS vs unguided: gap room 3.15x better, room 1.02x, caustic
    0.74x, shaderballs 0.81x. A guided sample costs ~1.7x. Default stays off.
  - Showcase exports at 256 spp (unguided / guided): hair 130 / 185 s, shaderballs 151 /
    192 s, skin 77 / 99 s, transmission 49 / 64 s, volumes 19 / 20 s (nothing guided: all
    in media). Field updates 9-24 s of that (128 updates). Frame means within 0.03% of
    unguided, median 16x16 block ratio 1.000, no NaNs.
  - Deviations from the design: guided only at diffuse/glossy reflection (not transmission,
    specular, coateddiffuse/coatedconductor or thin-wall vertices); paths through media,
    subsurface walks (pbrt's BSSRDF and Punk Ray's walk media) or thin-wall pass-through
    record nothing (P5.2). No roughness threshold yet (pbrt has no roughness getter).
    Checkpoints don't hold the field yet: a resumed render continues unguided (P5.3).
  - Test `tests/guiding/run.sh` (PBRT, optional PBRT_BASE; ~1 min): guiding off == a build
    without the patch, two guided renders identical, guided mean within 1% of a 8192 spp
    reference (1.0014), error < 0.5x unguided at 512 spp (0.35x), a time limit stops in
    training. Guiding off is pixel-identical to patch 132 on the 5 showcase exports and the
    3 P5.0 scenes.
- **P5.2 volume guiding** (pyro, cloud, honey).
- **P5.2 results (2026-12-10, pbrt patch 134, local).** Media scatters train and are guided:
  Open PGL's volume distribution times the Henyey-Greenstein lobe, the same RIS as surfaces
  (phase candidate + guided candidate, MIS pdf the average). Segment roughness 1 - |g|.
  - Recording rewritten: each segment's transmittance = throughput now / throughput after the
    last bounce, so null collisions, medium attenuation, thin-wall pass-through and Punk Ray's
    subsurface walks record instead of dropping the path (the walk's entry gives no sample).
    Medium emission is kept until the next segment, or a last segment at the emission point.
    pbrt's own BSSRDF still drops the path.
  - Relative MSE at 512 spp vs an 8192 spp reference (cloud 4096), unguided / guided, and
    the equal-time ratio: fog room 0.00611 / 0.00166, 2.94x; fire in fog 0.0502 / 0.0115,
    3.41x; honey 0.0154 / 0.0124, 0.97x; showcase cloud 0.00032 / 0.00027, 0.79x. Means
    equal the reference to 3 digits. Guiding wins where light reaches the medium through
    narrow paths; dense clouds lit from everywhere don't pay for the ~1.5x sample cost.
  - Guiding off is pixel-identical to the build without the patch on 8 scenes.
  - `tests/guiding/run.sh` adds a fog scene (`fog.pbrt.in`) to the convergence check.
- **P5.3 checkpoints, delegate settings, husk, live sessions** (field kept across camera moves).
- **P5.3 results (2026-12-10, pbrt patch 135, local).**
  - Checkpoints: an optional trailer after the film holds the integrator's state (the field
    and the samples waiting for its next update, through Open PGL's store/load files), so
    older checkpoints still load and the layout string is unchanged (the design said it would
    say "guided"). A guided render stopped at 20 spp (training 32), resumed to 50 and then to
    64 equals an uninterrupted one pixel for pixel; without the field it differs. A checkpoint
    without a field resumes with a warning (training again, or unguided after training).
  - Live sessions: the CPU world keeps its field across renders (camera moves, in-place
    edits; a full rebuild makes a new world and a new field), when guiding is still on and
    the scene stays inside the field's bounds. Training continues on it. Door scene after a
    camera move at 8 spp: relMSE 0.242 kept vs 0.292 cold guided (0.241 unguided).
  - Delegate: `pbrt:guiding` off | surface | volume | both (volpath `"string
    punkrayguidingvertices"`; training records both kinds either way),
    `pbrt:guidingTrainingSamples`, `pbrt:guidingProbability`; Houdini .ds, Blender add-on,
    README. GPU and the wavefront integrator warn once and render unguided; a non-volpath
    integrator warns. Render stat and EXR metadata `guiding_training_seconds` /
    `punkray:guidingTrainingSeconds`. Checked through husk.
  - Not done: `pbrt:guidingRoughness` (pbrt has no roughness getter; P5.1 deviation).
  - `tests/guiding/run.sh` adds the resume check; `tests/limits/run.sh` (GPU=0),
    `camera_moves.py` (cpu, cpu-wf) pass; guiding off pixel-identical on the 8 scenes.
- **P5.4 measurements** on the showcase scenes. The default is decided there.
- **P5.4 results (2026-12-10, CPU, patches 133-135).** relMSE against a 2048 spp unguided
  reference; equal time = the unguided 256 spp time, guided `both` with default training.
  An error ratio above 1 means guiding wins.

  | scene        | 256 spp ratio | equal time u / g spp | equal-time ratio |
  |--------------|---------------|----------------------|------------------|
  | volumes      | 1.16x         | 250 / 119            | 0.57x            |
  | transmission | 1.06x         | 246 / 164            | 1.89x            |
  | skin         | 1.08x         | 239 / 167            | 0.79x            |
  | hair         | 0.71x         | 238 / 153            | 0.49x            |
  | shaderballs  | 0.87x         | 243 / 177            | 0.71x            |

  - All guided means match the reference to 0.1% (unbiased). No NaNs.
  - A guided sample costs 1.4-2.1x an unguided one (training and field queries). On these
    directly lit showcase scenes, only transmission gains enough to pay for that. Hair and
    shaderballs are worse even at equal spp: the guided mix takes samples from the BSDF lobes
    that already worked.
  - P5.2's fog and fire scenes (indirect light through media) gain 2.9-3.4x at equal time.
  - Decided (Jens, 2026-12-10): guiding stays off by default, an opt-in for indirect-heavy
    scenes (glass, fog, fire, interiors).

**Risks.**
- TBB inside a host that has its own (Houdini runs pbrt as a child process; in-process
  libpunkray in Punk-Manager would carry a hidden static TBB).
- Training cost on big frames (128 updates).
- Hair (a curve "surface" whose lobes Open PGL's cosine product doesn't fit; guided only
  through the BSDF mix).

## P6. Volumes

Goal: faster fire, smoke and clouds.

- Tighter majorants: majorant grid resolution matched to the density (pbrt's NanoVDB medium
  has one; tune it and measure).
- Ratio tracking for shadow rays.
- Decomposition tracking for dense smoke.
- **Emission as a light:** sample emissive voxels directly. Build a light distribution from the
  emission grid (patch 35's fire emission) so fire lights its own smoke without waiting for
  paths to hit it.
- Check: pyro scene equal-time error vs today, and bias against a converged reference.

**P6.1 results (2026-12-11, pbrt patches 151-152): fire emission by track length.**

- **Cause of slow fire:**
  - Patch 35's pyro emission was sampled at collisions. Fire cells (temperature able to reach
    the intensity range; with Karma's default range (0, 1) that is every warm cell) got a
    majorant floor `nullSigma` = 4 / (smallest majorant cell), about 100 on the pyro example
    against about 5 for the smoke.
  - Every ray paid: 172M volume interactions for 8.2M camera paths, against 2.7M for the same
    smoke without fire.
  - Shadow rays paid too: they carry no emission, but they were 52% of GPU time.
- **Change:**
  - The medium flags fire cells (`emissiveGrid`) and keeps the smoke's majorants.
  - `SampleT_maj` takes an emission callback. For each traversed piece of an emissive segment
    (to the next collision or the segment's end) it evaluates Le per unit length at a uniform
    point in the piece. volpath and the wavefront integrator (CPU and GPU) add length × Le,
    weighted like a collision's emission with the survival probability in place of the
    collision density.
  - This track-length estimator of ∫T·Le is unbiased for any majorant. Collisions carry no pyro
    emission.
  - `PUNKRAY_PYRO_TRACK=0` restores the old way.
  - Only volpath and wavefront ever handled pyro emission (`LeIsCoefficient`). Other
    integrators (bdpt...) now get no pyro fire at all, where before they got it at collisions
    without the coefficient handling.
  - Shadow rays now see the smoke's majorant, which also keeps light MIS consistent: both
    strategies see the same majorants.
- **Second change (patch 152):** NanoVDB samples go through a ReadAccessor. Same values, so
  images are bit-identical.
- **Pyro fire 320x400 (`p6a` scratch scenes):**

  | | CPU 256 spp | GPU 256 spp | rel RMSE 256 spp | mean at 1024 spp |
  |---|---|---|---|---|
  | before (collisions) | 11.65 s | 54.7 s | 0.0147 | 0.99995 |
  | track length | 3.08 s | 8.04 s | 0.0152 | 0.99995 |
  | + ReadAccessor | 3.03 s | 6.83 s | 0.0152 | |

  - Equal time: 64 spp new (0.81 s) has 0.0281 against 0.0530 for 16 spp old (0.80 s).
  - Brightest 5% of pixels: old 0.9990 and new 0.9993 of the reference.
  - Husk, the Karma pyro example (CPU, 64 spp): 12.86 -> 5.72 s, mean 0.9998.
  - Smoke without fire, plain nanovdb media, and the old mode: bit-identical to before.
  - Test `NanoVDBMedium.PyroTrackEmissionUnbiased`: both estimators against the analytic
    Le·(1 − e^(−σL))/σ.
- **Majorant grid resolution (measured, not changed):**
  - pbrt's 64³ gives elongated cells on a tall plume (3 × 8 × 3 voxels here). About 40³
    cubic cells:
    - fire: CPU 3.10 -> 2.48 s, GPU 6.88 -> 5.82 s;
    - thin smoke: 0.51 -> 0.45 s;
    - 20× denser smoke: CPU 0.73 -> 0.71 s, GPU 2.16 -> 2.28 s.
  - Error is unchanged at every resolution, since lighting dominates the noise. Too mixed, and
    it would change every VDB render's noise, so it stays 64³.
- **Still open:**
  - The GPU (gfx1151 iGPU) is slower than the CPU (32 threads) on volumes: 29 ms against
    12 ms per spp on fire. Medium sampling is 63% of GPU time: about half emission evaluation
    (temperature lookup, color, RGB illuminant spectrum), the rest DDA steps and density
    lookups.
  - The CPU wavefront integrator is 2.2× slower than volpath on fire (6.28 against 2.91 s at
    64 spp, before this change).
  - Emission as a light (fire lighting its own smoke by NEE): done in P6.2.
- **Found on the way:** `punkray-imgtool convert` to PFM aborts on a multi-channel EXR
  (Printf in WritePFM); `--channels R,G,B` works.

**P6.2 results (2026-12-11, pbrt patch 153): fire as a light.**

- **Change:**
  - New light type `PunkRayFireLight`, one per pyro medium with fire (made with the other
    lights in volpath, the wavefront integrator and the scene API; made again when a medium is
    made again or moved).
  - SampleLi picks a fire cell (64³ majorant cells) by power, then a uniform point in it.
    - A cell's power is its mean emission (4³ points) times the share of its light that
      leaves the smoke: the mean over the six axis directions of the transmittance to the
      grid's edge, from each cell's mean density (2³ points).
  - MIS against the track-length side (P6.1). A point light inside a volume has no solid-angle
    pdf the line integral can match, so both sides use pdf_volume × r² × l as the light's pdf
    (l: a cell's edge) and Le × l as its radiance. Any positive weights that sum to one keep
    the sum unbiased.
  - Track-length emission is now also collected on a path's last ray (`depth == maxDepth`), as
    surface emitters are. Before, a path's last ray skipped it, which MIS would turn into lost
    energy.
  - `PUNKRAY_FIRE_NEE=0`: no fire lights. `PUNKRAY_FIRE_BRICK=B`: a light per B³ cells (default
    0, one light; see below).
  - Test `NanoVDBMedium.PyroFireLightUnbiased`: uniform directions, the fire light alone, and
    both with MIS agree within 2% (a scaled medium); the light's pdf matches the one the
    track-length side computes.
- **Night scenes (`p6a/nee`, CPU volpath, 64 spp, rel RMSE against 1024 spp):**

  | scene | fire NEE off | on | time off -> on |
  |---|---|---|---|
  | fire only, direct light (maxdepth 1), ground | 0.423 | 0.181 | 0.78 -> 1.09 s |
  | fire only, maxdepth 20, ground | 0.488 | 0.390 | 0.89 -> 1.33 s |
  | fire only, maxdepth 20, whole image | 0.1098 | 0.0909 | |
  | moon, sky and fire, whole image | 0.0764 | 0.0683 | 1.00 -> 1.15 s |
  | thin smoke (density 1/3), ground | 0.515 | 0.415 | 0.90 -> 1.24 s |
  | CPU wavefront, fire only, ground | 0.625 | 0.552 | 5.10 -> 5.77 s |
  | GPU (HIP), fire only, ground | 0.625 | 0.549 | 2.80 -> 3.81 s |

  - All means within 0.2% of the reference.
  - Direct fire light on surfaces: variance about 7× lower for 1.4× the time.
  - With all bounces, most of the noise on the ground is fire light scattered by the smoke
    (BSDF rays that have to find the smoke), which fire NEE doesn't reach. Equal-time gain
    there: 1.0-1.15×.
  - Fire NEE alone (no MIS) is much worse (rel RMSE 6): points sampled near the shading point
    give 1/r² spikes, which the track-length side covers under MIS.
  - Cell weights: max temperature 0.0697, mean emission 0.0687, × escaping share 0.0683.
  - Bricks (a light per 16³/8³/4³ cells, so the BVH light sampler prefers near fire): 0.0671,
    0.0670, 0.0668, for 20-45% more time (PMF lookups for every emissive piece). Not worth it.
- **Default on (Jens, 2026-12-11).** Delegate setting `pbrt:fireLights` (default on; off writes
  `"bool punkrayfirelight" false` on pyro media, patch 154). Husk, the Karma pyro example (CPU,
  64 spp): 5.26 s off, 5.79 s on, same mean.

**P6.3 results (2026-12-11, pbrt patch 155): merged track-length emission; the rest of P6.**

- **Where the GPU's fire time goes (fire scene, 64 spp):** medium sampling 1.07 of 1.67 s.
  With Le replaced by a constant: 0.47 s. So fire emission evaluation was 36% of the render:
  the temperature lookup about 370 ms, the RGB-to-spectrum step about 230 ms. It ran once per
  traversed majorant cell piece.
- **Change:**
  - The pieces between two collisions form a run. A reservoir keeps one point picked uniformly
    over the run's length, and Le is evaluated there once, times the run's length.
  - A run ends at a collision (before its callback), at the ray's end, or between segments once
    it is k majorant cell lengths long. Default k = 4; `PUNKRAY_FIRE_MERGE=k` (0: one sample
    per piece, as before).
  - Unbiased: the point is uniform over the run, and the path and MIS weights don't change
    within it. The track-emission test now uses a temperature ramp against quadrature, per
    piece, k = 4 and no cap (a reservoir that always keeps the last piece fails it).
  - The evaluation has two call sites in `SampleT_maj` (it had three). On the GPU that alone
    makes k = 0 9% faster (1.67 -> 1.52 s at 64 spp), bit-identical. Extra call sites cost
    11% (register pressure, not executed work).
- **Sweep (256 spp, rel RMSE against 4096 spp; efficiency = 1 / (RMSE² × time), k = 0 = 1):**

  | scene | device | k=0 | k=2 | k=4 | k=8 |
  |---|---|---|---|---|---|
  | fire | CPU | 3.30 s, 0.0153 | 1.25 | **1.28** | 1.23 |
  | fire | GPU | 6.14 s, 0.0153 | 1.12 | **1.15** | 1.15 |
  | fire, 20× denser smoke | CPU | 4.12 s, 0.0247 | 1.13 | **1.13** | 1.12 |
  | fire, 20× denser smoke | GPU | 12.10 s, 0.0242 | 1.10 | **1.12** | 1.13 |
  | night, fire only, ground | CPU | 5.44 s, 0.0419 | 1.14 | **1.14** | 1.06 |
  | night, fire only, ground | GPU | 11.84 s, 0.0584 | 1.09 | **1.10** | 1.09 |
  | thin smoke | CPU | 4.95 s, 0.0481 | 1.16 | **1.17** | 1.08 |
  | thin smoke | GPU | 9.50 s, 0.0691 | 1.11 | **1.14** | 1.12 |

  - All means within the reference's noise.
  - No cap (one sample per collision-free run): fire CPU 1.09 only; the run's sample is too
    coarse for camera rays looking into the fire. Per piece on camera rays and merged after a
    bounce: 1.07.
  - With k = 4 and the two call sites, the GPU fire scene at 64 spp is 1.67 -> 1.26 s
    against before P6.3.
  - Husk, the Karma pyro example (CPU, 64 spp, wall time): 5.75 -> 4.91 s, mean within
    0.003%.
- **Rest of P6, checked:**
  - Ratio tracking for shadow rays: pbrt already does it (with Russian roulette below 0.05).
  - Majorant resolution: measured in P6.1, stays 64³.
  - Decomposition tracking for dense smoke: not started. A pyro grid's minimum density per
    majorant cell is near zero almost everywhere, so a control density would remove little
    work; it pays on clouds with dense cores. Left for a cloud scene to measure on.
- **Still open:** the GPU stays slower than the CPU on volumes (fire 5.06 against 2.45 s at
  256 spp): medium sampling is still about half of GPU time (DDA steps, density lookups).

### P6a. Half-precision grids and loading only the grids used (from RenderMan 28, Jens 2026-12-09)

RenderMan 28 keeps OpenVDB float grids at half precision in memory when the file flags them
`is_saved_as_half_float`, and loads faster when not all grids are used. Both fit the principle:
the first is lossless with respect to the file, the second changes nothing in the image.

- **Half grids, lossless (default on):** a VDB grid written at half precision holds no more
  than 16 bits per voxel; widening it to float in memory adds nothing. In the OpenVDB → NanoVDB
  conversion, keep such grids as NanoVDB `Fp16` on both CPU and GPU. Sampling decodes to float
  as today.
- **Half or variable-bit for float grids (opt-in):** grids saved as full float may go to
  `Fp16`, or to `FpN` with an absolute tolerance. This is an approximation: off by default, and
  its error is measured and reported the way the LEAN criterion is (CLOSUREPLAN 2d.3).
- **Load only the grids used:** pyro caches carry `vel`, `flame`, `divergence`, `pressure` and
  others the renderer never reads. Read only the grids the medium binds (density, temperature,
  emission, any shader-bound field), from the file's grid table, without loading the rest.
  Helps time to first pixel in Houdini and in Punk-Manager.
- **Majorant grid:** built from the stored values, so it is unchanged by the half path.
- **Checks:**
  - lossless path: bit-identical renders against the float path on the pyro tests, CPU and GPU;
  - memory (resident and GPU) and time to first pixel on a large pyro cache, before and after;
  - opt-in path: per-pixel relative error and energy error at 16–256 spp, reported, not hidden.
- **Later (with Punk Post or shaded volumes):** RenderMan 28 also precomputes density from a
  pattern network at the VDB's native resolution (or the shading rate, whichever is coarser) and
  skips the shader where it can. Only relevant once Punk Ray has shaded density; noted here.

**P6a.1 results (2026-12-11, pbrt patch 149): lossless half grids.**

- **NanoVDB has no half leaf in this version** (32.3: `GridType::Half` is only an enum value).
  Its `Fp16` is a per-leaf 16-bit quantization between the leaf's min and max. That is not a
  half, so it isn't lossless with respect to the file: a small density next to a large one
  loses precision. Kept for the opt-in step.
- **What it does instead:**
  - `punkray_vdb2nvdb` checks each density or temperature grid the file flags
    `is_saved_as_half_float`. If every value is exactly a half (voxels, inactive voxels in
    leaves, tiles, background), it writes an int16 NanoVDB grid of the half bits, grid class
    unknown (NanoVDB allows fog volumes only for float).
  - Otherwise, or with `--float`, the grid stays float.
  - pbrt's nanovdb medium takes either (`PunkRayMediumGrid`). A half-bit tree is wrapped as a
    float tree for NanoVDB's own trilinear sampler, so the same values give the same bits.
  - Decode on CPU-only builds uses F16C (`_cvtsh_ss`): the software conversion was 8% slower
    on fire. GPU builds use Half's conversion everywhere, since the HIP compiler can't take
    immintrin.h and every unit must see the same inline definition.
- **Results:** pyro (density 3.1M + temperature 4.3M voxels) rewritten with the half flag:

  | | float grids | half grids |
  |---|---|---|
  | .nvdb (grids in memory) | 49.3 MB | 26.7 MB |
  | peak RSS, CPU render | 74 MB | 55 MB |
  | fire, CPU 64 spp 320x400 | 2.89-2.93 s | 2.90-2.98 s |
  | fire, GPU | 13.98 s | 13.63 s |
  | conversion | 0.14 s | 0.19 s |

  - Half against float grids holding the same values: bit-identical on CPU and GPU, smoke and
    fire modes.
  - Float grids render bit-identically to before (old media code rebuilt for the check).
  - Tests `NanoVDBMedium.HalfBitsDecodeExactly` (all 65,536 bit patterns, F16C against Half)
    and `HalfBitsSampleAsFloat` (random grids with denormals and negatives: 100k trilinear
    samples and 200 majorant boxes equal).
- **Loading only the grids used was already the case:**
  - The delegate converts only the density and temperature grids.
  - `openvdb::io::File::readGrid` reads one grid.
  - pbrt reads the named grids from the .nvdb.
  - With vel, pressure, divergence and flame added to the pyro cache (43.7 MB half, 70.9 MB
    float on disk), conversion stays at 0.15 s and 0.19 s.
- **Not covered:** shader-bound grids (`--grid`, VDB Sample) stay float. Points stay as they
  are.
- **Next:** P6a.2, opt-in `Fp16`/`FpN` for float-saved grids, with the error reported.

**P6a.2 results (2026-12-11, pbrt patch 150): opt-in quantized grids.**

- **What it adds:**
  - `punkray_vdb2nvdb --quantize fp16 | fpn[:tol]` converts density and temperature grids to
    NanoVDB `Fp16` or `FpN`.
    - `Fp16`: 16 bits between each leaf's minimum and maximum.
    - `FpN`: 1-16 bits per leaf, the fewest that keep every voxel within tol × the grid's
      active value range (default 0.005).
    - With fp16, grids the lossless half path takes stay half.
  - It compares every leaf value with the float grid and writes `out.nvdb.stats`.
  - Delegate settings: `pbrt:volumeQuantize` (off, fp16, fpn; default off) and
    `pbrt:volumeQuantizeTolerance` (default 0.005). The delegate prints one line per grid, for
    example: `"density" as fpn: 22.1 -> 4.6 MB, max error 0.0169 (0.5% of range), rms 0.115% of
    range`.
  - pbrt's `PunkRayMediumGrid` takes Fp16 and FpN grids (NanoVDB's trilinear sampler).
- **Pyro fire, 320x400, the original float cache.**
  - Render error, from `errstats.py` (scratch `p6a`):
    - Relative RMSE of luminance (eps 0.01) against a float 1024 spp reference with another
      seed. Mean is the luminance ratio at 1024 spp.
    - Same seed: against float at 1024 spp with the same seed (mostly decorrelated paths,
      since a changed density changes the tracking decisions).

    | grids | grid MB | 16 spp | 64 | 256 | 1024 | mean | same seed | CPU 256 spp | peak RSS |
    |---|---|---|---|---|---|---|---|---|---|
    | float | 47.0 | 0.0530 | 0.0271 | 0.0147 | 0.0093 | 1.0000 | - | 11.6 s | 76 MB |
    | fp16 | 25.4 | 0.0530 | 0.0271 | 0.0147 | 0.0093 | 1.0000 | 0.0002 | 11.7 s | 53 MB |
    | fpn 0.001 | 13.6 | 0.0526 | 0.0273 | 0.0147 | 0.0093 | 1.0000 | 0.0049 | 12.4 s | |
    | fpn 0.005 | 10.3 | 0.0526 | 0.0273 | 0.0147 | 0.0093 | 0.9999 | 0.0056 | 12.3 s | 37 MB |
    | fpn 0.02 | 7.4 | 0.0522 | 0.0270 | 0.0149 | 0.0098 | 0.9991 | 0.0076 | 11.8 s | |

  - Quantization error by grid (`.stats`; max error and rms as % of the grid's range):

    | grids | density max | density rms | temperature max | temperature rms |
    |---|---|---|---|---|
    | fp16 | 0.00066% | 0.00008% | 0.00077% | 0.00011% |
    | fpn 0.001 | 0.1% | 0.021% | 0.1% | 0.020% |
    | fpn 0.005 | 0.5% | 0.115% | 0.5% | 0.098% |
    | fpn 0.02 | 2% | 0.54% | 2% | 0.50% |

  - Fp16 is invisible.
  - FpN at 0.5% is within the noise up to 1024 spp. At 2% it shows at 1024 spp (0.0098
    against 0.0093, energy -0.09%).
  - GPU, 256 spp against GPU float, same seed: fp16 0.0061, fpn 0.005 0.0130, energy within
    0.03%; 8% and 12% slower than float on the GPU.
- **Found on the way (not P6a):** this fire scene renders more slowly on the GPU than on the
  CPU: 55 s against 11.6 s at 256 spp, and 13.6 s against 2.9 s at 64. That is a target for
  the rest of P6 (majorants, tracking).
- **Next:** P6 proper: majorant grid resolution and tracking. Start with why the GPU is 4-5x
  slower than the CPU on fire.

## P7. Light-sampling audit

Check that instanced emitters, moving emitters and textured area lights (patches 46, 47) go
through the BVH light sampler with sensible bounds, not a uniform or power fallback. Measure on
a scene with many instanced lights. Small; may find nothing.

Added 2026-12-09 (from RenderMan 28):

- **Particles as emitters:** RenderMan 28 renders points as mesh lights in XPU. For FX:
  sparks and embers lighting the smoke around them. Add a cheap emissive point/sphere primitive
  fed from USD points (per-point radius and emission, temperature → blackbody as in patch 84),
  sampled through the BVH light sampler like any area light. Check: a spark cloud inside smoke,
  equal-time noise against today's emissive spheres, and the same converged image.
- **UsdLux conformance check:** RenderMan 28 added "Directional Cone Attenuation" for cone
  lights and "Spherical Area Normalization" for distant lights to match UsdLux more closely,
  and warns that Houdini scenes may change on upgrade. Check HdPunkRay's spot (shaping cone,
  softness, focus) and distant (angle, normalize) lights against the current UsdLux spec and
  Karma in Solaris, and document any difference. Fix only where Punk Ray disagrees with the
  spec, not to match a renderer.

**P7 results (2026-12-11, pbrt patch 156): a light BVH inside instanced and moving emitters.**

- **Found:** the BVH light sampler sees an instanced emitter (patch 47) as one light per
  instance and emissive shape. Inside it, a triangle was picked by power alone, wherever the
  shading point was. The delegate writes moving emitters (transform motion in the shutter) the
  same way, as one-instance objects. Emitters moved in the viewport are not affected: P1.5b
  doesn't promote emitters to instances, so they are remade with a light per triangle.
- **Change:**
  - Each prototype emitter also gets a `BVHLightSampler` over its triangle lights in prototype
    space, shared by its instances.
  - SampleLi and `PunkRayMeshPDF` take the shading point and normals into prototype space (the
    instance's inverse transform at the sample's time) and use it there. Both see the same
    context, so the pmf is exact under non-uniform scale and motion.
  - The power alias table stays the fallback (no power, or `PUNKRAY_MESH_LIGHT_BVH=0`).
  - Upstream bug fixed on the way: `monotonic_buffer_resource` (the scene's per-thread
    allocators) aligned offsets within a block whose memory started right after a 24-byte
    header, so its addresses were only 8-byte aligned; `alignas(32)` light BVH nodes faulted.
    Block memory now starts on a 64-byte boundary.
- **Corridor of 100 lamps in one mesh over a floor (128 spp, rel RMSE against 1024 spp):**

  | | CPU | GPU | rel RMSE | mean |
  |---|---|---|---|---|
  | plain mesh (a light per triangle) | 1.25 s | 1.42 s | 0.0735 | 0.9999 |
  | instance, by power (before) | 0.98 s | 1.43 s | 0.3078 | 0.9985 |
  | instance, prototype BVH | 1.24 s | 1.47 s | 0.0737 | 0.9996 |
  | moving instance, by power (before) | 1.13 s | 1.45 s | 0.3095 | 1.0000 |
  | moving instance, prototype BVH | 1.39 s | 1.49 s | 0.0714 | 0.9999 |

  - At equal noise: instance 14× (CPU) and 17× (GPU); moving 15× and 18×.
- **Checks (`tests/instanced_lights`):** all pairs within noise, plus two new ones: a mesh of
  12 quads (mixed facing) instanced under rotation and non-uniform scale against the same quads
  pre-transformed (1.0000), and the same mesh moving in the shutter, BVH against the alias
  table (1.0002). The hdPunkRay PointInstancer of 100 emissive quads against separate meshes:
  mean 1.0000.
- **Still open in P7:** ~~textured area lights' bounds~~ (done, below); ~~particles as emitters~~
  (done, below); ~~the UsdLux conformance check~~ (done, below).

**P7 results (2026-12-12, pbrt patch 157): importance sampling inside textured emitters.**

- **Found:** the open item (bounds from the texture's largest point value) was the small part.
  Fixing it alone changed nothing measurable (a ramp-textured quad: rel RMSE 0.161 -> 0.162).
  The noise came from inside the light: a textured triangle (an emission texture, or a USD rect
  light's image, both written as two triangles) sampled its points uniformly by area, so a sign
  with a few bright spots on black was sampled mostly where it is black.
- **Change:**
  - Each textured triangle light gets a table over its sample space (`Triangle::Sample(u)`,
    uniform by area): about a cell per texel it covers (2..32 a side; 4 x 4 for textures
    without a known resolution, e.g. primvars). A cell's value is the largest of a lattice of
    lookups, its edges included (about one per texel; image textures read the MIP level of the
    lattice spacing, `TextureEvalContext::punkrayAreaMean`), so a feature anywhere in a cell is
    never under-valued; every cell gets 2% of the mean on top (unbiased where the lookups saw
    black). Not made where the table is nearly flat (max <= 1.25 x mean): those keep pbrt's
    spherical triangle sampling, so untextured scenes are unchanged.
  - `SampleLi` samples the table, then the point by area; `PDF_Li` inverts the hit's
    barycentrics (`Triangle::PunkRayHitBarycentrics`, `InvertUniformTriangleSample`). Instanced
    and moving emitters (patch 47's mesh mode) use the prototype triangle's table (`PunkRayMeshPDF`
    from the hit in prototype space).
  - Power for the light BVH: the texture's mean over the shape (8 area-mean points) instead of
    the largest point value; image lights use their own triangle's part of the image (pbrt took
    the whole image's mean for every triangle).
  - A first version took each cell's value at its centre only: a cell partly covering a spot
    was valued at the floor, 4000x too low, and direct light got 1.5x noisier. Hence the lattice
    maximum.
  - `PUNKRAY_EMIT_DIST=0` turns the table off.
- **Measured (`tests/textured_lights/run.sh`; 64 spp, mean pixel variance over 8 seeds, CPU
  volpath; 16384-spp references made without the table):**

  | Scene | mean / ref (off, on) | variance off -> on |
  |---|---|---|
  | ramp u^8 texture | 1.0006, 0.9999 | 7.7x lower |
  | sparse spots (emission texture) | 1.0002, 0.9996 | 49x lower |
  | the same, instanced (mesh mode) | 1.0000, 0.9996 | 54x lower |
  | the same image as the light's own `filename` (rect light) | 1.0018, 0.9998 | 47x lower |

  - At 4096 spp with the table against the 16384-spp reference: 10 x 10-pixel blocks within
    0.994-1.005 (ramp 0.999-1.001). Wavefront equals volpath (same noise).
  - Render time on these small scenes +10-20% (0.12 -> 0.13 s, 0.14 -> 0.17 s).
  - GPU (`GPU=1`): the same variances and means as the CPU. Section 4 80/80 + 80/80 (untextured
    scenes unchanged); Typhoon materials 34/8/0 (ratios identical), usdlux 326/328, linking
    2/2/1, no fixture changed class, 0 "hdpbrt failed".

**P7 UsdLux conformance check (2026-12-12): nothing to fix.**

- **Against the spec** (OpenUSD 26.08 `usdLux/schema.usda`): Punk Ray's shaping (focus
  |cos|^focus, focus tint lerp, cone cut-off, cone softness as 1 - smoothstep over the off-axis
  angle from lerp(softness, cutoff, 0) to the cutoff, IES angleScale in all three cases) and the
  distant light's `normalize` (pi sin^2 theta_max, (2 - sin^2 theta_max) pi past a hemisphere,
  angle clipped to [0, 360)) are the spec's formulas, as in Typhoon's code. Unauthored shaping
  inputs come from Hydra with the schema's fallbacks (cone 90), as in Typhoon. One spec
  ambiguity: `shaping:ies:normalize` says the sample is multiplied by the profile's power while
  the text says the power is kept; Punk Ray divides (as Typhoon).
- **Against Karma** (`tests/usdlux_karma/run.sh`: husk for both, 256 spp, grey floor; spot =
  sphere light r 0.05 at 3 m):

  | Scene | Punk Ray / Karma | Who follows the spec |
  |---|---|---|
  | spot, cone 30 hard | 1.004 every ring | both |
  | spot, focus 4 | 1.004 | both |
  | spot, focus 4 + tint | 1.003, same edge colour | both |
  | spot, cone 30 softness 0.5 | 0.93 (edge rings 0.83, 0.66) | Punk Ray: soft/hard 0.974, 0.476 against the spec's 0.978, 0.478 (1-1.5 m); Karma 0.985, 0.572 = a smoothstep over the cosine (0.988, 0.575) |
  | distant, angle 0 and 10, normalize | 1.004 (analytic 0.1378, Punk Ray 0.1378) | both |
  | distant, angle 200, normalize | 1.018 | Punk Ray (analytic 0.1508, Punk Ray 0.1508, Karma 0.1480) |

- ~~Left in P7: particles as emitters~~ (done, below).

**P7 results (2026-12-12, pbrt patches 158-159): particles as emitters.**

- **Found:**
  - USD Points never emitted in Punk Ray: an emissive material on points gave no light.
  - Moving mesh emitters were too dark (a bug from before this work): for small triangles, light
    sampling used the mesh's pose at shutter open.
- **Change:**
  - New shape `"punkrayparticles"`: one cloud with per-particle radius, primvars and motion. Each
    particle is a light in the light BVH, sampled by the cone it fills as seen from the shading
    point; also inside instances.
  - Points whose material emits are written as one cloud; other points stay spheres. Emission
    colour can come from a primvar, or from MaterialX `ND_blackbody` with the temperature in a
    primvar (optionally times a constant): the black body's own spectrum at the luminance of
    white, as patch 84's lights. Authored motion and `velocities` blur them.
  - The light BVH builds in parallel: a scene of 1M particles is ready in 0.94 s (was 11.97 s).
  - Deforming mesh lights are sampled at the ray's time (patch 159).
- **The same converged image** (`tests/particles/run.sh`; particles / emissive spheres, mean):
  1.0001 (in fog 1.0002), instanced 1.0003 (0.9985), non-uniformly scaled 1.0001, moving 1.0029
  against the mean of 32 static renders, temperatures against `"blackbody L"` 0.9996. Wavefront
  and GPU agree. Against the power light sampler at 4096 spp: 0.9999 (10k), 0.9995 (1M).
- **Spark cloud in smoke** (`tests/particles/scale.sh`, 480 x 320, 64 spp, 4 seeds, CPU):

  | Sparks | | variance | time | memory |
  |---|---|---|---|---|
  | 10k | spheres | 0.00314 | 4.10 s | 84 MB |
  | 10k | particles | 0.00315 | 3.95 s | 38 MB |
  | 100k | spheres | 0.00454 | 7.47 s | 594 MB |
  | 100k | particles | 0.00457 | 5.83 s | 157 MB |
  | 1M | particles | | 13.8 s | 1.31 GB |

  - The noise per sample is the same (both are sampled by the cone they fill), so variance x time
    is 4% lower at 10k and 21% lower at 100k. The gain is memory and load time.
- **Through the delegate** (`tests/particles/run_usd.sh`, husk, Points / sphere meshes, mean): colour
  0.9994, temperature 0.9995, velocities 0.9995, instanced 0.9990. Live edits
  (`tests/particles/live_edits.py`): 11 of 12 edits give a new session's image exactly; switching
  emission back on gives the same means with different noise (the lights come in another order).
- **Moving mesh emitters** (`tests/deforming_lights/run.sh`, three keys against 48 static renders):
  means 0.9994-1.0001. Before patch 159 the test floor near small moving emitters read 0.857 of
  the truth, and some scenes aborted.
- **Regression checks:** section 4 80/80 + 80/80, unit tests (CPU 495, GPU 496) pass, Typhoon
  materials 34/8/0, usdlux 326/328, linking 2/2/1 with no fixture changing class and 0 "hdpbrt
  failed". Points that don't emit render byte-identically to before.
- **Open:** a mesh light of 1152 deforming triangles is slow on the GPU (27 s against 5.5 s on the
  CPU, 256 spp), as it was before these patches.
- **Limits:** temperature graphs other than a primvar (times a constant) or a constant use the
  input's value, with a warning.

## P8. Memory

- Quantized normals (oct-encoded) and UVs (half floats) where precision allows.
- 16-bit index buffers for small meshes.
- Motion samples share unchanged vertex data.
- Displacement dicing on demand with a geometry cache (instead of pre-dicing into PLYs), tied
  to P1.6's threshold re-dicing.
- Check: peak RSS on Typhoon and the groom, and images within noise.

**P8.0 measured first (2026-12-13).** An 8M-triangle mesh (`make_bigmesh.py`), CPU, the delegate's
default Embree: 2.55 GB peak, about 286 bytes per triangle. The vertices and indices the ideas above
would pack are 18 of them.

| per triangle | bytes | |
|---|---|---|
| `GeometricPrimitive` (material, medium, alpha, ids, link mask again for every triangle) | 80 | P8.2: shared per shape, 16 left |
| pbrt's BVH nodes, built per shape and never traversed under Embree | 56 | P8.1: not built |
| Embree's BVH | 60 | needed |
| Embree's vertex and index copies, three vertices per triangle | 48 | P8.3: shared vertices, about 18 |
| `Triangle`, two primitive pointers | 24 | |
| the mesh's own vertices and indices | 18 | |

So the order is P8.1, P8.2, P8.3 (images unchanged by all three), then measure again before packing
normals or indices.

**P8.1 results (2026-12-13, pbrt patch 168).** Under Embree a shape's root is its list of primitives and
their bounds, without BVH nodes (first build and edits; instance prototypes keep theirs for now). CPU
volpath, replayed captures (`tests/perf/capture_scenes.sh`), peak memory and the whole run at 1 spp:

| scene | peak MB | s |
|---|---|---|
| bigmesh (8M triangles) | 2551 -> 2179 | 1.15 -> 0.72 |
| shaderballs | 1213 -> 1056 | 0.78 -> 0.64 |
| rock | 405 -> 373 | 0.51 -> 0.47 |
| cubes50k | 646 -> 625 | 1.58 -> 1.47 |
| hair | 236 -> 222 | 0.74 -> 0.72 |

- Images: identical but for rays that hit an edge of two faces exactly, where the order of triangles
  decides which face it is: at 32 spp 8 of 230400 pixels of cubes50k and 1 of 1.44M of shaderballs
  (eight changed pixels logged ray by ray in two 5000-cube scenes: each one such a ray).
- A deformed mesh is now always updated in place under Embree (no old tree to get loose). The
  product cache has no `.bvh` files for shapes of Embree scenes.

**P8.2 results (2026-12-13, pbrt patch 169).** A `GeometricPrimitive` is its shape and a pointer to a
record its shape's primitives share (`PunkRayPrimitiveData`; a triangle that emits has one of its own,
for its light): 80 -> 16 bytes. Byte-identical on the 80 comparison scenes (volpath, wavefront, GPU) and
the five below; GPU time unchanged (`cycles_scene` +0.3%, `volume_scene` -0.3%, within the spread).

| scene (CPU volpath, peak MB) | before P8 | P8.1 | P8.2 | P8.3 |
|---|---|---|---|---|
| bigmesh | 2551 | 2179 | 1690 | 1462 |
| shaderballs | 1213 | 1055 | 877 | 795 |
| rock | 405 | 374 | 308 | 279 |
| cubes50k | 646 | 625 | 592 | 577 |
| hair | 236 | 221 | 207 | 206 |

**P8.3 results (2026-12-13, pbrt patch 170).** Embree's copy of a mesh shares vertices between its
triangles (static and deforming), unless the mesh has more vertices than they have corners (a small
material part of a big mesh). Byte-identical on the 80 scenes with Embree (five with deforming
meshes) and the five above; times unchanged.

**P8.4, the same for the GPU: tried and dropped (2026-12-13).** HIPRT builds its own BVH too, but
`HiprtAccel` falls back to pbrt's when pbrt's watertight test rejects HIPRT's candidate (a ray along a
shared edge). Without the nodes those rays went through: `cubes50k` 0.14% brighter, 8718 pixels
changed. What it would save: 46 bytes per triangle and 0.3 s on bigmesh. To get that, the fallback
would have to accept HIPRT's hit with its barycentrics, as the Embree one does. Not done.
(Done in patch 190, with two faults. It took HIPRT's hit for every candidate pbrt's test rejects, also
those rejected for their distance: the surface a ray was just spawned on. A path crossing a medium's
interface without a material then hit the same interface again for ever. Patch 199: only a miss at an
edge takes HIPRT's hit; otherwise the search goes on behind the candidate, for shadow rays too. And
nothing limited how loose a refit shape's HIPRT tree got: patch 200, SCENEAPI.md.)

Regression set for P8 (patch 170 against 167): section 4, the unit tests, the Typhoon comparisons and
the husk tests pass; GPU time unchanged (volume -0.15% +- 0.13%). Section 4's images are
identical except one pixel (8e-4 of the mean) of `gen_splats_only` seed 2 on the GPU: that render has
two possible results, about half the time each, in old builds too (runs back to patch 6 have either).

**P8.5-P8.6 results (2026-12-13, pbrt patches 171-172): the CPU wavefront's queues.** They take up to
0.9 GB at a million paths per pass. Trying smaller passes showed two unrelated costs:

- P8.5: arrays over 256 KB all started at the same place in a page, so a path's values in ~100 arrays
  evicted each other from the L1 cache (a step of 25% in CPU time exactly at 65,536 paths). Each array
  now starts at another cache line. Images byte-identical on the 80 scenes.
- P8.6: every loop woke all threads, however short its queue. Loops of up to 16 paths now run on the
  calling thread, longer ones wake as many threads as they have pieces. On 6 of 80 scenes (and some
  albedo guides) the rounding changed: the same image at any thread count and loop size, typically
  within 1e-5 of the mean, 5e-3 at worst (one pixel set of `translucent_bsdf`, mean -1.5e-7).

| scene, s (best of 3) | before | P8.5 | P8.6 | P8.6, 256K paths | P8.6, 64K paths |
|---|---|---|---|---|---|
| shaderballs, 16 spp | 41.0 | 31.1 | 27.9 | 29.5 | 33.5 |
| hair, 16 spp | 27.5 | 20.5 | 20.2 | 21.0 | 22.6 |
| rock, 32 spp | 18.2 | 13.2 | 13.2 | 13.3 | 13.5 |
| cubes50k, 64 spp | 14.3 | 10.6 | 10.4 | 10.4 | 10.5 |
| peak MB, shaderballs / hair / rock | 1681 / 1056 / 1049 | same | same | 1094 / 576 / 579 | 824 / 322 / 362 |

The pass stays at a million paths, the fastest; `PUNKRAY_WAVEFRONT_BATCH` sets it. A smaller default or
a render setting is Jens's call. Regression set (patch 172 against 170): all pass; volpath and GPU
images identical.

## P9. XPU: CPU and GPU on one frame (measurement, then a cheap experiment)

**Why.** XPU (RenderMan's term) gives two things:
- the same image on any device;
- both processors working on one frame.

Punk Ray already has the first: one source for CPU and GPU, plus wavefront/volpath parity
(GPUPLAN W, patch 49). The second depends on how fast the CPU is relative to the GPU:
- With a big discrete GPU, the CPU adds about 10–25%.
- On Strix Halo, 16 Zen 5 cores sit next to an iGPU in 128 GB of shared memory, with no
  copies over PCIe: close to the ideal XPU machine.
- Shared memory bandwidth (LPDDR5X) and one shared power budget mean the gain is less than the
  sum. Possibly 1.3–1.7×: an estimate, not a promise.

**Recommendation.** The consistency benefit of XPU is one Punk Ray already gets. The combined
speed is worth testing on Strix Halo specifically. Render one representative scene three ways
and compare samples per second:

1. CPU volpath;
2. CPU wavefront;
3. GPU.

(Part of P0.) **If CPU volpath is more than about a third of the GPU's speed, do the experiment
below.** If it's much less, put the effort into P1, P4, P2 and P5, which help every device.

**The experiment (about a day).** The delegate starts two children, `punkray-hip --gpu`
(wavefront) and `punkray` (CPU volpath, the CPU's efficient integrator), and gives them
**disjoint sample-index ranges** rather than different seeds. It uses the sample-range code
`--debugstart` already has, as L16.2 does. The merged image is then exactly a single render of
the combined range.

- Hand out ranges in small chunks so the faster device takes more.
- Merge the streamed films by adding weighted sums (RGBFilm stores sums, so merging is
  addition).
- Hold back two CPU cores for the GPU feeder thread and Houdini's UI.
- **Measure:** samples per second combined vs GPU alone, with both running at full load (the
  power and bandwidth limits only show under load). Also check the merged image against a
  single-device render of the same range.

**Costs if adopted.**
- Two scene builds (pbrt BVH and HIPRT): about double the build time and memory, partly shared
  on the APU.
- Only wavefront/volpath: bdpt and sppm stay CPU only.
- Adaptive sampling (P4) and the denoiser must use the merged statistics.
- Harder debugging: a mismatch can come from either device or the merge.

**Decision after the experiment:** adopt it as `pbrt:device` = `xpu`, or drop it and note the
numbers here.

**Experiment, 2026-12-06** (CLI, temporary `PUNKRAY_SAMPLE_RANGE=start,count` in both
integrators; hook kept outside the tree). `punkray-hip --gpu` (wavefront) and `punkray`
(volpath, 30 threads) run at once on complementary ranges of one zsobol sequence, split by their
solo speeds; images merged by sample count. Wall times, whole process:

| Scene | GPU alone | CPU alone | Both | vs best single |
|---|---|---|---|---|
| test_scene, 256 spp | 10.8 s | 13.8 s | 8.0 s | 1.35x |
| volume_scene, 256 spp | 17.7 s | 15.5 s | 10.4 s | 1.49x |
| open_pbr glass (128x128), 256 spp | 4.8 s | 3.0 s | 3.4 s | 0.88x |
| open_pbr glass (128x128), 1024 spp | 16.1 s | 9.3 s | 8.3 s | 1.12x |

- Contention: each device did its share about 30% slower than alone (shared power and
  memory bandwidth), so the gain is the low end of the 1.3-1.7x estimate.
- Startup: GPU 0.8-1.5 s (HIP init), CPU 0.1-0.8 s; short renders lose (glass 256 spp). A
  persistent server (L4) removes most of it.
- Where one device is much faster (glass, and subsurface by H5's numbers), the other adds little.
- Merged means match single-device renders (test, volume within 1e-4; glass within its noise).
  Merging normalized images by sample count is not bit-exact (filter weights vary per sample;
  two halves of one device vs the whole: max 7e-4 relative); a real merge adds weighted sums.
- Volpath on the CPU plus wavefront on the GPU is unbiased, not "exactly a single render" as
  written above: that holds only with one integrator on both.

**Decision (Jens, 2026-12-06):** not adopted for now; renders stay on one device until P9b.

## P9b. Hand-off: CPU for first pixels, GPU for convergence — design first

Added 2026-12-05 (Jens: "use what it's best for per case, not either/or"). The variant of XPU
that suits interactive work. The CPU reacts to an edit with low latency; the GPU supplies
throughput once its world has caught up. It complements P1.5b: promotion makes rigid moves
cheap everywhere, but many edits still need GPU rebuilds (deformation, topology, emissive
shapes, shapes added or removed, and anything on a discrete GPU, where uploads cross PCIe).

- **Both worlds stay current.** The render server (or the child process) holds a CPU wavefront
  world and a GPU world of the same scene, and every commit is applied to both. CPU commits are
  cheap; on the APU the memory is shared and plentiful.
- **On every edit:**
  1. the CPU starts at once, rendering the first passes (at reduced resolution while a drag is
     in progress: ARCHITECTURE 3.6);
  2. the GPU commits in parallel;
  3. when the GPU is ready, it takes over the remaining passes and the CPU stops.

  When the GPU's commit is faster than the CPU's first pass (small edits after P1.5b), the
  GPU simply starts first and the CPU does nothing.
- **Nothing is thrown away.** Each device renders **disjoint sample-index ranges** (as in P9),
  so the merged film equals a single render of the combined range. Merging adds the weighted
  sums (RGBFilm stores sums). The AOV accounting identity (CLOSUREPLAN 2c) holds per device and
  therefore after the merge, including LPE states.
- **The same estimator on both:** wavefront CPU and GPU only (not volpath on the CPU), so the
  merge is exact, not merely unbiased. Their parity is already tested (74/74 scenes).
- **Interaction with adaptive sampling (P4) and the denoiser:** per-pixel statistics are merged
  before any decision; the denoiser runs on the merged film.
- **Display:** the sink shows the merged film; the first image after an edit is the CPU's.
- **Power and bandwidth on the APU:** the CPU runs only briefly after each edit, so contention
  is small. Measure the GPU's throughput while the CPU runs.

**Checks:**
- the merged image equals a single-device render of the same total sample range (wavefront CPU
  vs GPU tolerance);
- AOV and LPE sums equal the beauty after the merge;
- time to first pixel after an edit equals the CPU's (or the GPU's, if faster);
- time to N spp no worse than GPU alone.

**Decision:** adopt as `pbrt:device = auto`, meaning CPU first and GPU for convergence. It's
the default when both devices are present, if the checks pass.

### P9b design (2026-12-15)

**What changed since the sketch above.** P1.3–P1.7 and P10 made GPU edits nearly as quick as CPU
ones. The numbers recorded since then:

| Edit | CPU | GPU |
|---|---|---|
| texture edit (in place) | 0.18 s | 0.27 s |
| dome light edit | 0.36 s | 0.45 s |
| deformation | 0.28–0.33 s | 0.37 s |
| 2M-triangle deformation, commit only | 0.05 s | 0.11 s |
| rock, first render through husk (first pixel) | 1.51 s | 0.4 s |

So on common edits the hand-off would gain about 0.1 s, and on scene open the GPU can already be
first. Where it could still gain more: edits that rebuild the whole world (texture type changes,
topology changes, prims added or removed), heavy volumes (GPU renders fire 2.3x slower than the
CPU), and discrete GPUs (uploads over PCIe; not testable here).

**Step 0: measure before building (half a day).** For each kind of edit, time to first pixel with
the CPU wavefront, CPU volpath and the GPU: camera move, light, material, texture, texture type,
rigid move, deformation, topology change, prim added, scene open. Scenes: shaderballs, rock, a
pyro scene, the 5000 cubes. The P1 harness (`world_edits.py`) was in a scratchpad and is gone; a
new one goes in `tests/perf/`. Also time the GPU commit while the CPU renders: on the APU the GPU
world is mostly built by CPU threads, so the CPU render can slow the GPU commit it is covering for.

**Gate:** build P9b only if the CPU wavefront is first by 0.2 s or more on edits Jens makes often.
Otherwise write the numbers here, close P9b, and speed up the GPU's slow kinds of edits directly.

**Step 0 results (2026-12-15, patch 179).** `tests/perf/edit_capture.py` (hython: the delegate on
the CPU records the scene API stream of 7-10 edits at 1280x720, 1 spp) and `tests/perf/edit_timing.py`
(replays each stream per device after a warm-up stream, with a product cache as the delegate has
one; median of 3, the first run fills the cache). First full image = commit + 1-spp render, seconds:

| Scene | Edit | CPU wavefront | CPU volpath | GPU | world |
|---|---|---|---|---|---|
| shaderballs | open | 1.14 | 0.40 | 0.84 | rebuilt |
| | camera, light, material, texture file | 0.97 | 0.26-0.27 | 0.37 | kept |
| | texture disconnected | 0.98 | 0.26 | 0.37 | kept |
| | first move of a ball (promotion) | 1.08 | 0.37 | 0.78 | kept |
| | deformation (3038 points) | 1.04 | 0.33 | 0.44 | kept |
| | prim added | 1.20 | 0.42 | 1.22 | rebuilt |
| | prim removed | 0.87 | 0.28 | 1.12 | rebuilt |
| rock (displaced) | open | 0.64 | 0.33 | 0.37 | rebuilt |
| | camera (re-dices) | 0.62 | 0.32 | 0.21 | kept |
| | light, material, texture file | 0.57-0.63 | 0.13 | 0.12-0.13 | kept |
| | texture disconnected | 0.73 | 0.32 | 0.61 | rebuilt |
| | rigid move, deformation | 0.64-0.65 | 0.28 | 0.18-0.20 | kept |
| | prim added / removed | 0.73 / 0.42 | 0.32 / 0.27 | 0.60 / 0.55 | rebuilt |
| pyro | camera, light, moves | 0.37-0.43 | 0.08-0.10 | 0.08-0.11 | kept |
| | prim added / removed | 0.55 / 0.48 | 0.16 / 0.13 | 0.52 / 0.49 | rebuilt |
| 5000 cubes | camera, light, moves | 0.65-0.68 | 0.09-0.12 | 0.11-0.17 | kept |
| | prim added / removed | 0.84 / 0.81 | 0.20 / 0.20 | 0.58 / 0.59 | rebuilt |

(CPU volpath from the run without a product cache; its numbers hardly depend on it. Without the
cache the GPU's rebuilds took 0.5-0.8 s longer on shaderballs and rock.)

- **The gate fails.** The CPU wavefront is never first by 0.2 s, and on most edits it is
  0.3-0.6 s behind the GPU. Its best case is removing a prim on shaderballs (0.87 vs 1.12 s).
- **The CPU wavefront is slow per sample, not slow to start:** shaderballs 1/4/16 spp take
  0.64/2.53/9.83 s (0.61 s per spp, 0.03 s fixed), volpath 0.14/0.52/1.93 s. So in a hand-off
  it would be the slowest of the three, even during the GPU's build.
- **CPU volpath would be first** on every rebuild, by 0.3-0.8 s, but merging it with the GPU is
  only unbiased (P9). A version that shows its image until the GPU's first one and then discards
  it needs no merge, but costs a second process and world for 0.3-0.8 s earlier pixels on
  rebuilds only.
- **Where the GPU's rebuild goes** (shaderballs, prim added, 0.83 s full build; CPU 0.21 s):
  0.32 s at the start with no log line (likely freeing the old GPU world, not confirmed), HIPRT
  0.15 s, 0.23 s after HIPRT before the camera (likely the wavefront queues allocated again), shapes
  and per-shape BVHs about 0.1 s. Prims added or removed and a disconnected texture rebuild the
  whole world on every device.
- Not measured, since the gate failed: the GPU's commit while the CPU renders.

**P9b closed (Jens, 2026-12-15).** The gate failed; the GPU's full-rebuild cost is attacked
directly instead (below).

**GPU full rebuilds, step 1 (2026-12-15, patch 180).** The rebuild split, confirmed with new
timing lines (shaderballs, prim added, warm product cache): freeing the old world's GPU capture
set 0.32-0.33 s (one `hipFree` per tracked block), the integrator's queues 0.25-0.26 s (one
`hipMallocManaged` per array), pixel state 0.02 s, HIPRT 0.15 s. Now `FullBuild` frees the old
world with recycling: `FreeCaptured(set, true)` keeps the set's blocks in a size-keyed cache
(zeroed with one `hipMemset` each), the next world's allocations of the same size take them, and
what is left is freed after the build (`FreeRecycled`). Freeing 0.33 -> 0.038 s (the zeroing),
queues 0.26 -> 0.0005 s, leftovers 0.002 s: full build 0.83 -> 0.245 s. Renders no slower. Final
images byte-identical to patch 179 on the shaderballs, rock, pyro and cubes streams.

**Found on the way: GPU crash after a shape's first move (patch 179 and earlier).** "Illegal memory
access" in a render after the first move of a shape (promotion, P1.5b), in ~40% of runs, always
with `PUNKRAY_HIPRT=0`. A stack overflow, not a bad pointer: the trace kernels recurse through
`Primitive::Intersect` (~2-3 KiB per level), `IntersectShadow`'s fixed stack is 8736 bytes per lane,
and a hit inside a promoted shape (or any instance) needs up to ~8.4 KiB; pbrt sets 8192. Measured
needs: shaderballs unpromoted 5-6 KiB, promoted 8.2-8.4 KiB. On gfx1151 12288 costs no time on any
of the four scenes, 13312 and up halve occupancy (2x render time). Default now 12288
(`PUNKRAY_GPU_STACK` overrides); 12/12 runs pass, byte-identical. Deeper nesting can't happen on
the GPU today (procedurals are expanded at build there, no chunk level; pbrt doesn't nest
instances; promotion is top-level only); if it ever can, shrink the recursive frame (the dispatch inlines all nine primitive types'
bodies) or traverse instances without recursion. Debug aids kept: `PUNKRAY_GPU_SYNC=1` (wait for
each kernel, log its name), `PUNKRAY_CHECK_GPU_POINTERS=1` (walk everything the traversal reaches
and check it is in live tracked GPU memory). The checker found nothing here.
`PUNKRAY_GPU_RECYCLE=0` frees the old world as before.

Open, found on the way (not from patch 180: the same with recycling off and the old stack):
`pbrt_test --gpu --gpu-memory device` fails PunkRayAPI.DeferredProceduralAcrossViews (black image)
and DeferredProceduralEdits(Wavefront) (every edit a full rebuild); managed memory and CPU pass all
45. Device mode was last checked in full at patch 117, before procedurals (145).

Next: in-place prim add/remove (both devices): done, P1.9 (patch 181). Then the rest of the GPU
world build (~0.19 s).

**Design, if the gate passes.**

- **Two processes**, `punkray --serve --api` (CPU wavefront) and `punkray-hip --gpu --serve --api`,
  each with its own world. Every commit goes to both (the same chunks). One process with both worlds
  would mean undoing `Options->useGPU`, which is process-wide (allocators, ParallelFor, textures).
  Memory: two worlds. On the APU that's two copies in the same 128 GB.
- **The CPU always runs the wavefront integrator**, the GPU's estimator. Volpath on the CPU would be
  unbiased but not the same image (P9's finding).
- **The hand-off is a resume.** L16 checkpoints already hold everything the film has: colour and
  weight sums, alpha, denoise guides, AOV and light-path sums, the adaptive state. A resumed render
  equals an uninterrupted one bit for bit. The sequence after an edit:
  1. both processes commit; the CPU renders from sample 0 as soon as its commit is done;
  2. when the GPU's commit is done, the CPU is told to stop at the end of its current sample
     (sample k - 1), and the GPU starts at sample k at once, into an empty film;
  3. the CPU finishes sample k - 1 and writes its film in checkpoint form (shared memory);
  4. the GPU adds it to its own film between two passes (new: `RGBFilm::PunkRayAddCheckpoint`;
     sums add, depth and ids keep the nearer hit) and only then starts sending pixels.
  The delegate shows the CPU's stream until the GPU reports the merge. If the CPU hasn't finished
  a sample by step 2, it is cancelled and the GPU starts at 0. If the CPU reaches the target first,
  the GPU does nothing.
- **Exactness:** each sample index is rendered once, by one device. The image equals a single render
  up to the CPU/GPU wavefront difference already tested (section 4) and the order of the double
  additions.
- **Not in the first version** (GPU alone, as now): adaptive sampling (its rounds plan from the
  whole film; hand-off at a round boundary later), bakes, path recording, and batch renders unless
  Jens wants them (first pixel matters less there, and L16 limits would have to count both devices).
- **Settings:** `pbrt:device` gains `auto` (CPU first, GPU for convergence). Render stats show the
  hand-off ("CPU 0-3, GPU 3-"). Threads for the CPU render: all but 2, unless step 0 shows the GPU
  commit needs more.

**Steps after the gate:**

| Step | What | Days |
|---|---|---|
| P9b.1 | pbrt: stop at a sample, film to shared memory, add a film between passes (CPU, GPU); tests | 1–1.5 |
| P9b.2 | delegate: two sessions, commits to both, hand-off, display switch, stats | 2–3 |
| P9b.3 | checks below, Houdini scenes, regression and Typhoon | 0.5–1 |

**Checks** (as listed above, made concrete): CPU [0, k) + GPU [k, N) against GPU [0, N) within the
section 4 tolerance, for k = 1, 4, 16 on the 80 scenes; light-path and light-group AOVs sum to the
beauty after the merge; depth, ids and alpha equal the single render's; first pixel after each edit
kind no later than the faster device alone; time to 256 spp no worse than the GPU alone.

## P10. Runtime format — design first

Goal: the scene the API built (P1) can be written out and mapped back in, so a render server
opens a baked shot with no parsing, no composition and no BVH build on the CPU. This is
Remedy's "conversion to runtime" for Punk Ray. The full design and its rules are in
ARCHITECTURE.md 3.2: composed, instancing kept, in-memory layout, content-addressed chunks,
static/animated split, USD stays the source of truth.

- **`Snapshot(path)`** writes one chunk per prototype: the API's buffers as pbrt holds them, with
  offsets instead of pointers. Contents:
  - mesh/curve/point buffers and primvars;
  - pbrt's flat BVH per prototype (`LinearBVHNode` arrays plus the ordered primitive indices);
  - light-sampling data for emissive prototypes;
  - compiled materials and texture references (tiled `.tx`, P2);
  - constant-colour spectral coefficients.
- **The manifest:** chunk hashes, instance tables (transforms, motion keys, visibility and matte
  flags), frame range, per-frame chunks for deforming prototypes, the format version and the
  renderer build hash.
- **`Map(manifest)`** maps the chunks (`mmap`, read-only, shared), fixes up offsets into handle
  tables, builds the CPU top-level BVH over instances, and builds HIPRT geometry from the mapped
  buffers.
  - HIPRT acceleration structures aren't stored: check whether HIPRT 3.x can serialize them. If
    it can't, rebuild at map time, per chunk, in parallel.
  - On the APU, check whether HIP can use the mapped pages directly (`hipHostRegister` on a
    file-backed mapping) instead of copying into managed memory.
- After `Map`, the scene is an ordinary API scene: P1's edits work on it. Edits to mapped
  geometry are copy-on-write: the edited prototype gets its own memory, the file stays
  untouched.
- **Content-addressed names.** A chunk's name is the hash of its inputs. The bake worker
  (ARCHITECTURE A4) computes the hashes; pbrt only reads and writes chunks.
- **Check:**
  - a mapped scene renders bit-identically to the same scene built through the API (CPU), and
    within L4 B's tolerance on GPU;
  - time to first pixel and peak RSS on Typhoon and the shaderball: built vs mapped;
  - two render servers mapping the same shot share pages (`/proc/<pid>/smaps` Shared_Clean);
  - a file from another renderer build is refused with a clear "rebake" message.

### P10 design (2026-12-08): for Jens to agree before any code

Read against the code as it stands after P1 (patches 86-124). Three findings change the plan
above:

1. **HIPRT can save geometry.** HIPRT 3.0 (`src/hiprt`, `HIPRT_VERSION_STR "03002"`) has
   `hiprtSaveGeometry`/`hiprtLoadGeometry` (and `...Scene`). A geometry is one device blob
   whose header holds two internal pointers, which save turns into offsets; load checks the
   RTIP (ray-tracing IP generation) and refuses a mismatch from RTIP 3.1 on. So GPU BVHs can
   be stored per RTIP instead of rebuilt at map time. Load goes through a file name and its own
   `oroMalloc`; reading from a mapped chunk needs a small load-from-memory variant (about 30
   lines, the same header fix-up).
2. **The description is already serializable.** `.prapi` API streams (`punkrayremote.h`,
   step 3) record every API call; over a socket, buffers of 64 KB or more go as sealed memfds
   that the server maps and adopts without copying. A snapshot of what the API built is that
   stream with its buffers written as separate files instead of inline.
3. **pbrt's runtime objects are a pointer graph** (TaggedPointer shapes, materials, textures,
   lights; allocator-owned arrays; `std::vector`s; caches), and almost every one of the 124
   patches touched some of it. Storing it "with offsets instead of pointers" for every type means
   fix-up code for each type, kept up to date by every later patch. But at load, only a few
   build steps cost real time; the rest is made from the description in milliseconds.

**Proposed: description plus cached build products** (instead of a full memory image).

- **Manifest:** the `.prapi` stream of the baked scene (objects, parameters, transforms,
  bindings, instance tables), with buffers as references to chunk files. Plus: format version,
  renderer build hash, render origin (`punkrayWorldFromRender`), frame range, per-frame
  references for deforming prototypes, and per-chunk bounds.
- **Buffer chunks:** a mesh's P/N/uv/indices, curve and splat arrays, as given to
  `UpdateBuffer`. Raw, 64-byte aligned, `mmap`ed read-only and adopted like a memfd (no copy).
- **Product chunks:** the results of the expensive build steps, each keyed by a hash of exactly
  its inputs (buffer hashes, the object's parameter bytes, render-from-object, dicing camera
  for displaced meshes, renderer build hash):
  - render-space mesh arrays after dicing and displacement (what `TriangleMesh` holds);
  - the CPU BVH per shape (`LinearBVHNode` array plus the primitive order as indices into the
    shape's primitives, which are made again in order: cheap, linear);
  - the HIPRT geometry blob per shape and RTIP;
  - light-sampling distributions (dome images, emissive meshes);
  - layered-material albedo tables (step 23).
  `Create*` asks the product cache before computing; a miss computes and (when baking) writes.
  Materials, textures, lights and cameras are made from the description as today.
- **Map** = replay the manifest through the scene API with the product cache attached. After
  it, the scene is an ordinary API scene, so P1's edits work.
- **Copy-on-write:** mapped arrays are read-only. P1.6's refit writes vertices and BVH nodes
  in place, so a mapped shape is copied into the allocator before its first refit (and P1.3-1.5
  paths checked for other in-place writes; a `PROT_READ` mapping turns any miss into a crash in
  tests rather than a corrupted file).
- **GPU memory:** buffers in the L2 arena are copied in from the mapping (memcpy speed).
  `hipHostRegister` on a file-backed read-only mapping is tried in P10.3; if it works on the
  APU, managed mode reads the pages directly.

**Why this and not the full image:** the same load-time savings for the steps that cost time
(after P10.0 confirms which they are), one cache hook per product instead of fix-ups for
every type, and bit-identity with a fresh build is by construction (the products are the same
arrays). The cost: map time includes replaying the description (step 13 measured pbrt's
describe at 17-20 ms for 5000 prims, about 4 µs each) and making primitives from the cached arrays.

**Steps:**
- **P10.0 measure:** world-build split (Create*, dicing, BVH, HIPRT, lights, albedo tables,
  textures) on 5000 cubes, shaderballs, a displaced mesh, pyro, a groom, and Typhoon's heaviest
  fixture; CPU and GPU. Decides which products are worth caching. P0 was never run as a
  suite, so this is also P0's build-stage part.
- **P10.1 snapshot and map, description only:** `Snapshot(dir)` writes the manifest and buffer
  chunks; `Map(manifest)` replays it with mapped buffers. Test: bit-identical to the live scene
  (CPU), within L4 B's tolerance (GPU); a manifest from another build is refused with
  "rebake".
- **P10.2 CPU products:** render-space meshes, per-shape BVHs. Test: bit-identical; time to
  first pixel and peak RSS built vs mapped.
- **P10.3 GPU products:** HIPRT blobs per RTIP (load-from-memory), `hipHostRegister` trial.
- **P10.4 lights and albedo tables.**
- **P10.5 sharing and edits:** two servers mapping one shot share pages
  (`/proc/<pid>/smaps` Shared_Clean); edits on mapped shapes (move, deform, refit) leave the
  files untouched.

**Open questions for Jens:**
1. Description plus cached products (proposed), or the full memory image as first planned?
2. Render origin fixed at bake time (proposed: render servers use it; precision drops only when
   the camera is far from the baked origin, as in today's persistent session), or every shape
   baked in object space as an instance (origin-free, ~1-5% traversal cost)?
3. Patch HIPRT (we build it from source) with a load-from-memory call, or write each blob to a
   temporary file and use `hiprtLoadGeometry` as is?
4. Content hash: `HashBytes` is 64-bit and not built for on-disk addressing (a collision is a
   silent wrong render). Use a 128-bit hash (XXH3-128, BSD-2, header-only) for chunk names?
5. Who names chunks: the plan says the bake worker computes the hashes. Products depend on
   pbrt's inputs (render-from-object, dicing camera, build hash) that only pbrt sees, so
   proposed: pbrt names product chunks, the bake worker names manifests and description chunks.

**Decided (Jens, 2026-12-08): the proposals on all five.** Description plus cached build
products; render origin fixed at bake time; HIPRT patched with a load-from-memory call;
chunk names are 128-bit XXH3 hashes; pbrt names product chunks, the bake worker names
manifests and description chunks. P10.0 (measure) starts.

**P10.0 results (2026-12-08, pbrt patch 125: build-stage log markers only).** World builds
replayed from the delegate's own API streams (`tests/perf/capture_scenes.sh`, then
`tests/perf/build_split.py`: `punkray --replay --log-level verbose`, 1 spp, median of 3,
one process at a time). Scenes: the shaderballs, rock (displaced), hair, pyro and splats
examples, 5000 and 50000 cubes (one prim each), and one 8M-triangle mesh (`bigmesh`). Seconds;
describe comes before the build, "build" is the commit's full-build lap; "rest" is film,
camera, media, textures, lights, materials and, on the GPU, the light sampler and memory setup.
HIPRT includes about 0.17 s of fixed setup (context, kernels) that a cache can't remove and a
render server pays once.

| scene | mode | describe | build | dicing | CPU BVHs | HIPRT | shapes + primitives | rest |
|---|---|---|---|---|---|---|---|---|
| shaderballs | cpu | 0.03 | 0.14 | - | 0.09 | - | 0.03 | 0.02 |
| shaderballs | cpu-wf | 0.03 | 0.14 | - | 0.09 | - | 0.03 | 0.02 |
| shaderballs | gpu | 0.04 | 1.48 | - | 0.11 | 1.00 | 0.10 | 0.26 |
| rock | cpu | - | 2.93 | 2.39 | 0.47 | - | 0.02 | 0.06 |
| rock | cpu-wf | - | 2.93 | 2.40 | 0.46 | - | 0.02 | 0.05 |
| rock | gpu | 0.01 | 2.99 | 2.09 | 0.41 | 0.29 | 0.02 | 0.18 |
| hair | cpu | 0.01 | 0.20 | - | 0.10 | - | 0.10 | 0.01 |
| hair | cpu-wf | 0.01 | 0.23 | - | 0.10 | - | 0.10 | 0.02 |
| hair | gpu | 0.02 | 0.51 | - | 0.03 | 0.19 | 0.02 | 0.27 |
| pyro | cpu | - | 0.03 | - | - | - | - | 0.03 |
| pyro | cpu-wf | - | 0.03 | - | - | - | - | 0.03 |
| pyro | gpu | 0.01 | 0.32 | - | - | 0.17 | - | 0.15 |
| splats | cpu | - | 0.01 | - | 0.01 | - | - | - |
| splats | cpu-wf | - | 0.01 | - | 0.01 | - | - | - |
| splats | gpu | 0.01 | 0.37 | - | 0.01 | 0.20 | - | 0.16 |
| cubes | cpu | 0.03 | 0.08 | - | 0.04 | - | 0.02 | 0.02 |
| cubes | cpu-wf | 0.02 | 0.08 | - | 0.04 | - | 0.02 | 0.02 |
| cubes | gpu | 0.03 | 0.34 | - | 0.05 | 0.21 | 0.01 | 0.08 |
| cubes50k | cpu | 0.31 | 0.90 | - | 0.42 | - | 0.25 | 0.23 |
| cubes50k | cpu-wf | 0.31 | 0.93 | - | 0.43 | - | 0.27 | 0.23 |
| cubes50k | gpu | 0.35 | 1.27 | - | 0.44 | 0.40 | 0.15 | 0.28 |
| bigmesh | cpu | 0.05 | 0.68 | - | 0.38 | - | 0.30 | 0.01 |
| bigmesh | cpu-wf | 0.05 | 0.67 | - | 0.35 | - | 0.30 | 0.02 |
| bigmesh | gpu | 0.06 | 2.89 | - | 0.38 | 2.13 | 0.31 | 0.07 |

What this says for P10:
- **GPU: HIPRT builds are the largest cost**: 2.1 s of 2.9 on the 8M-triangle mesh, 1.0 s of
  1.5 on the shaderballs. Cached HIPRT blobs (P10.3) pay off most.
- **Displacement dicing is the largest CPU cost**: 2.1-2.4 s of 2.9 on the rock (5.75M
  triangles after dicing). Cached diced meshes (P10.2) pay off most on the CPU, and on the GPU
  too, which dices on the CPU.
- **CPU BVHs: about 0.4 s** at 5-8M triangles or 50000 prims; worth caching but second.
- **The description's own cost grows with the prim count**: at 50000 prims describe 0.31 s
  plus shapes and primitives 0.25 s, about 11 µs per prim, which replaying the manifest still
  pays. Fine against the "< 1-2 s" target up to roughly 100000 prims; a million-prim shot
  needs bulk instance tables in the manifest (prototypes plus transform arrays, as the plan
  says) rather than one object per prim.
- Not measured here: textures (no texture-heavy scene yet; P2's tiled `.tx` is what caches
  them) and Typhoon's fixtures (husk can't render their render product; the rock covers
  displacement).
- Order stays P10.1 (description), P10.2 (diced meshes, CPU BVHs), P10.3 (HIPRT blobs),
  P10.4 (lights, albedo tables: small here, the dome 0.01-0.04 s).

**P10.1 results (2026-12-08, pbrt patch 126: snapshots, description only).**
`Scene::Snapshot(path)` writes the description as an API stream (stream version 3: a manifest
record with the format version and build id, then the hello with the render origin fixed, every
object in dependency order, settings, options, the active camera, a Commit and a Render);
buffers of 4 KB and more are chunk files `chunks/<XXH3-128>.buf`, written once and shared.
`MapSnapshot(path, scene)` builds it into a scene, mapping chunks read-only without copying;
another build's manifest or a damaged chunk is refused with "rebake". `punkray --replay
<capture> --snapshot <file>` writes one; `--replay <snapshot>` renders one. Build id: the pbrt
commit plus a hash of uncommitted changes outside tests.

Checks: `PunkRayAPI.Snapshot` (converter scenes A and B, volpath and wavefront; 33/33 CPU, 33/33
GPU): mapped renders bit-identical to the live scene, chunks mapped from the files, a second
snapshot writes no chunk, foreign build and short chunk refused. The eight P10.0 scenes: every
snapshot renders pixel-identical to its capture (CPU, 1 spp).

Sizes: shaderballs capture 82 MB -> manifest 64 KB (6.3 MB of chunks; the capture carried every
edit), 8M-triangle mesh 144 MB -> 3 KB + 144 MB of chunks, splats 3.0 MB -> 8 KB, rock 116 KB ->
8 KB. 5000 and 50000 cubes stay 4.6 and 46 MB: every cube's buffers are under 4 KB, inline
(per-prim objects again: bulk instance tables would fix it).

Times, capture vs snapshot (describe / build / world ready since process start, seconds,
median of 3; `gpu_work/p10_0/split_capture2.md`, `gpu_work/p10_1/split_snap.md`):

| scene | mode | capture | snapshot |
|---|---|---|---|
| shaderballs | cpu | 0.030 / 0.13 / 0.16 | 0.015 / 0.14 / 0.16 |
| shaderballs | gpu | 0.038 / 1.47 / 1.51 | 0.022 / 1.47 / 1.49 |
| rock | cpu | 0.001 / 2.96 / 2.96 | 0.001 / 2.97 / 2.97 |
| rock | gpu | 0.008 / 3.02 / 3.03 | 0.008 / 3.03 / 3.04 |
| hair | cpu | 0.011 / 0.21 / 0.22 | 0.010 / 0.20 / 0.21 |
| cubes50k | cpu | 0.313 / 0.90 / 1.22 | 0.307 / 0.92 / 1.23 |
| cubes50k | gpu | 0.349 / 1.29 / 1.64 | 0.355 / 1.29 / 1.64 |
| bigmesh | cpu | 0.055 / 0.67 / 0.73 | 0.022 / 0.67 / 0.69 |
| bigmesh | gpu | 0.059 / 2.87 / 2.93 | 0.029 / 2.88 / 2.90 |

(cpu-wf matches cpu within 0.03 s; pyro, splats and 5000 cubes are under 0.4 s either way.) As
expected for the description alone, a mapped scene builds as fast as the live one: the build
steps (dicing, BVHs, HIPRT) are all still done. Describe halves where buffers are large (mapped
chunks, fewer edits in the stream). Reading the stream costs nothing measurable. The gains come
with P10.2 and P10.3.

### P10.2 design (2026-12-08): diced meshes and CPU BVHs as cached products

For Jens to agree before code. P10.0 says what to cache first: dicing (rock 2.4 s of 2.97 on
the CPU, 2.1 s on the GPU, which dices on the CPU too) and CPU BVHs (0.38-0.46 s at 5-8M
triangles).

**Products.** Two kinds, written to the chunk directory next to the description's chunks, each
named by the XXH3-128 of exactly its inputs (not of its bytes):

- **Diced mesh** (`<key>.dmesh`): a displaced mesh as `Shape::Create` holds it right after
  dicing and displacement, in object space: triangle indices, P, N, uv, face indices, primvars
  (names, widths, values), and the displaced deformation poses with their times. Object space,
  so a moved shape keeps its product. Only displaced meshes: everything else is converted in
  about 20 ns per triangle (bigmesh: 0.15 s for 8M).
- **BVH** (`<key>.bvh`): a `BVHAggregate`'s `LinearBVHNode` array and its primitive order as
  32-bit indices into the primitive list `Shape::Create` makes (one per triangle, in triangle
  order; deterministic). Loading reorders the list and adopts the nodes. For the four places
  that build one: per-shape BVHs (P1.5), animated shapes, instance prototypes, and remakes.
  Only for lists of at least 64k primitives (proposed): the 50000 cubes spend 0.42 s in 50000
  tiny BVHs, about 8 µs each, less than opening a file each; bulk instance tables are their
  fix.

**Keys** (what makes a product valid), hashed with XXH3-128:

- the renderer build id and the product kind;
- the shape's type and parameter bytes, as describe already writes them (so the dicing camera,
  `punkraydiceview`, `punkraydicepixel`, rate and budget, is in it), with each buffer named by
  its content hash instead of its handle;
- for a diced mesh, the displacement texture's description, followed through the textures it
  names, and each image file's content hash (cached per process by path, size and mtime: a
  4K EXR hashes in about 10-20 ms);
- for a BVH, also the render-from-object transform's bits (render-space shapes), the build
  parameters (max primitives per node, split method) and the keys of the shapes inside.

Buffer content hashes are computed once per buffer (kept with it, as describe's 64-bit hash is
now); a buffer mapped from a chunk takes its file name as its hash, no rehashing.

**Plumbing.** The scene API computes each shape's product key while describing it and passes it
to pbrt as a parameter (`"string punkrayproductkey"`), as every other Punk Ray setting reaches
`Create*`; text scenes have none and build as today. A product cache (directory, read or
read-write) is a scene setting:

- **bake:** read-write. A build that misses computes as today and writes the product
  (temporary name, rename, as chunks). Then `Snapshot`.
- **map:** read. A hit adopts the mapped arrays: `TriangleMesh` already holds const pointers,
  and the BVH takes the mapped node array. A miss builds as today (a changed shape, another
  dicing camera).
- **GPU worlds** copy hits into GPU memory (managed or the L2 arena): mapped file pages aren't
  device memory. That copy is memcpy speed; the dicing and the BVH build are still saved.
  (P10.3 tries `hipHostRegister` on the mappings.)

**Edits on mapped products** (copy-on-write): P1.6's refit writes vertices and BVH nodes in
place. A mesh or BVH adopted from a product is marked; the first in-place write copies it into
the world's memory. Mappings are `PROT_READ`, so a missed case crashes in the tests instead of
changing a cache file.

**Checks:**
- mapped with products renders bit-identically to the live build (CPU volpath, wavefront,
  GPU), on the rock, bigmesh, shaderballs and the unit-test scenes; a deformed and a moved
  mapped shape too (refit after copy);
- a changed input misses: another dicing camera, an edited displacement image (same name), a
  moved render-space shape (BVH only);
- world ready, built vs mapped (`build_split.py`). Expected from P10.0: rock 2.97 -> about
  0.2 s on the CPU, 3.04 -> about 0.6 s on the GPU (HIPRT stays until P10.3); bigmesh 0.69 ->
  about 0.35 s CPU; 50000 cubes unchanged.

**Decided (Jens, 2026-12-08):** all four proposals: write-through, image content hashes, 64k-primitive
BVH threshold, copy-on-write.

**Open questions for Jens (answered above):**
1. Products written during the bake's build (write-through, proposed), or extracted from the
   built world at `Snapshot` time (keeps builds free of I/O, but needs a map from objects to
   built meshes and BVHs that the world doesn't keep)?
2. Image files in keys by content hash (proposed; exact) or by path, size and mtime (no hashing,
   but a file rewritten in the same second with the same size isn't noticed)?
3. The 64k-primitive threshold for BVH products?
4. Copy-on-write before an in-place edit (proposed), or a mapped shape that is edited is simply
   built again (simpler, slower first edit)?

**P10.2 results (2026-12-08, pbrt patch 127).** Built as designed, with these changes found
while building it:

- **Diced-mesh keys include the render-from-object transform** (and the render origin): dicing
  measures edges in render space, so the design's "a moved shape keeps its product" was wrong;
  a moved displaced shape misses (the test checks it).
- **BVH keys are the primitives' bounds, in order, plus the build parameters**, not the shapes'
  descriptions: a BVH build depends on nothing else, so the key is exact by construction, needs
  no plumbing and serves every BVH build (per-shape, animated, prototypes, remakes, text
  scenes). Costs one XXH3 pass over the bounds (~15 ms at 5.75M primitives).
- **Products are read into the build's memory, not mapped**, straight into their final
  allocations (no second copy). In-place edits then need no copy-on-write: a P1.6 refit of a
  loaded BVH works as on a built one (tested). Mapping stays possible later if reads show up.
- **Keys also hold the compiler, its version, the build type and the GPU backend**
  (`PunkRayProductFlavor`): the HIP binary (ROCm clang) dices the rock to different floats than
  the CPU binary (gcc), so a CPU-baked rock rendered differently on the GPU (2842 pixels,
  repeatable). Each binary now bakes and reads its own products in the same directory. Not
  covered: two `-march=native` builds of one commit on different CPUs share keys.
- Files: sections + XXH3-64 checksum; a damaged or truncated file is a miss (tested). Image
  files in keys by content (XXH3-128), cached per process by path, size and mtime (ns).
- Where: `punkray --snapshot` bakes (read-write, the snapshot's chunk directory);
  `--replay` of a snapshot reads; `Scene::SetProductCache(dir, write)` in process. The
  delegate and the remote API don't set it yet.

World ready, median of 3 at 1 spp, captures (no products) vs snapshots with products, same
binaries; all renders bit-identical to the captures (CPU volpath, CPU wavefront, GPU):

| scene | CPU | CPU wavefront | GPU |
|---|---|---|---|
| rock (5.75M triangles diced, animated) | 2.95 -> 0.47 s | 2.90 -> 0.47 s | 2.97 -> 0.79 s |
| bigmesh (8M triangles) | 0.68 -> 0.47 s | 0.72 -> 0.49 s | 2.89 -> 2.65 s (HIPRT 2.12) |
| shaderballs | 0.16 -> 0.13 s | 0.16 -> 0.13 s | 1.48 -> 1.43 s (HIPRT 1.00) |
| 50000 cubes (no BVH over 64k) | 1.26 -> 1.22 s | 1.24 -> 1.23 s | 1.62 -> 1.60 s |

Short of the design's estimates (rock 0.2 / 0.6 s, bigmesh 0.35 s). What's left on the rock
(CPU): Shape::Create from the product ~0.15 s (reading ~200 MB, render-space conversion), the
animated-shape primitive loop 0.12 s (serial; the static path was made parallel in SCENEAPI
step 22, this one wasn't), the BVH read ~0.15 s (pbrt builds animated and prototype BVHs with one
primitive per leaf: ~390 MB of nodes). The GPU is HIPRT now (P10.3). Disk: 4 scenes, both
binaries: BVHs 1.9 GB, diced meshes 335 MB, description chunks 144 MB. Data
`gpu_work/p10_2`. Tests: `PunkRayAPI.Products` (bake/read bit-identical, refit after load,
image touched = hit, changed fbm / image bytes / position = miss, damaged = miss), CPU and GPU
34/34, ASan.

**P10.3 results (2026-12-08, pbrt patch 129).** HIPRT geometries are cached as `.hiprt`
products next to the `.dmesh`/`.bvh` files, with these changes found while building it:

- **HIPRT patch** (`patches/hiprt/0001-*.patch`, applied by `scripts/build.sh`): HIPRT 3.2
  can only save geometries to files, so the patch adds `hiprtGetGeometrySaveSize`,
  `hiprtSaveGeometryToMemory` and `hiprtLoadGeometryFromMemory`. A load checks the size, the
  node offsets and the RTIP, uploads the buffer, then the relocated header. It also fixes an
  upstream bug: `hiprtCompactGeometry` left the old `m_size` in the header, so saving a
  compacted geometry read past its buffer.
- **Keys** hash the build id, `PunkRayProductFlavor`, the HIPRT version and hash version, the
  GPU architecture (`gcnArchName`), the geometry type, build flags and primitive count, then
  the refittable flag, then the input vertices or AABBs. Refittable geometries are cached too
  (uncompacted); a P1.6 refit always runs on the live geometry. Geometries under 16384
  primitives are built, not cached.
- **Compaction is on by default** for geometries that aren't refittable
  (`PUNKRAY_HIPRT_COMPACT=0` turns it off): blobs shrink 39-43% (bigmesh 1792 -> 1092 MB,
  shaderballs 652 -> 383 MB, rock 116 -> 66 MB), and so does GPU memory for live renders.
  Live renders are unchanged.
- **The product directory is stored absolute**: HIPRT builds run inside its kernel cache
  directory (`InHiprtCacheDir` changes the working directory), so a relative chunk directory
  wrote nowhere.
- **The triangle/custom partition before the build is parallel** (0.32 s serial at 8M
  triangles), and product reads skip the zero fill.
- **`hipHostRegister` not tried**: products are read into memory, not mapped (P10.2), so there
  is no file mapping to register. The blob goes to the GPU with one `hipMemcpy`.

GPU, median of 3 at 1 spp, captures (no products) vs snapshots with products, same binary;
all renders bit-identical to the captures:

| scene | HIPRT stage | world ready |
|---|---|---|
| bigmesh (8M triangles) | 1.96 -> 0.56 s | 2.78 -> 1.08 s |
| shaderballs | 0.90 -> 0.32 s | 1.40 -> 0.76 s |
| rock (5.75M triangles diced, animated) | 0.28 -> 0.20 s | 3.11 -> 0.71 s |
| 50000 cubes | 0.40 -> 0.20 s | 1.65 -> 1.47 s |

What's left in the HIPRT stage: creating the HIPRT context (~0.16 s, every world) and reading
the blobs (bigmesh 1.1 GB). The 50000 cubes spend their time outside HIPRT (per-instance
setup). Disk: 4 scenes, 1.6 GB of `.hiprt`. Data `gpu_work/p10_3`. Tests:
`PunkRayAPI.Products` checks HIPRT hits, misses and writes (bake writes, read hits only,
moved shape misses, damaged `.hiprt` = miss), CPU and GPU 35/35; section 4 80/80 + 80/80
(`gpu_work/run_p129`).

**P10.4 results (2026-12-09, pbrt patch 130).** Albedo tables need nothing: they are generated
at compile time (`punkrayalbedo_tables.cpp`), nothing is computed at run time. Lights: only the
image dome does real work. On the shaderballs (2048² EXR, 48 MB) the dome job took ~0.13 s on
the CPU: the EXR decode 0.06-0.09 s, the NaN/infinity scans up to 0.03 s, channel select
0.01 s, the two sampling distributions ~0.025 s. It runs beside the shape build, so with
P10.2's products it became the critical path.

- **`.dome` products**: the image as the light keeps it (RGB, working space, Half or Float;
  8-bit images aren't cached), keyed by the file's content, the `colorspace` parameter and the
  working space. A hit skips the decode, the scans, the conversion and the select. Not used
  with `illuminance` (that reads the file's own channels). Portal domes use it too.
- **The distributions are not cached**: they are already parallel (SCENEAPI step 24), ~0.02 s
  for both; caching them means serializing nested `PiecewiseConstant1D`s for ~0.01 s on the
  critical path.
- **`FileContentHash` reads in 1 MB blocks** (streaming XXH3-128, the same digest, so diced-mesh
  keys are unchanged): it read the whole file per character into one buffer, ~0.06 s for the
  48 MB dome beside the parallel shape build.
- **The loaded image is made with the light's allocator**: pstd::vector's move-assign
  between allocators copies element by element, which on the GPU put the dome in host memory
  (illegal access in the material kernels; caught by the GPU suite).
- The delegate and the remote API still don't set a product directory (as in P10.2): this
  pays off for snapshots and in-process `Scene::SetProductCache` only.

Shaderballs, median of 3 at 1 spp, captures vs snapshots with all products, same binaries;
renders bit-identical to the captures in all three modes:

| | CPU | CPU wavefront | GPU |
|---|---|---|---|
| world ready | 0.182 -> 0.091 s | 0.201 -> 0.096 s | 1.442 -> 0.743 s |
| dome wait after the shapes | 0.016 -> 0.005 s | 0.031 -> 0.002 s | hidden by HIPRT |

(P10.2 products alone: CPU 0.130 s, the dome then the critical path; GPU 0.759 s with P10.3.)
One `.dome` per binary flavor, 50 MB each (Float RGB, 2048²). Data `gpu_work/p10_4`.

Tests: `PunkRayAPI.Products` checks dome hits, misses and writes (bake, read, touched = hit,
changed bytes = miss, damaged `.dome` = miss), CPU and GPU 35/35; section 4 80/80 + 80/80
(`gpu_work/run_p130`).

**P10.5 results (2026-12-09, pbrt patch 131: a test and a measurement, no renderer change).**

- **Edits leave the files untouched** (`PunkRayAPI.SnapshotEdits`, CPU volpath and wavefront,
  GPU): the product scene is baked (snapshot plus diced mesh, BVHs, dome, HIPRT on the GPU),
  mapped into a new scene through `MakeTraceScene` (which names the handles the map made), and
  given the same edits as a live scene: the sheet moved (P1.5b: moved as an instance),
  deformed (remade) and deformed again (P1.6 refit in place). Each image equals the live
  scene's to the bit, each edit changes the image, and every file the bake wrote keeps its
  bytes (new products for the edited states may be added). Chunks are mapped `PROT_READ`, so
  an in-place write would crash rather than pass; products are read into memory, so refits
  write to copies by construction.
- **Two servers share the chunk pages** (`tests/perf/share_pages.py`: two CPU `punkray
  --replay` of one snapshot, `/proc/<pid>/smaps` while both render; after `sync`, as freshly
  written pages count as dirty):

| scene | RSS per process | chunk pages resident | shared | private |
|---|---|---|---|---|
| bigmesh | 1410 MB | 137 MB | 137 MB | 1260 MB |
| shaderballs | 781 MB | 79 MB | 79 MB | 688 MB |
| rock | 1192 MB | 0 | 0 | 1178 MB |

  All mapped chunk pages are shared, but they are ~10% of a process: the rest is private by
  design. pbrt copies meshes into render space, and products (BVHs, diced meshes, the dome)
  are read into memory (the P10.2 decision, so refits and edits need no copy-on-write). The
  rock maps nothing while rendering: its one large input is the diced-mesh product. Sharing
  more needs mapped products (BVH nodes, diced meshes) with copy-on-write before refits; a
  decision for Jens. GPU: not measured (one HIP job at a time; device memory isn't shared
  between processes anyway).

**P10.6 results (2026-12-09, pbrt patch 132: the delegate's product cache; Jens chose this
over mapped products, which wait for a real multi-server setup).**

- **The delegate turns products on**: `punkray --serve --api --product-cache <dir>
  [--product-cache-max-gb <n>]` (also `--replay`). The delegate passes
  `PUNKRAY_PRODUCT_CACHE` (default `$XDG_CACHE_HOME` or `~/.cache`, then `punkray/products`;
  `0` off) and `PUNKRAY_PRODUCT_CACHE_GB` (default 20). One directory for every session,
  husk and both builds (CPU and HIP products have different keys). Snapshot bakes and replays
  keep their own chunk directories (`--product-cache` with `--snapshot` is refused).
- **Size cap, least recently used first**: a hit touches its file (`futimens`); the directory
  is trimmed when the cache is set and after each commit that wrote products, down to 90% of
  the cap. Only product files go (`.dmesh .bvh .hiprt .dome`), plus writers' temporary files
  over an hour old; other processes may share the directory (a file removed while read is read
  to the end; one removed before is a miss). Test `PunkRayAPI.ProductCacheTrim`.
- **The delegate and pbrt must match**: a delegate passing the new flag to an older
  `punkray-hip` fails the render ("argument unknown"). They ship and install together;
  `build.sh` doesn't rebuild `build/pbrt-hip` (found here: it was stale).

Through husk (Houdini start included), first render then second, images identical:

| scene | CPU | GPU (first pixel) |
|---|---|---|
| rock | 2.18 -> 1.51 s wall | 0.7 -> 0.4 s |
| shaderballs | | 1.0 -> 0.8 s |

Suites (CPU, GPU) 37/37; section 4 (`run_p131`) 80/80 both legs. Typhoon unchanged with an
empty and a warm cache (34/8/0, 326/328, 2/2/1; 0 failed renders); the suite leaves 167 MB
of products (4 BVHs, 1 diced mesh, 1 dome) and takes 278 s either way (Houdini start dominates).

## P11. Light-group AOVs

Goal: one AOV per light or light group, so the Punk-Manager comp can change a light's intensity
or exposure without re-rendering (ARCHITECTURE.md 3.6). Light colour is previewed the same way.

- **Built on patch 74's light-path AOVs:** add the emitting light's group to each contribution.
  - The group comes from a light's `pbrt:lightGroup` (string; default: the light's own name
    when the host asks for one AOV per light).
  - Next-event estimation knows the light; a BSDF-sampled hit on an emitter knows it too.
  - The infinite light and emissive meshes count as lights.
- Each group's AOVs sum to the beauty within float rounding (checked). This follows
  CLOSUREPLAN 2c's accounting identity (one bucket per contribution after MIS and clamping,
  clamp once then split, same film path, `residual` AOV), because Punk-Manager's viewer shows
  the image *reconstructed* from these AOVs (ARCHITECTURE.md 3.9).
- Light group × category combinations (e.g. "key light, diffuse") on request, from the
  same per-contribution accounting.
- **Spectral:** a group's RGB is the sensor's response to that group's transported spectrum, so
  scaling a group's RGB is exact for intensity. A colour tint is an RGB approximation; the host
  re-renders on release for the exact result. Document this in the README.
- Works with OIDN: denoise per group, using the shared guides (albedo, normal).
- Memory: about 12–16 bytes per pixel per group (RGB float plus weight). Warn above a budget.
- **Check:** sum of groups equals the beauty (max abs difference against a float-rounding
  bound), CPU volpath, wavefront CPU and GPU; scaling one group's RGB matches re-rendering with
  that light's intensity scaled, within noise.

## P12. Deferred procedurals (with Punk Post)

Goal: Punk Post procedurals expand inside Punk Ray only where rays reach them, instead of being
fully expanded by HdGp before the renderer sees them (ARCHITECTURE.md 3.7).

- **A custom Hydra prim type** that HdPunkRay recognises: a procedural with bounds, its graph
  asset and its input bindings. Other delegates ignore it and get the HdGp expansion instead,
  as they do today.
- **In pbrt:** a primitive with the procedural's bounds. On the first ray to hit them, it calls
  Punk Post's USD-free core (linked into Punk Ray, C++17, no USD) to build the geometry for that
  region (chunked as Punk Post already splits its output), then builds a BVH for it. Expanded
  chunks can be freed under memory pressure and rebuilt later.
- **Deterministic:** same seeds and ids as Punk Post's HdGp path, so deferred and expanded
  renders match.
- **Camera-driven LOD** from the render camera.
- **GPU:** deferred expansion on the GPU is a later design. At first the CPU expands on demand
  and GPU renders use the baked chunks (P10).
- **Check:** the deferred foam/fur render equals the HdGp-expanded render (CPU, same seeds), with
  lower peak memory and less build time when much of the procedural is off screen or hidden.

**P12.0 design (2026-12-11, proposed: Jens to confirm).**

What is there today:
- Punk Post's graph runtime (`punkgraph`, `graph/pgCore.h`) and its nodes are USD-free
  (C++17 and the standard library). Only `pgUsd.cpp` (reading graph assets) and
  `pgProcedural.cpp` (the HdGp plugin) use USD.
- A graph cooks all at once. `Graph::Cook(inputs, devMode, threads, time)` returns whole
  outputs; Mesh and Curves outputs come in parts (foam: `chunkSize` bubbles per part; fur:
  parts from the scatter), and the HdGp plugin turns each part into a child prim
  `<output>_NNNN`.
- Houdini 22's USD (26.05) has `HdGpGenerativeProceduralFilteringSceneIndex`. It can retype
  chosen procedural types so HdGp's resolving scene index leaves them alone.

The design, in four parts:

1. **Hydra: let PunkGraph through to Punk Ray only.**
   - HdPunkRay adds a scene index plugin, registered for HdPunkRay alone, that runs before HdGp's
     resolving scene index.
   - It is a filtering scene index with `PunkGraph` listed as the type to skip and
     `punkRayProcedural` as the skipped prim type. HdGp then leaves those prims alone, and every
     other delegate still gets the HdGp expansion.
   - `pbrt:procedurals` = `deferred` (default) | `expanded` switches the plugin off, so HdGp
     expands as today. That gives the reference for every check.
   - The delegate takes `punkRayProcedural` as an Sprim and reads it as the HdGp plugin does:
     - the graph asset;
     - the left-rail inputs (scalar knobs, plus the Points, Mesh and Curves prims bound by
       relationship);
     - the time;
     - the output materials.
   - The reading code moves from `pgProcedural.cpp` into a small shared `pgHydra` library, so
     both paths bind inputs the same way.

2. **Scene API: a procedural object.**
   - `Scene::SetProcedural(id, graphText, inputs, time, outputs → materials, transform)`.
   - The graph travels as text: `pgUsd` turns the asset into the runtime's own description on
     the delegate side, so the server needs no USD. Input geometry travels as buffers, the way
     meshes do now (P1.5).
   - Edits replace the object. A changed knob drops its cooked chunks; a changed transform only
     moves it (P1.5b).

3. **Punk Post: plan, then cook one chunk.** This is the core change, and it lives in Punk Post.
   - A graph gets a cheap **plan** pass: how many chunks, and a conservative bound for each,
     without making geometry. Examples:
     - foam: the bounds of each group of `chunkSize` points, grown by its largest radius;
     - fur: the bounds of the skin faces in each root group, grown by the longest guide times
       the length knobs;
     - ocean: each tile's box, grown by the spectrum's largest height and choppy offset.
   - Then **cook chunk k** makes exactly part k of the full cook. Seeds and ids come from the
     prim path and the element index, as now, so it is the same geometry, byte for byte.
   - Each node declares whether it can plan. A graph with a node that can't falls back to one
     chunk with the bounds of a full cook, done once at world build: correct, just not deferred.
   - Shared upstream work (fur's guide weights, the ocean FFT) is cooked once at the first chunk
     request and cached by the runtime's per-node hash, as today.

4. **pbrt: one lazy leaf per chunk.**
   - Each chunk is a leaf in the top level with the plan's bounds: a user geometry in Embree, a
     primitive in the BVH.
   - On the first ray inside its bounds:
     - the leaf cooks its chunk through the linked `punkgraph`;
     - it makes pbrt shapes from the result (meshes as `TriangleMesh`, curves as `Curve`);
     - it builds the chunk's own aggregate, then traces into it.
   - The top level is never rebuilt during a render, because Embree's scene can't be committed
     while rays run.
   - **Threads:** one `std::call_once`-style gate per chunk. Other threads that reach it wait
     for the cook. A cook runs on the TBB/pbrt pool (nested parallelism), so the waiting
     threads help.
   - **Ids:** a chunk's shapes get the `punkrayprimid` and AOV object names of the HdGp child
     prims (`<procedural>/<output>_NNNN`). Object id, cryptomatte and light linking then match
     the expanded path.
   - **Memory:** `pbrt:procedurals:memoryGB` (default 0 = no limit).
     - Over the limit, the chunks hit longest ago are freed. A freed chunk cooks again
       identically when hit, so the image doesn't change.
     - A chunk is freed only after the render's current pass, through a reference count per
       chunk, never under a running ray.
   - **GPU (HIPRT) and wavefront GPU:** there is no on-demand callback, so every chunk is
     cooked at world build, in parallel, inside pbrt. That is still faster than today because
     it skips HdGp and Hydra, and still the same picture. On-demand cooking on the GPU stays a
     later design, as already planned.
   - **CPU wavefront:** uses the CPU aggregate, so it is lazy like the tile integrator.
   - **Camera LOD:** the plan and the cook get the render camera (position, field of view,
     resolution) as an optional input `camera`. The P1.6 dicing camera is used when set, so
     tumbling with a frozen dicing camera keeps the geometry.
   - **Snapshot and product cache (P10):** cooked chunks become products keyed by graph hash,
     inputs, time, chunk and camera when the graph uses it. A second render cooks nothing.

What v1 leaves out (proposed):
- **Emissive procedural output.** The light sampler needs emitters before the render starts.
  A procedural whose output material emits is cooked eagerly at world build, like on the GPU,
  and a log line says so.
- **Motion blur from cooks at several times.** v1 cooks at `primvars:time` only, as the HdGp
  plugin does now; transform blur works through the object's transform.
- **Deferred volumes** (Punk Post has none yet).

How to check it:
- the deferred image equals the `expanded` image on the CPU, bit for bit at the same seeds, for
  the foam, fur and ocean examples (tile and wavefront), and within noise on the GPU;
- with a camera that sees only part of the procedural (a fur close-up, an ocean to the
  horizon): peak memory, time to first pixel, total time, and chunks cooked against chunks
  planned;
- the memory limit: a render with a limit below the full size gives the same image as no
  limit, and peak RSS stays near the limit;
- live edits: changing a knob, moving the procedural, and changing a bound input mesh;
- Typhoon suites unchanged (they have no PunkGraph prims, so nothing should change).

Estimate: about 2.5 weeks.

| part | days |
|---|---|
| Punk Post plan and chunk cooks for foam, fur and ocean nodes, with tests | 4–5 |
| delegate filtering plugin, Sprim and the shared reader | 2–3 |
| scene API object and serialisation | 2 |
| pbrt lazy leaves, gate, ids, memory limit | 3–4 |
| products, checks and measurements | 2 |

Questions for Jens:
1. **Punk Post isn't a git repository** (`~/dev/punk-post` has no `.git`). P12 changes it a lot.
   Can I run `git init` and commit its current state first, local only?
2. Is v1 without deferred emitters (emissive procedurals cooked eagerly) acceptable?
3. Does the plan/chunk API belong in Punk Post's runtime as proposed? The alternative is pbrt
   calling a per-procedural entry point, as the standalone `PunkFoam` has, which is simpler but
   is foam-only and not graphs.

**Decisions (Jens, 2026-12-11):** go. Punk Post is a local git repository now (not pushed).
The plan and chunk API is in Punk Post's runtime. For now Punk Post expands no emissive
geometry; deferred emitters are the next step once deferred procedurals run.

**Progress.**
- **P12.1 Punk Post (done, local commits in `~/dev/punk-post`):**
  - `Evaluator::Plan` and `Evaluator::CookChunk`. Fur, foam and ocean nodes plan: each source
    node gives an anchor and a reach per element, and chain nodes (clump, frizz, cut, width,
    foam walls) grow the reach and name the elements they need.
  - Graphs as text (`GraphToText`/`GraphFromText`, USD-free), which is what pbrt reads.
  - `pgChunkTest` checks, for fur, foam films and walls and ocean, that chunk geometry equals
    the full cook byte for byte, that each element is in exactly one chunk and that every chunk
    lies inside its box. Concurrent chunk cooks are clean under TSAN.
    `pgChunkTest <graph> <output>` runs the curve checks on any graph file.
- **P12.2 pbrt (done, patch 145):**
  - A `punkgraph` shape (`graph`/`graphfile`, `output`, `mode` deferred|expanded, toolbox
    inputs in dev mode, `input:<name>...` geometry). Deferred gives one lazy primitive per
    chunk, cooked by the first ray inside its box. The chunk then builds the scene's
    accelerator (Embree or BVH). Expanded cooks the whole output at world build.
  - Outputs that can't be planned (a skin mesh with no source node) are expanded at world build.
  - Meshes made while rendering get room in the mesh list that was promised at world build,
    so the list never moves under running rays.
  - Builds without `PBRT_PUNKPOST_PATH` (the GPU build) get stubs. The GPU doesn't take
    `punkgraph` yet.
- **Measured (16 spp, 480x360, CPU):**

  | scene | chunks cooked/planned | deferred | expanded | image |
  |---|---|---|---|---|
  | fur, 48k hairs | 12/12 | 0.83 s, 741 MB | 0.79 s, 748 MB | 14 pixels differ (see below) |
  | fur close-up, 1.2M hairs | 352/352 | 11.5 s, 17.2 GB | 13.0 s, 19.8 GB | 135 pixels differ |
  | foam, 2751 bubbles | 28/28 | 2.28 s | 1.51 s | identical (Embree) |
  | ocean 500x500, horizon | 11/16 | 0.26 s, 148 MB | 0.24 s, 218 MB | identical |

  - In these small scenes the deferred path has nothing to win on time. Most chunks are hit:
    secondary rays from the close-up still reach every fur chunk. Foam pays per chunk (8–17 ms
    per chunk cook, mesh and accelerator build) while the full cook runs once in parallel.
  - Fur images differ in 14 of 172,800 pixels (MSE 5e-8), and the same 14 pixels differ with
    one chunk, with hair only and with Embree. The chunk hairs equal the full cook's, byte for
    byte, and no chunk's shapes leave its box. The cause is open: something in pbrt's nested
    aggregate (the chunk primitive inside the top level) against a flat one.
- **P12.3 delegate (done):**
  - Punk Post builds against Houdini's USD (`-DHFS`). Its Hydra binding moved into `pgHydra`,
    shared by the HdGp plugin and HdPunkRay.
  - HdPunkRay's procedural scene index (`procedural.cpp`) gives each output of a PunkGraph
    procedural its own Rprim, `<procedural>/<output>`. That keeps the output's material.
    Design deviations:
    - an Rprim per output, instead of an Sprim, so materials, ids and linking work as for other
      geometry;
    - a per-procedural primvar `pbrt:procedural` (plus the env `PUNKRAY_PROCEDURALS`) instead
      of a render setting, because scene index plugins don't see render settings.
  - **Houdini resolves HdGp procedurals itself**, before any delegate plugin runs. Deferred
    therefore needs husk `--disable-hydra-generative-procedurals`; the viewport has no switch
    yet. Without the flag, Punk Ray renders HdGp's children as before.
  - Foam example in husk: deferred and eager equal the HdGp render pixel for pixel.
  - Found along the way, both for Jens:
    - Houdini's Hydra drops relationship primvars on generative procedurals. String paths
      work.
    - A primvar named `points` never arrives. Fixed (Jens, 2026-12-11): inputs also bind from
      `primvars:pg:<input>`, which wins over the plain name. In husk, foam bound to its stage
      points renders deferred as HdGp does, pixel for pixel.
- **P12.4 GPU (done; no source change was needed):**
  - GPU runs cook every `punkgraph` output at world build (`PunkGraphDefers` is false with
    `--gpu`). `build/pbrt-hip` is now configured with `PBRT_PUNKPOST_PATH`.
  - Fur, foam and ocean pass the backend criterion, GPU against CPU wavefront: means within
    0.001%, RMSE 0.006-0.18 of the seed-to-seed floor.
  - The CPU wavefront cooks lazily, as volpath does. Its deferred and expanded images differ
    exactly as volpath's do (fur 14 pixels, foam 1, ocean 0).
  - Through the delegate, `pbrt:device gpu` renders the foam example in husk (EXR: GPU 0,
    HIP); mean within 0.002% of the CPU render.
- **P12.5 Chunk memory and the memory limit (patch 146):**
  - Bug fixed on the way: a chunk cooked during a CPU API render put its geometry in the
    render's memory, which is freed after the render. The world and the chunk are kept, so the
    next camera move read freed memory. Its buffers also went into pbrt's global buffer cache.
    Now every chunk cooks into an arena of its own (`PunkRayArenaResource`, made current for
    the thread by `PunkRayThreadResourceScope`). The buffer cache is skipped while it is current.
  - `PUNKRAY_PROCEDURAL_MEMORY_MB` (or `PunkGraphSetMemoryLimit`) sets the limit. When a cook
    goes over it, chunks that no ray of the current render has hit are evicted, oldest render
    first. An evicted chunk is cooked again into its old mesh slot when a ray needs it
    (`Triangle::PunkRayCreateTrianglesAt`).
  - It's a soft limit. A first version also evicted the current render's chunks and thrashed:
    fur at 60% of its working set took 90 s instead of 1 s, because every pass of a ray tracer
    crosses the whole working set. A render whose own chunks need more than the limit goes
    over it and warns once.
  - With a limit set, rays count themselves in and out of a chunk while they intersect it.
    Only chunks with no ray inside are evicted. A hit keeps nothing of a chunk's after
    `Intersect` (no primvars, no emitters). Without a limit nothing changes, and there's no
    extra cost per ray.
  - Embree chunk aggregates are freed with `EmbreeAggregate::PunkRayDestroy`.
  - Stats: "Chunks evicted", "Punk Ray graph chunks (peak)". The peak was over-counted before
    (per-thread counters summed): fur's true peak is 420 MB, foam's 69 MB, ocean's 41 MB.
  - Tests: `PunkRayAPI.DeferredProceduralAcrossViews` (three camera moves against a cold
    render; without the arena it crashes) and `DeferredProceduralEviction` (views A, B, A of two
    foams with a 1-byte limit; the second A equals the first). Both pass with BVH and Embree.
    Fur, foam and ocean are unchanged pixel for pixel with no limit and with a 50 MB limit.
  - Regressions: the 80 delegate scenes (BVH and Embree) are pixel-identical to all7. API
    tests pass 40/40 (BVH and Embree). Under ASan both new tests are clean. On the GPU the
    tests pass and foam and fur are unchanged. camera_moves passes in all three modes.
  - Open, found on the way, not P12: after `PunkRayAPI.RemoteErrors` has run, a later API
    render in the same process gets different noise (plain spheres too; means equal). Some
    global sampling state outlives a scene. A test comparing images across processes would
    see it.
- **P12.6 Live edits (patch 147):**
  - Knob, move and bound-input edits already took P1.5's in-place shape path ("shapes"; a
    first move promotes the procedural to an instance, as P1.5b does). Each edited image
    equals a cold render of the edited scene.
  - Two lifetime bugs fixed:
    - A chunk's `shared_ptr` to its graph was a cycle, so no procedural was ever freed, not
      even with its world. Chunks now hold a raw pointer to the graph that owns them.
    - A remade shape's old chunks stayed in the registry until the world ended. Now each
      top-level punkgraph shape of the API gets an owner token (`PunkGraphNewOwner`, carried
      by `ShapeSceneEntity::punkrayOwner`). Once its new version is installed, the old token's
      chunks are deleted (`PunkGraphReleaseOwner`: geometry, Embree scenes, the eviction
      list), and graphs left without chunks go with them.
  - Not done: a move after the first doesn't recook. The first move (promotion) recooks once,
    because the prototype is made in object space.
  - Tests: `PunkRayAPI.DeferredProceduralEdits` and `...EditsWavefront` (CPU wavefront).
    - The edits are knob x3, move x2, binding points, and moving some of them.
    - Each step's image must equal a cold render.
    - Each step's live chunk count must equal the cold build's.
    - Nothing may be left when the world is freed.
    - They pass with BVH, Embree, the CPU wavefront and the GPU (expanded there), and are
      clean under ASan. LeakSanitizer finds nothing of the procedural code.
  - Regressions: the 80 scenes are pixel-identical to all7. The API suite passes 42/42 with
    BVH and with Embree. camera_moves passes in all three modes.
  - `MemoryFlat` and `MemoryFlatDenoise` failed now and then, by about 1 MB. P12.7 found
    the cause (below); it was in the tests, not a leak.
- **P12.7 Products (patch 148):** cooked chunks are P10 products (`.pgchunk`), so a new
  scene, session or process cooks nothing that was cooked before.
  - A product is the chunk's cooked output in object space: per part, what the shapes are
    made from (mesh P, face counts and indices, normals, st; curve P, vertex counts, widths;
    curve type, basis and wrap). It is made into shapes as a fresh cook would be, so moves
    hit the same products.
  - The key holds the build id, Punk Post's id, the graph text, every `input:` parameter
    (sorted, by content), time, dev mode, the output and the chunk index.
    - Punk Post's id is its commit plus a hash of uncommitted changes; the build-id step
      writes it as `PUNKRAY_PUNKPOST_ID`.
  - A procedural keeps the product directory it was made under. Chunks cook during renders,
    after the commit that set the directory, so product names may be absolute paths.
  - Writes happen during renders. The size cap's trim also runs after a commit when chunk
    products were written since the last trim.
  - Counters `chunkHits/Misses/Writes`; the verbose product line reports them.
  - Test `PunkRayAPI.DeferredProceduralProducts`, on foam (meshes) and a small fur (curves):
    - the first render writes every chunk it cooks;
    - a second scene takes all of them from the cache and gives the same image;
    - a moved procedural hits the same products and equals a cold render;
    - a changed knob misses and equals a cold render;
    - a damaged file is a miss.
    - GPU runs skip it (procedurals are expanded there). Clean under ASan and LSan.
  - The memory tests' 1 MB:
    - The camera and sampler are made by async jobs. Each pool thread that runs one gets a
      scene thread allocator whose first block is 1 MB, so a world holds one or two such
      blocks depending on scheduling.
    - The tests take the minimum over a window of iterations, which hid this until the
      procedural tests made the two-block case last a whole window.
    - The tests also read only glibc's arena chunks (`uordblks`). A 1 MB block is mmapped
      (not counted) unless the allocating thread's arena has room, which it has after
      chunks were cooked there.
    - Now they count arena chunks plus mmapped bytes, and accept growth within the bound of
      zero or of exactly one block.
    - The API suite passes 43/43 five times in a row (Embree x3, BVH x2).
- **The fur's 14 pixels (explained, no change):**
  - Distant and infinite lights aim shadow rays at a point twice the scene radius away.
  - Deferred mode's scene bounds are the planned chunk boxes (nothing is cooked yet), larger
    than the cooked hair: fur [-3.49 -5.55 -9.51]-[3.42 -2.45 -2.65] against
    [-2.00 -4.00 -8.01]-[2.52 -2.80 -3.98] expanded.
  - The shadow rays then have other lengths, and float rounding in the curve test flips a
    few grazing hits. The first divergence in a traced pixel: the same origin and direction,
    with lengths 1.654x apart; it hits a hair at 0.22 units deferred and misses expanded.
  - With the lights given the same bounds (a temporary override), deferred and expanded fur
    are identical in all 172,800 pixels.
  - The converged image is the same. Making them bit-identical would need cooked bounds, which
    is what deferral avoids. The fur close-up's 135 pixels are the same effect.
- **Pre-push checks (2026-12-11, pbrt 8e3dbe8):** clean.
  - Section 4: volpath against CPU wavefront 80/80, CPU wavefront against GPU 80/80.
  - Typhoon: materials 34 match / 8 close / 0 differ, usdlux 326/328, linking 2/2/1. Every
    fixture's class equals the P3 run; no "hdpbrt failed" lines.
- **Next:** push (waiting for Jens). Later: deferred emitters, a viewport switch for deferred
  mode.

## P13. Ray limits per type (opt-in) — design first

Jens, 2026-12-11. Today there is one total limit, `pbrt:maxDepth` (delegate default 5 = Karma's
4 bounces), Russian roulette, and a separate 256-step budget per medium walk. Karma and
RenderMan have limits per ray type (diffuse, reflection, refraction, volume, SSS); Solaris
scenes set them.

- **Principle:** any depth limit removes light (bias). Per-type limits are opt-in; their cost
  is measured and shown, never hidden.
- **Parameters:** `pbrt:maxDiffuse`, `pbrt:maxReflection`, `pbrt:maxRefraction`,
  `pbrt:maxVolume`, `pbrt:maxSSS` (integer; default unlimited, -1). The total `pbrt:maxDepth`
  stays as today. Film/integrator parameters `punkraymax{diffuse,reflection,refraction,volume,sss}`.
- **Counting:** per path, by the sampled lobe's label (the same labels the LPE work uses,
  CLOSUREPLAN 2c.2): diffuse and glossy-diffuse → diffuse; glossy/specular reflection →
  reflection; transmission → refraction; real medium scatters → volume; an SSS walk counts as
  one SSS event (patch 74's convention). Null-scattering steps don't count.
- **When a limit is hit:** the path stops before sampling that lobe type; NEE at the vertex
  still runs (the direct light is kept), as Karma does. Other lobe types at the vertex stay
  available only if the closure sampler can renormalise without bias (excluded lobe removed
  from the selection weights and the estimate) — otherwise the path stops. Decide in design.
- **GPU:** five small counters in the wavefront path state (one byte each); check VGPRs and
  SOA size as in C0a.
- **Cost made visible:** a diagnostic AOV `punkray:limitLoss` (energy the path would still
  have carried, estimated as the throughput at the cut times the vertex's albedo), split per
  type on request. It is its own bucket in the AOV accounting identity, so the sum test still
  holds.
- **Karma mapping (delegate):** read Karma's diffuse/reflect/refract/volume/SSS limit render
  settings when the scene sets them and `pbrt:*` doesn't (Karma's counts are bounces; pbrt's
  are depths: +1 where needed, as `ty:maxBounces` vs `pbrt:maxDepth`).
- **Checks:**
  - all limits unlimited: bit-identical to today (CPU volpath, wavefront, GPU);
  - glass test (12 refractions, diffuse 2): converges to the unlimited reference where
    the limits are not reached, and `limitLoss` + beauty = unlimited beauty within noise;
  - a Karma scene with limits set matches Karma's frame means within 5% (as the Typhoon
    comparison does);
  - CPU/GPU parity.

### P13 design (2026-12-12): for Jens to agree before any code

**What Karma does** (measured with Karma CPU 22.0.508; help text where it says "help"):

| Test | Karma limit 0, 1, 2, 3 | Punk Ray `maxDepth` 1, 2, 3, 4 |
|---|---|---|
| Closed sphere, diffuse 0.5, light inside (exact series 1, 1.5, 1.75, 1.875) | 0.1252, 0.1877, 0.2190, 0.2347 | 0.1251, 0.1876, 0.2188, 0.2344 |
| The same, metal, roughness 0.5 (relative to the first) | 1, 1.21, 1.29, 1.33 | 1, 1.19, 1.26, 1.29 |

- **A limit of N means N bounces of that type; after the last one a path still picks up light
  directly.** That is `maxDepth` N + 1 when only one type is present. Types don't affect each
  other (diffuse 1 with reflection 9 = diffuse 1). Refraction counts the same way: five sheets
  stop the path at limit 4, not at 5.
- **Limits are floats:** 1.5 gave 0.2034, the mean of 1 and 2.
- **They belong to objects.** `karma:object:{diffuse,reflect,refract,volume,sss}limit` on the render
  settings are defaults; an object's primvar (`primvars:karma:object:...`) overrides them, unless
  `karma:global:overrideobject` names the property (help).
- **Defaults: diffuse 1, reflection 4, refraction 4, volume 0, SSS 1.** There is no total limit
  among them. So Karma does less diffuse GI than Punk Ray's default (`maxDepth` 5), and allows longer
  mixed paths (4 reflections + 4 refractions).
- **Past a limit** Karma can add a `limitcolor` (default black; reflection and refraction only) and
  treat glass as a thin wall (`thinwallatrefractlimit`, on by default).
- **Volume, SSS and translucent sheets** (measured 2026-12-12, the same Karma):
  - smoke, volume limit 0, 1, 2, 4, 8: 0.0131, 0.0168, 0.0180, 0.0185, 0.0186. The diffuse and SSS
    limits do nothing to it;
  - two facing slabs of skin with a light between, SSS limit 0, 1, 2, 4, 9: 0.1941, 0.2199, 0.2268,
    0.2289, 0.2288. Only the SSS limit matters, and at 0 the skin is still lit directly. So a walk
    counts once, when it leaves;
  - three thin-walled `subsurface` sheets (0.8) under a dome: black until SSS limit 2, then 0.512 =
    0.8^3. **Light through a translucent sheet counts as SSS**; the diffuse and refraction limits do
    nothing.

**Corrections to the card above.** Karma's limits are object properties, not plain render settings.
No "+1" is needed when the new limits count bounces. And `limitLoss` as throughput x albedo can't
add up with the beauty: it has no light in it. See "The loss AOV".

**1. Where a path stops: on arrival, not by excluding lobes.** This settles the card's open question.

- When a bounce goes over its type's limit, the path is marked `over` and its ray is still traced.
  At the next scattering vertex the path stops, after adding emission found on the way.
- That is what `maxDepth` already does: `atMaxDepth` becomes `depth > maxDepth || over` in volpath,
  the wavefront material kernel and the medium kernel.
- No lobe is removed, so nothing has to be renormalised, and direct light stays complete: it is
  split by MIS between light sampling at the vertex and the next ray, and excluding a lobe would
  lose the second half.
- A thin wall passed straight isn't a bounce and isn't counted, as today.

**2. What type a bounce is.**

| Bounce | Counts as |
|---|---|
| Diffuse reflection, sheen | diffuse |
| Glossy or specular reflection | reflection |
| Glossy or specular transmission | refraction |
| Real scattering in a medium | volume |
| Leaving a subsurface walk; diffuse transmission (leaves, paper) | SSS |

Diffuse transmission counted as diffuse until Karma was measured (P13.2).

- **The walk's entry isn't counted:** SSS 0 then means subsurface lit by direct light only, as the
  other limits. The light-path AOVs treat a walk the same way (patch 74).
- **Layered materials:** a sampled direction carries several lobes at once. The bounce is called
  diffuse with probability q, the diffuse lobes' mean share of `f` over the path's wavelengths
  (`PunkRayLpeDiffuseShare`). The random number is a hash of the direction, wavelength and depth,
  so no sampler dimension moves.
- **Exact per wavelength** (changed while building P13.1). The proposal was to use the mean share
  alone. With a red base (0.8, 0.4, 0.1) and diffuse bounces forbidden, the reflections that stay
  then came out 1.67, 0.93 and 0.35 times what they should be. So the throughput is scaled by
  share / q, or (1 - share) / (1 - q), **from the next vertex on**; light the bounce reaches
  directly is unchanged. The same test now gives 0.998, 0.998, 1.001.

**3. Parameters.** Film/integrator: `punkraymaxdiffuse`, `...reflection`, `...refraction`,
`...volume`, `...sss`, floats, **in bounces as Karma counts them**, -1 = unlimited (default). A
fractional limit is rounded up or down once per camera sample. `maxdepth` stays the total limit, in
vertices, as today. Delegate: `pbrt:maxDiffuse` and so on.

**4. Following Karma: `pbrt:useKarmaLimits`, off by default.**

- On: the limits come from `karma:object:*limit` on the render settings, Karma's defaults where
  one isn't set. An authored `pbrt:max*` wins.
- `pbrt:maxDepth` is raised to fit all five limits while it is at its default, 5, which would
  otherwise cut paths Karma keeps. (By value: Houdini's viewport sends every setting, so an
  authored 5 can't be told from the default.)
- **The change goes both ways.** Diffuse interiors get darker (with Karma's default, the closed
  sphere above goes from 1.94 to 1.5); glass behind glass can get brighter.
- Off, with limits authored in the scene: one line in the log says they are ignored.
- `limitcolor` and `thinwallatrefractlimit` aren't followed: they add light that isn't there. An
  authored non-black `limitcolor` gets a warning.

**5. Limits per object.** P13 proper has one set for the scene. An object with its own gets a
warning naming it. Per object: P13.5, asked for by Jens 2026-12-14.

**5b. P13.5 (built 2026-12-14, patch 174).** Measured first (Karma CPU 22.0.508,
`tests/bounces/karma_objects.py`): the diffuse 0.5 sphere with the light inside, cut into the half the
camera sees (S) and the other (U), each with its own diffuse limit. Every point sees half of each, so
each possible rule has an exact value (relative to limit 0 everywhere):

| S, U | Karma | each surface its own | first object's | smallest so far |
|---|---|---|---|---|
| 3, 3 | 1.8744 | 1.8750 | 1.8750 | 1.8750 |
| 3, 0 | 1.8744 | 1.6562 | 1.8750 | 1.6562 |
| 1, 3 | 1.4997 | 1.6562 | 1.5000 | 1.5000 |
| 2, 1 | 1.7496 | 1.6250 | 1.7500 | 1.6250 |

- **The first object a camera path hits sets the limits for the whole path.** Also when it is a mirror
  or a pane of glass: the sphere seen in a mirror follows the mirror's diffuse limit (mirror 3, sphere
  0: 1.8701 = both 3; mirror 0, sphere 3: 1.0000).
- So an object's limit says how much light arrives where the camera *sees* it, not what it passes on to
  its neighbours. We do the same.
- **Building it:** no check per hit. `PunkRayBounceLimits` becomes a table (set 0 = the scene's), a shape has
  an index into it (`"integer punkraylimitset"`), and the path's state is made at its first surface instead of
  at the camera: volpath, path recorder, wavefront/GPU (the hit's set, at depth 0 only). An unset type
  in a set is the scene's. Fractions use the same hash, so equal sets give equal images.
- Objects: `primvars:pbrt:maxDiffuse`, `maxReflection`, `maxRefraction`, `maxVolume`, `maxSSS`; Karma's
  `karma:object:*limit` with `pbrt:useKarmaLimits` on, as for the scene. `maxDepth` stays the scene's, and
  grows to the largest set while it is 5. The "limits of their own" warning goes.
- As built: the sets are numbered by value (a set equal to the scene's is none), so an object's number
  can change when another's limit does; the geoms' text is then written again. On the GPU and in the
  wavefront integrator the hit's set goes into the path's bounce record, which only exists with limits, so
  no queue grew.
- **Not followed:** limits per instance.
- **Smoke first, measured 2026-12-14** (`tests/bounces/karma_smoke.py`: even smoke, optical depth 1, between
  the camera and the diffuse wall; scene, smoke and wall each with their own limit, all 8 combinations, for
  the diffuse and the volume limit). In Karma **smoke is an object like any other, from the moment the path
  scatters in it**: paths that scatter in it first have the smoke's limits (diffuse 0 or 3: 0.6785, 0.702;
  volume 0 or 4: 0.440, 0.950), whatever the wall's and the scene's are. Paths that go straight through have
  the wall's. Punk Ray at patch 174: the second was the same, the first followed the scene's limits.
- **The smoke's own limits (patch 175, 2026-12-14):** `"integer punkraylimitset"` on the medium too, read at the
  path's first scattering event if that is in the medium. Through husk all 32 comparisons with Karma
  (16 combinations, smoke first and wall first) are within 1.2%, most within 0.2%; `objects.py` has 29
  checks, the same on volpath, CPU wavefront and GPU. Regression against patch 174: 80 scenes
  byte-identical in all three, section 4 80/80, Typhoon's classes unchanged with 0 failed, pbrt_test 505
  (CPU) and 506 (GPU) passed; only `gen_splats_only` seed 2 on the GPU differs (known). GPU time not
  measured yet.
- **Found on the way, not about limits:** smoke with sharp edges was too thin by 0.6 of a voxel along the ray.
  **Fixed (patch 176 and the converter, 2026-12-14).** `NanoVDBMedium`'s bounds came from NanoVDB's `worldBBox`,
  which starts at the first voxel's centre (half a voxel of the interpolated density lost), and
  `punkray_vdb2nvdb`'s box stopped half a voxel past the last centre (an eighth lost). Both now go one voxel
  past the outermost centres. Optical depth of the slab, 0.4 thick, through husk:

  | voxel | before | CPU | GPU | Karma |
  |---|---|---|---|---|
  | 0.05 | 0.926 | 1.004 | 1.002 | 1.003 |
  | 0.025 | 0.965 | 1.005 | 1.004 | 1.002 |
  | 0.0125 | 0.985 | 1.005 | 1.003 | 1.003 |

  Every render with VDB smoke changes a little; smoke that fades out at its edges hardly does.
  `PyroFireLightUnbiased`'s reference assumed a hard-edged block and now integrates the real density.
- **`CD.*[LO]` was black:** only `C<RD>.*[LO]` was understood. Patch 177: `CD`, `C[GS]` (also `C<.D>`, `C<.[GS]>`)
  are reflected and transmitted light together, `punkray:anyDiffuse`, `punkray:anySpecular` with Direct and
  Indirect. Test: `tests/diagnostics/lpe_shorthand.py` (the sums per pixel, and Karma's within 2%).
- **Regression, 177 against 175 (2026-12-15):** only the six VDB scenes (volume_scene, pyro_f1-f5) differ, in all
  three modes, 74 identical; section 4 80/80; pbrt_test 506 (CPU) and 507 (GPU) passed; Typhoon materials 34/8/0,
  usdlux 326/328, linking 2/2/1, 0 failed, classes unchanged; limits, smoke-first, loss, path caches, light-path
  outputs all PASS.
- **Thin-walled subsurface didn't let light through (found with that test). Fixed: patch 178 (2026-12-15).**
  It was written as a reflecting diffuse; a leaf lit from behind stayed dark. MaterialX (and Karma):
  standard_surface transmits all of it (translucent_bsdf), OpenPBR reflects (1 - anisotropy)/2 and transmits the
  rest. `punkraylayered` has a diffuse transmission lobe now (`"diffusetransmittance"`), the delegate splits
  `subsurface_color` (textures too) into it and the base colour. Test: `tests/thinwalls/run.sh`, 34 stages (both
  shaders, weights, anisotropy, specular, coat, metal, transmission, an image texture; lit from the camera's side
  and from behind): all within 2% of Karma on the CPU, the CPU wavefront and the GPU. Light through a sheet lands
  in `C<TD>` as in Karma.
- **Open, found on the way (not about subsurface):** (1) Karma spreads thin-walled transmission by the specular
  roughness; Punk Ray passes it straight through (patch 27), so a rough sheet lit from behind at 30 degrees gives
  Karma 0.045, Punk Ray 0. (2) OpenPBR coat darkening over saturated base colours: an orange (.8,.4,.2) diffuse
  under a coat is 6% (red) and 16% (green) brighter than Karma; grey bases match. (3) MaterialX node graphs other
  than images and primvars (a ramp) on surface inputs fall back to the input's value, without a warning.
  (4) An 8-bit image texture's red came out 2% below Karma's (both shaders). **Fixed: patch 179 (2026-12-15).**
  Albedo and unbounded image textures were turned into spectra in the file's own colour space, so an sRGB
  image in an ACEScg scene had its white moved spectrally; now every image texture goes to the working space
  first (Bradford), as patch 79 did for emission (and now on the GPU too). `ss_tex` / `op_tex` within 0.4% of
  Karma on CPU, CPU wavefront and GPU; of the 80 regression scenes only the four ACEScg scenes with an sRGB
  texture change (means within 0.2%).
- **Checks:** the table above within 0.5%; all objects with the scene's own limits = byte-identical to none;
  no limits = byte-identical to patch 173 on the 80 scenes; volpath = wavefront = GPU; GPU time within 1%.
- **Results:** volpath, CPU wavefront and GPU give the series to 0.1% (`tests/bounces/objects.py`, 20
  checks each: halves, instances, mirror, pane, fractions, fog, equal sets byte-identical); through husk
  12 of 12 cases are within 0.2% of Karma (`tests/bounces/karma.sh`); live edits equal cold renders
  (`PunkRayAPI.LimitSetEdits`).
- **GPU time, 173 to 174** (medians of 6 alternating runs, identical images): Cycles scene 25.05 to 24.85 s
  (-0.8%), smoke at 192 spp 11.94 to 11.85 s (-0.8%), Cycles scene with the scene's limits on 25.34 to
  25.29 s (-0.2%). Within the 1%, and within the noise. A scene with objects' own limits wasn't timed.
- **Regression against patch 173:** 80 scenes byte-identical on volpath, CPU wavefront and GPU without
  limits; section 4 80/80; Typhoon's classes unchanged, 0 failed; pbrt_test passes on the CPU and GPU. One
  value of `gen_splats_only` seed 2 on the GPU differs by 1.5e-5 (that scene's known variation).

**6. The loss AOV, `punkray:limitLoss`.** When it is requested, paths go on past the limit and what
they find goes to this AOV instead of the beauty. It is the light the limits removed, measured:

- beauty + `limitLoss` = the unlimited render, sample by sample (same random numbers), which is
  also the strongest test of the whole phase. The path keeps its unlimited throughput and the scale
  above apart: each contribution c gives scale x c to the beauty and the rest to the loss;
- it costs as much as rendering without limits, so it is for checking a setup, not for production;
- not built: per type (`punkray:limitLoss:diffuse`). On a layered material one bounce is partly
  diffuse and partly reflection, so it needs a rule for which limit its lost light belongs to.

**7. State and speed.** One 32-bit word per pixel sample (five 5-bit counters, `over`, the type
that stopped it), allocated only with a limit set, as the light-path state is. Limits above 31
count as unlimited. The material kernels get the share evaluation even when it is unused: GPU times
without limits must stay within 1%, otherwise it goes into its own kernel variant.

**8. The rest.**

- Other integrators (path, bdpt, ...) ignore the limits, with a warning.
- The path recorder applies them too (its loop mirrors volpath's). `limitLoss` isn't available there.
- With `limitLoss` guiding trains on all the light, also what goes to the loss (only noise depends on it).

**Checks**

- No limits: all 80 comparison scenes byte-identical on volpath, wavefront and GPU; Typhoon classes
  unchanged.
- One type present: limit N byte-identical to `maxDepth` N + 1 (the two spheres above).
- The diffuse sphere against Karma, limits 0-3 and 1.5, within 0.5%.
- beauty + `limitLoss` = the unlimited render on a layered, a glass, a smoke and a skin scene, to
  float rounding.
- Wavefront CPU = GPU; volpath = wavefront within noise.
- A Solaris scene with Karma's settings and `pbrt:useKarmaLimits`: frame means within 5% of Karma.

**Steps**

| Step | Content | Days |
|---|---|---|
| P13.1 | Parameters, volpath, labels, tests: **built 2026-12-12**, `tests/bounces/` | 0.5-1 |
| P13.2 | Wavefront and GPU, path recorder, timing: **built 2026-12-12** | 1 |
| P13.3 | Karma's volume/SSS counting measured; delegate, Houdini UI, Karma mapping: **built 2026-12-12** | 0.5-1 |
| P13.4 | `punkray:limitLoss`: **built 2026-12-12** (the total) | 0.5-1 |
| P13.5 | Per object (5b): **built 2026-12-14** | 1-1.5 |

**P13.2 results** (2026-12-12). Limits off, 80 scenes at full float: volpath and GPU byte-identical,
CPU wavefront 60 of 80. The other 20 are rounding (the compiler fuses multiply-adds differently):
under 1e-5 of the image mean, except 29 pixels of `translucent_bsdf` at up to 0.5% of it, with the mean
unchanged to 2e-7. In the shared kernels the GPU was 4% slower on `cycles_scene` with the limits
off, so limits have surface kernels of their own: -0.02% +- 0.48% (14 pairs).

**P13.3 results** (2026-12-12, `tests/bounces/karma.sh`, husk, both renderers on the CPU, the same stage
with `pbrt:useKarmaLimits`). Diffuse sphere, limits 0, 1, 1.5, 2 and Karma's defaults: within 0.1%. The
light the limit adds: skin within 0.8%; metal 2.5% less, as with `maxDepth` in the table above.
Smoke (`typhoon/pyro_work`), limits 0, 1, 2, 4, 8 (2026-12-13): within 0.2% of Karma at each. An earlier
version of this paragraph had it 10% darker: that test lacked the smoke's material file.

**P13.4 results** (2026-12-12, `tests/bounces/loss.sh`, husk). Four scenes (layered and glass balls, a
mixed scene, a cloud, skin) on volpath, the wavefront and the GPU: beauty + `limitLoss` is the render
without limits, to the rounding of the exported image (the mean to 3e-6). The limits took 3.6%, 5.6%,
10.3% and 17.3% of the light.

Regression set for P13 (patch 167 against 163): section 4 and the unit tests pass on the CPU and GPU,
Typhoon's three comparisons keep their classes, volpath is byte-identical (780 files). The wavefront
and GPU change where there are thin walls (patch 166), towards volpath: the soap bubble and the
thin-walled material were 0.3% too dark with albedo 1.4-1.6% too low, now the beauty is
within 0.1% and the albedo within 0.02% (two seeds; the bubble's beauty is still 0.08-0.09% low, about
2 standard errors). The wavefront's other differences are rounding and a few pixels of `translucent_bsdf`. GPU time
of patch 167 without the AOV: `cycles_scene` +1.0% +- 0.3% (20 pairs), `volume_scene` about -1%.

**Questions for Jens (all three agreed, 2026-12-12)**

1. Following Karma is off by default, with one setting to turn it on: agreed?
2. Are limits for the whole scene enough to start with, or do your scenes set them per object
   (more refraction for one glass, say)?
3. Is `limitLoss` worth it at the price of an unlimited render, as a checking tool? Without it
   P13 is about half a day to a day shorter, but loses its best test.

## P14. Path recorder (for neural render proxies, Punk-Manager A7)

Jens, 2026-12-12. A recording mode for camera paths, for Punk-Manager's neural render proxies
(ARCHITECTURE.md 3.10).

- **Mode:** volpath (CPU first, then wavefront/GPU) with `"bool punkrayrecordpaths"`: BSDF and
  free-flight sampling only, NEE and emitter hits off. The image is not the output; the cache
  is.
- **Per vertex:** position, spectral throughput with the path's hero wavelengths, surface or
  medium flag, light-link bits (patch 9/31). Escaped paths: escape direction and throughput.
  Pixel id per path.
- **Storage:** reuse Open PGL's record structures (P5) where they fit; a compact binary file
  (quantised positions in the render-origin frame, half throughput), written in chunks so it
  can be larger than memory.
- **Check:** gathering a scene's own lights from the cache equals the normal render's beauty
  within noise (sphere, quad, dome, a coloured medium, light linking); bit-identical normal
  renders with the mode off.

**P14 results (2026-12-12, pbrt patches 160-161): done on the CPU, the CPU wavefront and the GPU.**

- **Use:** `Integrator "volpath" "bool punkrayrecordpaths" true "string punkrayrecordfile"
  "shot.prpaths"`. Format: `docs/PATH_CACHE.md`. Reader and reference gather (numpy):
  `tools/pathcache/prpaths.py`.
- **Throughput holds along a whole segment.** A light may stand anywhere between two vertices, and
  in coloured media volpath's throughput changes with distance. While recording, free flights use
  a grey majorant (the largest over the wavelengths), which cancels that. Throughput then changes
  only at collisions; a null collision that changes it is stored as a vertex.
- **The scene's lights aren't in the cache.** Paths go through USD light shapes. In a render they
  end there, so the gather applies that rule itself (or not, for one image per light).
- **Own records, not Open PGL's:** those hold one scalar per vertex, in memory.
- **Wavefront and GPU:** the scene is built without lights, so the normal kernels need no changes;
  small kernels between them log the vertices, and the host sorts and writes them after each pass.
- **Check** (`tests/paths/run.sh`, 9 scenes: sphere, quad, dome, all three, coloured fog, coloured
  RGB grid, light linking, dispersion, subsurface walk + thin wall): every gather equals the
  volpath render within noise in all three modes; 8192 spp x 3 seeds on the noisiest scenes
  showed no bias. All 80 comparison scenes record (wavefront and GPU refuse the two with splats).
- **Cost** (1080p, 32 spp, rendering -> recording):

  | scene | GPU | CPU | cache |
  |---|---|---|---|
  | cycles_scene | 6.3 -> 7.2 s | 8.5 -> 8.0 s | 4.8 GB |
  | volume_scene | 21.8 -> 23.3 s | 15.1 -> 10.5 s | 5.5 GB |

  About 1.2-1.5 s of the GPU's time is the host sorting and writing 66M paths.
- **Regression (patch 161 against 159):** 80/80 volpath renders byte-identical at 8 spp; section 4
  80/80 + 80/80, images byte-identical except one pixel (1.5e-5) of `gen_splats_only` on the GPU,
  which has alternated between the same two images since early December; Typhoon classes
  unchanged; unit tests pass on CPU and GPU.
- **From husk and Houdini (2026-12-12, patch 162):** the render setting `pbrt:recordPaths` ("Record
  Paths To", `$F` = frame) makes batch renders write one cache per frame. `tests/paths/husk.sh`
  records three frames in one husk process (moving camera, light and object, light linking, camera
  exposure) in all three modes: every gather equals husk's normal render within 0.2% and the noise.
  Relative paths, an unwritable cache and a time limit are checked too. When only the view changes
  the world is kept, and the cache gathers to a fresh process's image (largest pixel difference
  4e-5 of the mean, all modes). An edited shape, texture, material or medium rebuilds the world of
  a wavefront or GPU recording (the CPU edits it in place). Regression against patch
  161: every comparison image byte-identical, Typhoon classes unchanged, unit tests pass.
- **Light names (2026-12-12, patch 163):** the header lists the render's visible lights by USD path
  with their link bits (`cache.link('/World/key')`). `tests/paths/husk.sh` gathers two linked lights
  by name; with the names swapped it fails. Regression against patch 162: images byte-identical
  except `gen_splats_only` on the GPU, which went back to patch 159's bytes (the alternation above).
- **From Houdini (2026-12-12):** the Render Settings LOP's "Record Paths To" with `$F4`, rendered by
  a USD Render ROP from hython, one husk per frame and all frames in one husk, CPU and GPU: all 12
  gathers equal the normal render within noise.
- **Open:** a fast gather (Punk-Manager's tool).
- **Found, older than P14:** the normal wavefront reads 0.12-0.14% low in red against volpath when a
  scene has both a thin wall and a subsurface ball (z -5 at 8192 spp); either alone agrees. Not the
  loop's limit on iterations (tested). Cause unknown.

## Estimates

Measured in working days of focused sessions, at this project's pace so far (L4 A and B took
about a day; L16 a day). Calendar time depends on how much else is running.

| Phase | Estimate | Main risk |
|---|---|---|
| P0 profiling | 1–2 days | Getting heavy scenes into a repeatable test setup |
| P1.0 scene API (SCENEAPI.md steps 1–2) | 4–6 days | Covering everything the 85 patches added; bit-identity with the text path |
| P1.1 freeable worlds + texture cache | 3–5 days | pbrt was written to never free; use-after-frees (L4 B found two) |
| P1.2 HdPunkRay on the API (SCENEAPI.md steps 3–4: serialized transport, delegate) | 5–8 days | Keeping the delegate's view and pbrt's scene in sync |
| P1.3 lights | 2–3 days | Light linking masks, GPU light arrays |
| P1.4 materials | 3–5 days | Material handles baked into primitives and GPU records |
| P1.5 transforms | 3–5 days | Traversal cost of everything-as-instance; HIPRT top-level rebuilds |
| P1.5a profile the GPU move | 0.5 day | Getting stage times out of HIP's asynchronous work |
| P1.5b promote to instance on first transform edit | 2–3 days | Emissive shapes; frames on HIPRT instances; tolerance-based tests |
| P1.6 geometry | 3–5 days | Deformation BVH refits on both backends |
| P1.7 other prim types | 3–5 days | Many small cases |
| P1.8 render-server mode | 2–3 days | Hiding pbrt's bundled libraries from the host |
| P1 hardening (long sessions, Houdini live tests) | 3–5 days | Crashes that only show after hours |
| P2 texture cache | 4–7 days | OIIO versions shared with Houdini; GPU side separate |
| P3 Embree CPU | 4–6 days | Per-ray filters (linking, thin walls, splats) as Embree filters |
| P4 adaptive sampling | 2–4 days | Staying bit-identical with L16 resume |
| P5 path guiding (CPU) | 5–10 days | Volume guiding, determinism with resume |
| P6 volumes | 3–6 days | Emission-grid light sampling |
| P6a half grids, grid skipping | 1.5–3 days | Grid types other than float (vec3 velocity is skipped, but colour grids are not) |
| P7 light audit | 0.5–1 day | |
| P7 particle emitters, UsdLux check | 3–4 days | Millions of tiny emitters in the light BVH; Houdini scenes that change after a spec fix |
| P8 memory | 3–5 days | Precision regressions |
| P9 XPU | 0.5 day measurement + 1 day experiment | Power and bandwidth limits on the APU |
| P9b CPU-first hand-off | 4–6 days | Keeping two worlds in sync per commit; sample-range bookkeeping across the switch |
| P10 runtime format | 1–2 weeks | Offset fix-ups for every pbrt type; HIPRT rebuild time on big scenes |
| P11 light groups | 2–3 days | Every emitter type tagged correctly (infinite, mesh, instanced) |
| P12 deferred procedurals | 1–2 weeks | Thread-safe on-demand expansion during traversal; memory limits |
| P13 per-type ray limits | 2.5–4 days (+1–1.5 per object) | Material kernels slower on the GPU with the limits off |
| P14 path recorder | 2–3 days | Cache size (GB per frame); GPU recording without stalling the wavefront |

**P1 for lighting work** (P1.0–P1.3, P1.8, hardening) is about 3–4 weeks. That's what
Punk-Manager's render server (ARCHITECTURE A1) needs; P1.4–P1.7 can follow while A1–A3 are
built.

## Open questions for Jens

1. ~~Keep the child process, or link pbrt into the delegate?~~ Superseded 2026-12-03 by
   ARCHITECTURE.md: Houdini/Blender keep a child process; Punk-Manager's render servers link
   pbrt in their own process; both go through the scene API.
2. Is the order right (P0 → P1 → P11 → P10 → P4 → P2 → P5 → P3 → ...), or should P0's numbers
   decide it?
3. P1.5: ~~is everything-as-instance OK if it costs up to about 5% in traversal?~~ Narrowed
   2026-12-05: only shapes that have been moved become instances (P1.5b), so the cost applies
   only to them.
4. ~~P5: are guided resumes that aren't bit-identical acceptable, or must the guiding field be
   saved?~~ Saved (Jens, 2026-12-09).
5. P1.0: should the scene API be public and stable (so other tools could drive Punk Ray), or
   internal and free to change? Internal is proposed until P10 has settled the data layout.

## Progress

(Working sessions: log each phase here with its measured before/after numbers and commit
hashes.)

- **2026-12-05, P1.3 lights (pbrt patches 96, 97; SCENEAPI.md steps 6a, 6b).** Lights-only world
  changes keep the world on CPU volpath, CPU wavefront and the GPU (managed memory; the L2
  arena rebuilds). Delegate light edits at 1 spp on shaderballs: key (rect, an area light) CPU
  0.92 -> 0.18 s, GPU 1.65 -> 0.27 s; dome CPU 0.36 s, GPU 0.45 s (its map is read again).
  Not done from the plan: light-linking edits aren't tested on a kept world yet, no first-hit
  reuse for drags, and area lights on instanced or animated shapes still rebuild.

- **2026-12-05, P1.4 materials, first half (pbrt patch 98; SCENEAPI.md step 7).** Material
  parameter edits keep the world on CPU, wavefront and GPU: shaderballs gold base_color at 1 spp
  CPU 0.92 -> 0.18 s, GPU 1.65 -> 0.27 s. Texture edits and type changes still rebuild.
- **2026-12-05, P1.4 textures (pbrt patch 99; SCENEAPI.md step 8).** Texture edits keep the world
  (not displacement textures): textured.usda uv tiling 0.18 s on CPU and GPU. P1.4 done but
  material type changes (rebuild).
- **2026-12-05, P1.5 shape edits, CPU (pbrt patch 100; SCENEAPI.md step 9).** Chosen over
  per-prim Emit after measuring (delegate 2 ms of a 0.8 s move). A BVH per top-level shape
  (bit-identical hits; +1% render time over the 80 scenes), changed shapes remade alone:
  shaderballs gold ball move CPU 0.8 -> 0.27 s (commit 0.07 s). Also fixed: world caches
  reached by remakes (a crash). Left: wavefront/GPU (HIPRT geometry per shape), emissive
  shapes' transforms, deformation timings.
- **2026-12-05, P1.5 wavefront/GPU and emitters (pbrt patches 101, 102; SCENEAPI.md steps
  10, 11).** GPU worlds start flat and switch to a HIPRT geometry per shape at the first shape
  edit (scenes from the start cost +4.5% render time over 74 GPU scenes); gold ball move GPU
  1.64-3.0 -> 0.44-0.6 s. Emitters (diffuse area lights without an image) are made again in
  place; shapes that can't nest need no prim id. Key rect light move CPU 0.18 s, GPU
  0.36-0.54 s. Deformation (points edits) already in place: CPU 0.28-0.33 s, GPU 0.37 s.
- **2026-12-05, P1.5a profile of the move.** Shaderballs, gold ball (4 meshes: the subdivided
  ball, core, stand, bars) moved in hython at 1 spp, 640x400. pbrt stages from `--log-level
  verbose` ("Punk Ray timing:" lines, added for this; the delegate started through a wrapper
  via `PUNKRAY_EXECUTABLE`), host stages from `PUNKRAY_TIMING=1` and the script.

  | Stage | CPU (0.26-0.27 s) | GPU (0.44-0.45 s) |
  |---|---|---|
  | Hydra sync and the delegate's send (first `Render()` call) | 0.080 | 0.081 |
  | pbrt: describe, compare, lights | < 0.001 | 0.002 |
  | pbrt: the 4 shapes made again (PLY read, mesh, BVH each) | 0.062 | 0.065-0.072 |
  | pbrt: top-level BVH | 0.0001 | 0.0002-0.0004 |
  | pbrt: HIPRT geometries of the 4 shapes / the 2 scenes | - | 0.019 / 0.005 |
  | pbrt: lights for the new bounds | - | 0.001 |
  | pbrt: view rebind | 0.007 | 0.007 (once 0.027) |
  | pbrt: render, 1 spp | 0.040 | 0.154 |
  | image hand-off and the script's polling (the rest) | ~0.07 | ~0.10 |

  - Wait for the previous render's kernels: 0.000 (it has finished by the next edit).
  - The host part (~0.08 s first call + ~0.05-0.10 s hand-off) is the same for a light-intensity
    edit (CPU light edit 0.18 s: first call 0.085, pbrt commit 0.007, render 0.04).
    **It is the harness, not Punk Ray** (USD Trace over idle `Render()` calls): UsdImagingGL's
    `HdxAovInputTask` uploads every CPU render buffer to GL on every call,
    `HgiGLOps::CopyTextureCpuToGpu` 38.5 ms per 640x400 buffer, color and depth, 0.077 s per
    call even with nothing changed. Karma (BRAY_HdKarma) costs the same 0.077 s per idle
    call, Storm 0.020. The delegate's `_Execute` takes 0-5 ms, Hydra sync of the edit ~8 ms
    (first call 0.085 minus idle 0.077). The polling loop then rounds "render done" up to the
    next 0.077 s call. Houdini's viewport doesn't present through this task. So in Houdini a
    move costs about the delegate's timeline plus ~8 ms: CPU ~0.135 s, GPU ~0.29 s.
  - What P1.5b can remove: the shapes made again (0.062-0.072) and the HIPRT geometries
    (0.019), i.e. ~0.08 s CPU / ~0.09 s GPU of a move: in Houdini CPU ~0.135 -> ~0.055 s,
    GPU ~0.29 -> ~0.2 s. The GPU's 1-spp render (0.154 s vs the CPU's 0.040) is the largest
    single stage.
  - Replays of a captured stream (`--replay`) default to `--bvh-quality quality`: HIPRT
    geometries 0.115 s there; the delegate passes `fast`.
- **2026-12-05, GPU first pass (Jens's order after P1.5a: host, then GPU first pass).** The
  1-spp GPU pass (0.154 s vs the CPU's 0.040) ran ~87 loop iterations (subsurface walks and
  medium steps stay at one depth; 1-12 rays for the last ~80) of ~11 kernels, and every
  heavy kernel cost a fixed ~0.12 ms however few items it had. Cause: the kernels' scratch
  (up to ~9 KB per thread, 42 kernels with dynamic stacks) is above ROCm's single-dispatch
  limit, so the runtime allocated and freed it around every launch. pbrt patch 104 sets
  `HSA_SCRATCH_SINGLE_LIMIT` = 4 GiB before the runtime starts (a constructor; the runtime
  reads it when device code is registered, before main; a user's own setting or
  `HSA_NO_SCRATCH_RECLAIM` wins). 1-spp edit pass 0.155 -> 0.054 s; 74 GPU scenes at 16 spp
  65.6 -> 39.9 s (geomean 1.74x, subsurface scenes 2.8x); images bit-identical (73/74; the
  splat-only scene isn't repeatable on the GPU even with one binary: open item). Cost: the
  scratch stays allocated, peak GPU memory 0.37 -> 4.9 GB on feature_subsurface (Jens: on by
  default; for discrete GPUs, cut the per-thread stack in HWPLAN). Tried and dropped: sizing
  launches from the live ray count (bit-identical, no gain, before or after the fix).
  Gold ball move in Houdini now about: CPU ~0.135 s, GPU ~0.19 s.
- **2026-12-05, P1.5b promote on move (pbrt patch 105).** First move of a static shape: made
  once in object space as a single-instance prototype; later moves change only the frame (CPU
  `TransformedPrimitive`, GPU HIPRT instance frame for all-triangle prototypes, else a custom
  leaf). Emitters not promoted (step 11's in-place remake). Commit "shapes" per move: CPU 0.065
  -> 0.0001 s, GPU ~0.008 s (first move one make: 0.065 / 0.33 s). Traversal at 64 spp: one
  shape promoted CPU +2%, GPU +3%; all 54 shaderballs shapes promoted CPU +2%, GPU +21%
  (software instances +60%). Tests: bit-identical to a cold authored instance, within tolerance
  of a plain cold build. Found and fixed: GPU worlds' transform cache in an edit's capture set
  (moving many shapes crashed, also without promotion).
- **2026-12-05, per-prim chunks (P1.2; pbrt patches 106-107, SCENEAPI.md step 13).** Measured:
  at 5000 prims every edit cost ~55 ms of whole-scene work (~11 µs per prim). Jens chose per-prim
  chunks first (each prim's text through SceneBuilder, sent only when changed) over typed Emit.
  5000 cubes, one moved: render done 103-112 -> 65 ms (delegate text 15 -> ~5 ms, send 20 -> 2,
  pbrt describe 20 -> 5). Found: in-place commits didn't restart the film without a view change.
  Next: meshes as buffers (typed Emit), then the per-edit view rebind (~8 ms).
- **2026-12-05, meshes as buffers (P1.2; pbrt patch 108, SCENEAPI.md step 14).** Measured: a
  93k-triangle deform spent 25 of pbrt's 58 ms reading the PLY. Chunks now carry the mesh data
  as buffers: pbrt rebuild 58 -> 34 ms (CPU), commit 89 -> 64 ms (GPU), 5000-cube first render
  249 -> 209 ms. Renders byte-identical to the PLY path (Typhoon, ChunkBuffers).
  Next: blur poses, primvars and curves as buffers; welding the mesh; the view rebind.
- **2026-12-05, welded meshes (SCENEAPI.md step 15).** Face-varying corners share vertices when
  their data is equal: pbrt memory on shaderballs 1055 -> 728 MiB, PLY-mode rebuild 62 -> 43 ms;
  buffer-mode rebuild unchanged (BVH-bound). Undisplaced renders byte-identical.
- **2026-12-05, blur poses, primvars, tubes as buffers (SCENEAPI.md step 16).** No per-geom
  temp files left on the chunked path except splats. Renders pixel-identical to the file path.
  Next: the per-edit view rebind (~8 ms).
- **2026-12-05, view rebind (SCENEAPI.md step 17, patch 109).** 6.3 of its 9.3 ms was RGBFilm
  constructing its pixels on one thread; now in parallel: rebind 3 ms, camera-move commit ~11 ->
  5-6 ms.
- **2026-12-05, splats as buffers (SCENEAPI.md step 18, patch 110).** Time-neutral (1M splats:
  the BVH dominates, ~0.3 s); removes the 236 MB temp file. Buffer hashes cached: moving a 1M
  cloud's describe 53 -> 0.1 ms. Open: pbrt's BVH build over splats.
- **2026-12-05, SAH BVH build scales with threads (SCENEAPI.md step 19, patch 111).** Jens
  chose parallel SAH over HLBVH (hair renders 8-13% slower with HLBVH). Per-node lock and
  atomics removed: 1M splats 0.18 -> 0.075 s, shaderballs 0.42 -> 0.155 s. Open: serial
  flattenBVH (0.05 s on shaderballs) and first split.
- **2026-12-06, flattenBVH in parallel (SCENEAPI.md step 20, patch 112).** 1M splats 0.057 s,
  shaderballs 0.115 s. Chunked top-node passes were slower (dropped). Left: serial top splits
  (~25-40 ms).
- **2026-12-06, layered albedo tables (SCENEAPI.md step 21, patch 113).** 0.64 s per process,
  before any shape: now 0.21 s, on a thread of its own during the world build. Shaderballs world
  0.96 -> 0.29 s with its dome light (first viewport render and every husk render).
- **2026-12-06, primitives in parallel and build-time albedo tables (SCENEAPI.md steps 22-23,
  patches 114-115).** Shaderballs without a dome light 0.30 -> 0.12 s, with one 0.27-0.30 s.
  Next: the dome light's serial setup (~0.15 s).
- **2026-12-06, dome light setup (SCENEAPI.md step 24, patch 116).** Parallel passes, and
  non-area lights finish alongside the shapes: shaderballs with its dome 0.155-0.165 s.
- **2026-12-06, P1 hardening (pbrt patch 122, SCENEAPI.md "P1 hardening").** Hour-long soaks
  through Hydra (`tests/soak/soak.py`: CPU and GPU, child and in-process) found ~27 KB leaked
  per edit and GPU crashes after thousands of renders; fixed (async jobs, GPU events,
  per-render memory, parameter dictionaries, small resource objects). `PunkRayAPI.MemoryFlat`
  keeps the heap floor flat (its windows widened to a fifth of the iterations: whole-MiB
  per-thread blocks made a 10-iteration floor flaky). Live viewport scrub
  `tests/viewport/vp_edits.py`. A GPU reset (amdgpu MES hang) with several HIP jobs at once
  took the desktop session down once: run one GPU job at a time.
- **2026-12-06, P11 light-group AOVs (pbrt patch 123).** Lights, emissive geometry
  (`pbrt:lightGroup`, Karma's lpetag) -> group ids; film AOVs `punkray:lightgroup:<g>[:<cat>]`
  and `punkray:lightgroupOther`, Karma-style LPEs `C.*<L.'g'>`, `C<RD>.*<L.'g'>`. Filed with
  patch 74's per-contribution split, so groups (and a group's categories) sum to the beauty.
  `tests/diagnostics/lightgroup_aovs.py`: groups - beauty 3-4e-4 of peak (half-float EXR),
  categories - group 1e-7, key x2 render = beauty + key (mean 2e-5, 8x8 blocks 1.7e-3), a VDB
  cloud sums too; cpu and cpu-wf. Light groups x categories: any requested pair (no fixed
  set). Not done: OIDN on AOVs (no AOV is denoised yet), memory budget only warns above 4 GB
  of AOV film memory.
- **2026-12-08, P11 follow-up: AOV denoising (pbrt patch 124).** With denoising on, OIDN
  filters every color AOV (light-path, light-group) with the beauty's albedo and normal guides;
  data AOVs stay raw. Fixes the denoised-buffer leak (~25 MB per denoised 1080p render).
  `tests/diagnostics/denoise_aovs.py` on cpu, cpu-wf, gpu (16 vs 512 spp): denoised/noisy RMSE
  0.19-0.37 per AOV, glow 0.77 (beauty guides soften AOV-only edges); groups sum to the
  denoised beauty within 1.6%. Section 4 80/80 + 80/80; Typhoon 34/8/0, 326/328, 2/2/1 as
  before. Punk Ray `6874396`.
- **2026-12-08, P10.0 build timings (pbrt patch 125, log markers only).** Table and conclusions
  in P10 ("P10.0 results"). World build, CPU / GPU: 8M-triangle mesh 0.68 / 2.89 s (HIPRT
  2.13), rock 2.93 / 2.99 s (dicing 2.39 / 2.09), shaderballs 0.14 / 1.48 s (HIPRT 1.00),
  50000 cubes 0.90 / 1.27 s (CPU BVHs 0.42; describe 0.31 on top), hair 0.20 / 0.51, pyro
  0.03 / 0.32, splats 0.01 / 0.37 (GPU: ~0.17 s fixed HIPRT setup). Per prim ~11 µs of
  describe, shapes and primitives. Scripts `tests/perf/`, data `gpu_work/p10_0`.
- **2026-12-08, P10.1 snapshots (pbrt patch 126).** Description-only scene cache: snapshot and
  map, chunk files named by XXH3-128, build-id check. Bit-identical maps (unit test, CPU and GPU;
  the eight P10.0 scenes on CPU); world-ready time unchanged as expected (shaderballs CPU 0.16 s,
  GPU 1.49 s; rock 2.97 s; 8M-triangle mesh 0.69 / 2.90 s). Table in P10 ("P10.1 results").
- **2026-12-08, P10.2 diced meshes and CPU BVHs as products (pbrt patch 127).** Write-through
  bakes, read on snapshot replay; keys by content (+ compiler flavor). World ready, CPU / GPU:
  rock 2.95 -> 0.47 / 2.97 -> 0.79 s, bigmesh 0.68 -> 0.47 / 2.89 -> 2.65 s (HIPRT left),
  shaderballs 0.16 -> 0.13 s; all bit-identical. Deviations and table in P10 ("P10.2 results").
- **2026-12-08, dicing camera, frozen dicing, world-space dicing (pbrt patch 128).**
  `pbrt:dicingCamera` (else `karma:global:dicingcamera`) dices from a chosen camera in the
  viewport and in husk; `pbrt:freezeDicing` keeps the current dicing while tumbling. pbrt dices
  in world space from the dicing camera's position (render origin no longer matters, diced-mesh
  products hit across origins). Husk renders without a dicing camera unchanged (displacement
  scene 99.994% bit-identical to before, the rest < 0.05).
- **2026-12-08, P10.3 HIPRT geometries as products (pbrt patch 129).** HIPRT patch for
  save/load through host memory (and a compaction size fix); `.hiprt` products keyed by inputs,
  HIPRT version and GPU arch; compaction on by default (blobs 39-43% smaller). GPU world ready:
  bigmesh 2.78 -> 1.08 s, shaderballs 1.40 -> 0.76 s, rock 3.11 -> 0.71 s; all bit-identical.
  Table in P10 ("P10.3 results").
- **2026-12-09, P10.4 dome images as products (pbrt patch 130).** `.dome` products (the
  prepared RGB image, working space) skip the EXR decode, scans and conversions; file content
  hashes streamed in blocks. Shaderballs world ready CPU 0.182 -> 0.091 s, wavefront 0.201 ->
  0.096 s, GPU 1.442 -> 0.743 s (all products); bit-identical. Albedo tables: nothing to cache
  (generated at compile time). Table in P10 ("P10.4 results").
- **2026-12-09, P10.5 edits and sharing (pbrt patch 131, test only).** Edits on a mapped
  snapshot (move, remake, refit) render bit-identical to live and leave every baked file's
  bytes alone (`PunkRayAPI.SnapshotEdits`). Two servers share all mapped chunk pages, ~10% of
  RSS (bigmesh 137 of 1410 MB); the rest is private by the P10.2 read-not-map decision.
  Table in P10 ("P10.5 results").
- **2026-12-09, P10.6 delegate product cache (pbrt patch 132).** The delegate passes
  `--product-cache ~/.cache/punkray/products` (`PUNKRAY_PRODUCT_CACHE`, cap
  `PUNKRAY_PRODUCT_CACHE_GB`, default 20 GB, least recently used go first). Husk second
  renders: rock CPU 2.18 -> 1.51 s, GPU first pixel 0.7 -> 0.4 s; identical images. Typhoon
  clean, cold and warm. Table in P10 ("P10.6 results").
- **2026-12-09, P4.0 adaptive sampling estimate (no renderer change).** On the showcase scenes
  at 256-1024 spp, stopping converged pixels saves 0-15% of the time: the cheap pixels converge,
  the expensive ones don't. Pays as a noise target and at 4096 spp. Table in P4 ("P4.0 estimate").
- **2026-12-11, P6a.1 lossless half grids (pbrt patch 149).** Grids the VDB file saved as half
  become NanoVDB int16 grids of half bits (`punkray_vdb2nvdb`), sampled as floats by pbrt's
  nanovdb medium. Pyro grids 49.3 -> 26.7 MB, peak RSS 74 -> 55 MB, same speed, bit-identical
  on CPU and GPU. Loading only the used grids was already the case. Table in P6a ("P6a.1
  results").
- **2026-12-11, P6a.2 quantized grids, opt-in (pbrt patch 150).** `pbrt:volumeQuantize` fp16 or
  fpn (tolerance a fraction of the grid's range, default 0.005); the delegate prints each grid's
  size and error. Pyro: grids 47 -> 25 MB (fp16) or 10 MB (fpn), peak RSS 76 -> 53 or 37 MB,
  error within noise to 1024 spp. Fire on the GPU is 4-5x slower than the CPU, found on the
  way. Table in P6a ("P6a.2 results").
- **2026-12-11, P6.1 fire emission by track length (pbrt patches 151-152).** Fire cells no
  longer force null collisions (majorant floor about 20x the smoke's). Emission is sampled once
  per traversed piece of a fire cell, and NanoVDB lookups go through a ReadAccessor. Pyro fire
  256 spp: CPU 11.65 -> 3.03 s, GPU 54.7 -> 6.83 s, unbiased (mean 0.99995 at 1024 spp). Husk
  example 12.86 -> 5.72 s. Table in P6 ("P6.1 results").
- **2026-12-11, P6.2 fire as a light (pbrt patch 153).** `PunkRayFireLight`: NEE to fire cells
  sampled by escaping power, with MIS against the track-length side; unbiased (test and renders).
  Direct fire light on surfaces: about 5× the efficiency. Full paths in dense smoke: about even
  (the noise there is light scattered by the smoke). Default on (Jens); `pbrt:fireLights` turns
  it off (patch 154). Table in P6 ("P6.2 results").
- **2026-12-11, P6.3 merged track-length emission (pbrt patch 155).** Fire emission is
  evaluated once per run of up to 4 majorant cells (reservoir, unbiased) instead of once per
  cell; one fewer evaluation call site in `SampleT_maj`. 1.10-1.28x at equal noise on four fire
  scenes, CPU and GPU; GPU fire 64 spp 1.67 -> 1.26 s. Ratio tracking for shadow rays was
  already there; decomposition tracking waits for a cloud scene. Table in P6 ("P6.3 results").
- **2026-12-11, P7 light BVH inside instanced and moving emitters (pbrt patch 156).** An
  instanced or moving emissive mesh picked its triangle by power alone; each prototype emitter
  now has its own light BVH, queried in prototype space. Corridor of 100 lamps as an instance:
  rel RMSE 0.308 -> 0.074 (the plain mesh's), 14-18x at equal noise. Fixed an upstream
  allocator alignment bug on the way. Table in P7 ("P7 results").
- **2026-12-12, P7 textured emitters (pbrt patch 157) and the UsdLux check.** Textured
  triangle lights (emission textures, rect-light images) sample by a per-triangle table of their
  texture instead of uniformly by area: 7.7x (ramp) to 47-54x (bright spots, instanced, rect
  image) lower variance at equal spp, means unchanged, CPU = GPU. The UsdLux check found
  nothing to fix: the two differences from Karma (soft cone edge, 200-degree distant light) are
  Karma's. Left in P7: particles as emitters.
- **2026-12-12, P7 particles as emitters (pbrt patches 158-159).** Emissive USD Points are one
  cloud with a light per point (they gave no light before), with per-point colour or temperature
  and motion blur: the same image and noise as emissive spheres, 21% less variance x time and a
  quarter of the memory at 100k. Deforming mesh lights are sampled at the ray's time (small ones
  were up to 14% dark). P7 is done.
- **2026-12-12, P14 path recorder (pbrt patches 160-161).** `"bool punkrayrecordpaths"` writes
  camera paths to a `.prpaths` file from which any light rig can be gathered, coloured media and
  light linking included; CPU, CPU wavefront and GPU. Gathers equal the normal render within noise
  on 9 scenes x 3 modes. 70-130 bytes per path; recording takes about as long as rendering. Table
  in P14 ("P14 results").
- **2026-12-12, path caches from husk (pbrt patch 162).** `pbrt:recordPaths` writes one cache per
  frame from batch renders; a kept world takes a new cache name without a rebuild. Results in P14.
- **2026-12-12, light names in path caches (pbrt patch 163).** Results in P14.
- **2026-12-12, P13 limits per bounce type (pbrt patches 164-167).** Karma's diffuse, reflection,
  refraction, volume and SSS limits, off unless asked for, on the CPU, the wavefront and the GPU, and
  `punkray:limitLoss` for the light they remove. Results in P13.
- **2026-12-13, P8 memory per triangle (pbrt patches 168-170).** Under Embree an 8M-triangle mesh peaks
  at 1462 MB instead of 2551 and starts sooner; images unchanged except pixels where a ray hits an
  edge exactly (P8.1). Results in P8.
- **2026-12-13, CPU wavefront 24-32% less render time (pbrt patches 171-172).** Found while looking at
  its memory: cache conflicts between the queues' arrays, and threads woken for tiny loops. P8.5-P8.6.
- **2026-12-13, P4.0b trial of adaptive sampling at equal time (no renderer change).** Moving samples
  to noisy pixels is worth 1.25-2.1x render time on seven of eight showcase scenes and survives OIDN;
  rock loses. Needs half-buffers, or it darkens skin by 0.6%. Table in P4 ("P4.0b trial").
- **2026-12-14, P4 adaptive sampling (pbrt patch 173).** Off by default. At equal GPU time 1.2-1.5x on
  five of eight showcase scenes, pyro even, hair 1.08x, rock 0.87x; worst areas 1.5-2.1x except
  rock. Costing volume steps and path depth was tried and removed. "P4 results" in P4.
- **2026-12-21, edits on the GPU (pbrt patches 202-205 and the delegate).** Moore Lane
  (13.7M faces, 297,714 instances of 33 prototypes), 960x540. A move took 1 s to stop the old render, 75 ms for
  the scene text, 12 ms to commit and 1.1 s for the first sample, 87% of it ray tracing.
  - Stopping: a wavefront sample was always finished first. Now a stop is seen at every turn of it.
  - Text: 107 MB of world text was joined at every move and not used (chunks carry the world). 1 ms.
  - Tracing: authored instances were custom leaves, each walking pbrt's BVH in software. 174,553
    (prototypes of plain triangles) are HIPRT instances now: 954 -> 515 ms per sample.
  - HIPRT's `fast` builder was not "within noise" here: `balanced` 954 -> 606 ms alone, 356 ms with the
    instances; `quality` no better. Building costs the same (8M triangles: 1.8-1.95 s to commit).
  - Tried and dropped: the other 123,161 instances (alpha leaves) as hardware triangles, going on behind a
    transparent hit: no faster (566 against 575 ms).
  - Picture size: a drag's start and its end each built the world again (2.0-2.3 s; queues made for one size).
    Any size that fits in the queues keeps it now (patch 205): 3.3 -> 0.35 s and 3.3 -> 0.65 s to the picture.
  - Light edits with light groups wrote all 740 shapes' texts (0.66 s, on the CPU too): Hydra syncs every shape
    with `NewRepr` alone, which counted as a change. What is left of one: the 8k sky's light, made again (0.8 s).
  - Edit to picture through punk-serve, GPU: move 2.2 -> 0.8 s, light 3.0 -> 1.4 s (12 light groups: 2.3 -> 1.4 s,
    2.7 -> 2.0 s). The rest of a move is the first sample.
  - What wasn't it: the launches of empty queues (0.7 ms per sample) and the prefetch (2 ms).
