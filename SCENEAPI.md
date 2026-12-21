# SCENEAPI.md: Punk Ray's scene API (PERFPLAN P1.0)

Written 2026-12-03 from the theory thread. Jens answered the open questions the same day
(section 10); the design is ready for a working session to start step 1.

- **Context:** `~/dev/punk-manager/ARCHITECTURE.md` (render servers, runtime format) and
  PERFPLAN P1 (live edits).
- **Rules:** as in CLAUDE.md:
  - builds at no more than -j8 inside the memory cap;
  - no sudo;
  - never install over a `.so` that a running Houdini has loaded.

## 1. Goal

Hosts (HdPunkRay, Punk-Manager's render servers, tests) build and edit Punk Ray's scene through
a C++ API instead of writing pbrt text and PLY files. The API is the foundation for:

- live edits without restarting pbrt (PERFPLAN P1.3–P1.7);
- render servers that link Punk Ray directly (ARCHITECTURE 3.4, PERFPLAN P1.8);
- the runtime format, which is a snapshot of what the API built (PERFPLAN P10);
- deferred procedurals as a shape type (PERFPLAN P12).

**Not in scope here:** the transport between Punk-Manager and its render servers (local socket
vs gRPC). It's decided after the API exists (Jens, 2026-12-03). The API's own serialized form
for the Houdini child process (section 6) is in scope: HdPunkRay needs it.

## 2. How pbrt builds a scene today (what the API plugs into)

```
.pbrt text ──Parser──► ParserTarget = BasicSceneBuilder ──► BasicScene (entities)
   (graphics state: transform stack, attributes,               │ Create* functions
    current material, media, ObjectBegin/End)                  ▼
                                                   runtime objects: textures, materials, lights,
                                                   media, primitives, aggregate / wavefront
                                                   aggregate (CPU BVH or HIPRT), camera, film,
                                                   sampler, integrator
```

- **Entities** (`scene.h`): `ShapeSceneEntity`, `AnimatedShapeSceneEntity`, `LightSceneEntity`,
  `CameraSceneEntity`, `TextureSceneEntity`, `MediumSceneEntity`, materials as `SceneEntity`,
  `InstanceDefinitionSceneEntity`, `InstanceSceneEntity` (with Punk Ray's per-instance
  primvars). Each holds a type name, a `ParameterDictionary` and transforms.
- **Every Punk Ray feature reads its settings through `ParameterDictionary`** in the `Create*`
  functions: about 290 `parameters.Get*` calls across scene, shapes, materials and lights. The
  85 patches added parameters, not new entry points.
- **Meshes** come from `plymesh` (`shapes.cpp`, about line 1580). `TriQuadMesh::ReadPLY(filename)`
  loads the file; everything after it (displacement and dicing, vector and procedural
  displacement, motion poses, per-vertex primvars) works on the `TriQuadMesh`.
- **The persistent session (patch 63)** keeps a built world (`PunkRayCPUWorld`, or the
  wavefront integrator) and rebinds camera/film/sampler. The render origin is fixed to the
  first camera's (`punkrayWorldFromRender`).

**Design consequence:** the API sits at the entity level. It produces the same entities the
parser does, with the same `ParameterDictionary` parameters, and reuses every `Create*`
function unchanged. That makes coverage of all existing features automatic, and makes
bit-identity with the text path a natural test.

## 3. Principles

1. **Two layers.** The API owns a *description* (handles → entities with parameters, plus
   explicit transforms and bindings). `Commit()` turns the description into runtime objects.
   - At first, Commit rebuilds the whole runtime (still much faster than today: no text, no
     PLY files, no parsing).
   - Later phases make Commit incremental per kind of change (PERFPLAN P1.3 lights first). Any
     change kind without an incremental path falls back to a full rebuild: the same fallback
     the persistent session's `declined` gives today.
2. **Parameters stay pbrt's.** `punkray::Params` is a small typed builder that produces a
   `ParsedParameterVector`. Parameter names, types and meanings are exactly those of the `.pbrt`
   format (including every `punkray*` name), so the API needs no per-feature code and the
   format docs remain the reference.
3. **No graphics state.** No transform stack, no "current material", no `AttributeBegin`. Every
   object gets its transform (with motion keys), material, media and attributes explicitly.
   The parser keeps its state machine; the API doesn't need one.
4. **Zero-copy buffers.**
   - Large arrays (P, N, uv, indices, primvars, motion poses, instance transforms) are
     `BufferHandle`s.
   - The host either hands over ownership (`std::shared_ptr<const void>` plus a size, no copy),
     or asks the API to copy.
   - Parameters can reference a buffer, so `plymesh`-style shapes read `TriQuadMesh` data from
     buffers instead of `ReadPLY`.
5. **World-space input, fixed render origin.**
   - Hosts give world-space transforms.
   - The render-from-world transform is chosen once, when the scene is created: the first
     camera's position by default, as in patch 63. It stays fixed, so camera moves don't touch
     any other object.
   - `SetRenderOrigin()` moves it explicitly, which causes a full rebuild. Hosts call it if the
     camera ends up very far from the origin.
6. **Explicit errors.** API calls validate what they can (types, sizes, handle kinds) and return
   errors rather than aborting. pbrt's `ErrorExit` inside the `Create*` functions still exits the
   process at first. That's acceptable for the child process (the host respawns it) and is
   turned into recoverable errors in PERFPLAN P1.8.
7. **Text and API meet at the entities.** The parser keeps using `BasicSceneBuilder`, and the
   API fills a `BasicScene` the same way. Neither goes through the other.
   - `WriteText()` turns the API's description back into `.pbrt` text, via the existing
     `FormattingParserTarget` where possible. That keeps `pbrt:exportPath` and makes any API
     scene debuggable as a file.
   - This replaces PERFPLAN P1.0's earlier wording ("the text parser becomes a client of the
     API"): the same result, with less risk.

## 4. The API (sketch)

File: `src/pbrt/punkrayapi.h` / `.cpp`, namespace `punkray` (decided 2026-12-03). pbrt's own types
are used as `pbrt::` inside it. A sketch to agree on, not final signatures.

```cpp
namespace punkray {

using pbrt::Float; using pbrt::Point3f; using pbrt::RGB; using pbrt::SquareMatrix;
namespace pstd = pbrt::pstd;

// Typed handles: a kind tag + an id. Ids are never reused within a Scene.
template <typename Tag> struct Handle { uint64_t id = 0; explicit operator bool() const; };
using BufferHandle = Handle<struct BufferTag>;     using TextureHandle  = Handle<struct TextureTag>;
using MaterialHandle = Handle<struct MaterialTag>; using MediumHandle   = Handle<struct MediumTag>;
using ShapeHandle = Handle<struct ShapeTag>;       using PrototypeHandle = Handle<struct ProtoTag>;
using InstancesHandle = Handle<struct InstTag>;    using LightHandle    = Handle<struct LightTag>;
using CameraHandle = Handle<struct CameraTag>;

enum class ElemType { Float, Int, Point2, Point3, Vector3, Normal3, Matrix4 };

struct Status { bool ok = true; std::string message; };

// Parameters: same names/types as .pbrt ("float roughness", "rgb reflectance", "texture
// reflectance", "spectrum eta", "string filename", "integer indices", "point3 P", ...).
class Params {
  public:
    Params &Float(std::string_view name, pstd::span<const Float> v);
    Params &Int(std::string_view name, pstd::span<const int> v);
    Params &Bool(std::string_view name, bool v);
    Params &String(std::string_view name, std::string_view v);
    Params &Point3(std::string_view name, pstd::span<const Point3f> v);   // also Point2, Vector3, Normal3
    Params &Rgb(std::string_view name, RGB v);
    Params &Blackbody(std::string_view name, Float kelvin);
    Params &Spectrum(std::string_view name, pstd::span<const Float> lambdaValuePairs);
    Params &NamedSpectrum(std::string_view name, std::string_view spectrumName);
    Params &Texture(std::string_view name, TextureHandle t);
    Params &Buffer(std::string_view name, BufferHandle b);   // "point3 P" etc. from a buffer
};

struct XformKeys {                      // world-from-object; one key = static
    pstd::span<const Float> times;      // shutter-relative, as patch 6's N-key motion
    pstd::span<const SquareMatrix<4>> worldFromObject;
};

struct ShapeBinding {
    MaterialHandle material;            // or none: default material
    std::optional<Params> areaLight;    // "diffuse" area light parameters, emission texture (patch 46)
    MediumHandle inside, outside;
    bool reverseOrientation = false;
    XformKeys xform;                    // ignored for shapes inside a prototype
};

struct SceneOptions {                   // fixed for the Scene's lifetime
    std::string device = "cpu";         // cpu | gpu; integrator choice is a render setting
    int gpuDevice = -1;
    int threads = 0;
    std::string colorSpace = "srgb";    // the ColorSpace directive (ACEScg: patch 36)
    std::optional<Point3f> renderOrigin;  // default: first camera's position at first Commit
};

class Scene {
  public:
    static std::unique_ptr<Scene> Create(const SceneOptions &opts);

    // Buffers
    BufferHandle CreateBuffer(ElemType type, size_t count, std::shared_ptr<const void> data);
    BufferHandle CopyBuffer(ElemType type, size_t count, const void *data);

    // Description objects; type names are pbrt's ("imagemap", "punkraylayered", "plymesh",
    // "trianglemesh", "curve", "punkraysplats", "sphere", "spotlight", "realistic", ...)
    TextureHandle CreateFloatTexture(std::string_view type, Params p);
    TextureHandle CreateSpectrumTexture(std::string_view type, Params p);
    MaterialHandle CreateMaterial(std::string_view type, Params p);
    MediumHandle CreateMedium(std::string_view type, Params p, XformKeys xform);
    ShapeHandle CreateShape(std::string_view type, Params p, ShapeBinding b);
    PrototypeHandle CreatePrototype(pstd::span<const ShapeHandle> shapes,
                                    pstd::span<const LightHandle> lights = {});  // patch 47
    InstancesHandle CreateInstances(PrototypeHandle proto,
                                    BufferHandle worldFromInstance,   // Matrix4 per instance (x keys)
                                    pstd::span<const Float> keyTimes = {},
                                    Params perInstance = {});         // punkray instance primvars (patch 48)
    LightHandle CreateLight(std::string_view type, Params p, XformKeys xform, MediumHandle m = {});
    CameraHandle CreateCamera(std::string_view type, Params p, XformKeys xform, MediumHandle m = {});

    // Render-level settings (the header part of a .pbrt file)
    void SetFilm(std::string_view type, Params p);        // AOVs, sensor, film stock, limits, ...
    void SetSampler(std::string_view type, Params p);
    void SetFilter(std::string_view type, Params p);
    void SetIntegrator(std::string_view type, Params p);
    void SetAccelerator(std::string_view type, Params p);
    void SetCamera(CameraHandle c);                       // the active camera
    void SetOption(std::string_view name, std::string_view value);

    // Edits: change the description; nothing is rebuilt until Commit
    Status SetParams(/* any handle */ auto h, Params p, bool replace = false);  // merge or replace
    Status SetTransform(/* shape, light, camera, medium */ auto h, XformKeys xform);
    Status SetBinding(ShapeHandle s, ShapeBinding b);
    Status SetInstances(InstancesHandle i, BufferHandle worldFromInstance, Params perInstance = {});
    Status UpdateBuffer(BufferHandle b, std::shared_ptr<const void> data, size_t count);
    Status Delete(/* any handle */ auto h);
    Status SetRenderOrigin(Point3f p);

    // Build or update runtime objects from the description.
    struct CommitReport { bool fullRebuild; std::vector<std::string> rebuilt; double seconds; };
    Status Commit(CommitReport *report = nullptr);

    // Rendering (one render at a time per Scene)
    Status Render(ImageSink *sink);   // returns at once; progress and pixels go to the sink
    void Stop();                      // per tile (CPU) / per pass (wavefront), as patch 63
    Status Wait();

    // Debug and P10
    Status WriteText(std::ostream &os) const;   // .pbrt text of the description (pbrt:exportPath)
    Status Snapshot(const std::string &dir) const;   // P10, later
};

// Where pixels go. The display-server (tev protocol) client is one implementation (the child
// process today); an in-process sink writes into the host's buffers (render servers).
class ImageSink {
  public:
    virtual ~ImageSink();
    virtual void Begin(const FilmLayout &layout) = 0;       // resolution, channels/AOVs
    virtual void Tile(const ImageTile &tile) = 0;           // a region of channels, thread-safe
    virtual void Progress(const RenderProgress &p) = 0;     // stage, spp, stats (patch 69)
    virtual void Message(LogLevel level, std::string_view text) = 0;   // warnings (patch 70)
    virtual void End(Status status) = 0;
};

}  // namespace punkray
```

**Notes on the sketch:**
- `CreateShape("plymesh", params.Buffer("point3 P", pb).Buffer("integer indices", ib)...)`
  stands for the `TriQuadMesh` source. The `plymesh` creation code gets one change: a mesh source
  that is either `ReadPLY(filename)` or the buffers. Everything after that is untouched:
  displacement, dicing, poses, primvars.
- Motion poses (patches 5, 42) are buffers per pose (`"point3 P"` per time key). Their parameter
  names follow how the PLY poses are passed today (check the delegate's `motion` PLYs and the
  `plymesh` pose parameters).
- Light linking and shadow linking (patches 9, 31) are already parameters (`punkraylinks`,
  `punkraylightlink`, `punkrayshadowlink`), so they ride in `Params`.
- Shapes used directly (not in a prototype) are what the parser makes outside `ObjectBegin`.
  Prototypes and instances map to `InstanceDefinitionSceneEntity` and `InstanceSceneEntity`.
- **ParameterDictionary's color space.** Parameters are interpreted in the color space that
  applies to them (`ColorSpace` directive or SceneOptions). The API passes it exactly as the
  builder does, so `rgb` values mean the same in both paths.

## 5. Commit, edits and threading

- **Description edits** are cheap and only mark handles dirty, with a change kind: params,
  transform, binding, buffer, created, deleted.
- **`Commit()`** works out what to rebuild:
  - **Stage 1 (P1.0):** anything dirty → build a fresh `BasicScene` from the whole description
    and run the existing build path (CPU: `PunkRayBuildCPUWorld`; wavefront/GPU: the integrator
    with its aggregate). Camera/film/sampler-only changes use patch 63's rebind, as today. This
    already removes text and PLY files; P1.1 (freeable worlds) makes the old runtime free
    cleanly.
  - **Later (P1.3–P1.7):** per change kind, an incremental path (lights → light list, sampler
    and linking masks; materials → handle swap; transforms → top-level rebuild; buffers →
    prototype rebuild). A dependency map (shape → material → textures, area light → shape,
    instances → prototype) tells Commit what an edit reaches. A change kind without an
    incremental path → full rebuild.
  - `CommitReport` says what was rebuilt and how long it took. Tests and the live stats (L11.1)
    use it.
- **Threading:** API calls come from one host thread (Hydra's sync, or the server's command
  loop).
  - `Commit()` while a render runs stops it first (`Stop()` is fast: 0.07 s CPU, 0.11 s GPU),
    updates, and the host calls `Render()` again.
  - Double-buffered updates (keep rendering the old scene while building the new one) come
    later, if P0's numbers ask for them.
- **Memory:** buffers are reference-counted. A runtime object that needs a buffer after Commit
  (a triangle mesh's vertex data) shares it rather than copying, where pbrt's data layout
  allows. Otherwise the buffer is copied into the world's arena (P1.1) and released when the
  description no longer references it.

## 6. HdPunkRay on the API (PERFPLAN P1.2)

- Every `HdPunkRay*::Write(std::ostream &)` (meshes, curves, points, splats, implicits, volumes,
  lights, camera, materials) becomes `Emit(punkray::Scene &)`. It makes the same calls with the same
  parameters, plus `SetParams`/`SetTransform` for the dirty bits Hydra reports.
  `HdPunkRay_WritePlyFile` becomes `CreateBuffer`.
- **Two transports, one code path.** The delegate talks to a `punkray::Scene` interface:
  - **Direct:** the real `punkray::Scene`, linked in. Used by render servers (P1.8) and by
    tests.
  - **Serialized:** a client stub that encodes each call as a binary record over the existing
    socket to the `punkray --serve` child. Big buffers go as `memfd` file descriptors passed with
    `SCM_RIGHTS` (zero-copy, the child maps them). A server stub in the child decodes the
    records and calls the real API.
  - The record format is private to Punk Ray (versioned, same build on both sides; the child
    refuses a version mismatch). No gRPC or flatbuffers needed: the format is just call
    records.
- **Text path during the transition.** Keep the text writer until the parity tests (section 8)
  pass on every test scene, then remove it. `pbrt:exportPath` uses `WriteText()` from then on.
- **What goes away:** writing scene text and PLY files on every render, patch 63's `WorldKey`
  text diff, and the temp-file churn. Hydra's dirty bits say what changed.

## 7. Coverage checklist

Each item must be reachable through the API, checked with a test scene. Most are parameters and
come for free (principle 2). The items that need API structure are in bold.

- Film: depth, prim/instance ids, alpha (patches 2–4); first-hit, diagnostic and light-path
  AOVs (72–74); sensors and film stock (37, 59, 60); limits and checkpoints (85); OIDN (56).
- **Motion:** deformation poses (5, 42), N-key transforms (6), transform decomposition with
  reflections (7), shutter.
- Lights: USD shaping (8), linking and shadow linking (9, 31), distant angle and emitter
  behaviour (10), spectral lights and tint (37, 84), IES (delegate side), image illuminants (79),
  point-light paths (82), **instanced and moving emitters in prototypes (47)**, **area lights
  with emission textures (46)**.
- Materials: punkraylayered and its lobes (12, 15, 16, 18, 19, 22, 28, 33, 34, 45), dielectric
  extras (13, 17, 21, 29, 30), EON and Burley diffuse (20, 33), IR reflectance (38), hair
  (83), nested dielectric priority (75), subsurface (23, 25).
- Geometry: **displacement, scalar, vector and procedural (39–42)**; **per-vertex, per-shape
  and per-instance primvars (43, 44, 48)**; terminator lift (26); thin walls (27); splats (57);
  curves; implicit and subdiv (delegate side).
- Volumes: **NanoVDB media with pyro and fire parameters (35)**, `MediumInterface` bindings.
- Camera: realistic lens files (58), bake cameras (76–78).
- Textures: point reads and VDB sampling (80, 81), `op:` COP images (delegate side), MaterialX
  graphs (delegate side, compiled to pbrt textures and materials as today).
- Options: colour space and ACEScg (36), GPU device and settings (50–55), wavefront parity
  (49).

## 8. Tests

- **Parity:** a test target `punkray_api_test` (googletest, as pbrt's tests) builds each test
  scene twice: from its `.pbrt` file through the parser, and through the API (by a small
  converter from parsed entities to API calls, so every scene in the test set is covered without
  hand-writing each). Then it compares the images:
  - CPU volpath and BDPT: bit-identical;
  - wavefront CPU and GPU: within L4 B's tolerance.
- **WriteText round trip:** API scene → `WriteText` → parse → render, identical to the API
  render.
- **Buffers:** an adopted buffer isn't copied (pointer identity in a debug check); a deleted
  shape releases its buffers (use counts); RSS flat over 100 create/delete cycles.
- **Errors:** wrong handle kind, wrong buffer size, unknown type name → `Status` errors, no
  crash.
- **Delegate (after P1.2):** section 4's 80 renders through the serialized API, equal to the text
  path; the Houdini live tests (picks 7/7, live COP edits, camera orbit timings vs patch 63's
  0.18 s).

## 9. Steps and estimate

| Step | What | Estimate |
|---|---|---|
| 1 | `punkrayapi.h/.cpp`: Params, handles, buffers, description store, Commit as full rebuild (CPU, wavefront, GPU), `plymesh` mesh source from buffers, ImageSink with the existing display client | 3–4 days |
| 2 | Parity test target with the entity-to-API converter; WriteText; `punkray --to-api-trace` (trace, `--replay`) | 2–3 days |
| 3 | Serialized transport (client and server stubs, memfd buffers), `punkray --serve --api`, record-stream capture (`PUNKRAY_API_CAPTURE`) and replay | 2–3 days |
| 4 | HdPunkRay emits through the API (both transports); parity on section 4; text writer removed | 3–5 days |

**Total about 2–2.5 weeks** (step 2 grew by a day for the trace tool), matching PERFPLAN P1.0 + P1.2. After step 4, P1.1 (freeable
worlds) and P1.3 (incremental light edits) start.

## 10. Decisions (Jens, 2026-12-03)

1. **Namespace:** `punkray` (not `pbrt::api`).
2. **Internal and free to change** until P10 (runtime format) has settled the data layout. No
   stability promises, no external users. The serialized form (section 6) is versioned and
   both sides are always the same build.
3. **Render origin:** fixed at the first camera's position (as patch 63). `SetRenderOrigin()`
   moves it explicitly, with a full rebuild.
4. **Debugging tool: yes.** `punkray --to-api-trace scene.pbrt` converts a parsed `.pbrt`
   file into the API calls that would build it, and can:
   - print them as a readable trace (one call per line, buffers summarised by type, count
     and hash);
   - replay them into a `punkray::Scene` and render (`--replay`);
   - write the serialized record stream (section 6) to a file, so a delegate session can be
     captured and replayed offline (`PUNKRAY_API_CAPTURE=<file>` on the delegate side writes
     the same stream).

   It shares its converter with the parity tests (section 8), so it's built in step 2.

## 11. Progress

(Working sessions: log each step here with commit hashes and test results.)

### Step 1 (2026-12-03): pbrt patch 86

`src/pbrt/punkrayapi.h/.cpp` (namespace `punkray`), `punkrayapi_test.cpp` in `pbrt_test`.
Commits: pbrt fork `6954e8a` (patch 86); Punk Ray `f51884e` (patches; local, not pushed).

**Done:**
- `Params` (pbrt types and names; `Texture`, `Materials` and `Buffer` take handles), typed
  handles (ids never reused, kind checked at run time), `CreateBuffer` (adopts a
  `shared_ptr`) / `CopyBuffer`, the description store, every `Create*`/`Set*`/`Delete`
  of section 4, `Status` errors and `LastError()` for the `Create*` calls.
- `Commit()`: validates the whole description (deleted or wrong-kind references, key counts,
  instance buffer sizes) and returns errors before building; then a full rebuild (CPU world,
  or the wavefront integrator on CPU and GPU), or patch 63's rebind when only the active
  camera, film, sampler or filter changed (`CommitReport` says which). Integrator,
  accelerator and `SetOption` changes rebuild, as the serve loop does.
- `plymesh` from buffers; `ParsedParameter::SetBuffer` makes any numeric array parameter
  readable from a buffer, so `trianglemesh`, curves etc. take buffers too (they copy, as
  pbrt's layout needs).
- `Render(ImageSink *)` / `Stop()` / `Wait()`; `DisplayServerSink` wraps the existing
  display client.

**Choices against the sketch (to agree on):**
- `XformKeys` owns its keys (vectors, not spans): the description stores them.
- `CreatePrototype` takes shapes only. Emitters in prototypes are shapes with an area light
  (patch 47); pbrt has no instanced point/spot lights, so the `lights` argument went.
- A prototype's shapes keep their transform (prototype from object, as the parser's
  ObjectBegin keeps the CTM) instead of ignoring it.
- Keys: 2 → pbrt's `AnimatedTransform` (shapes, instances, cameras, lights, media,
  textures); more → N-key motion (patch 6), shapes and instances only. A top-level shape with
  more than two keys becomes a one-shape definition plus an instance.
- Instances: `punkrayinstanceid` per instance (or one for all); `punkraylinks` is shared by
  one `CreateInstances` call (hosts group instances by light-link categories);
  `punkrayinstanceprimvarvalues` per instance or shared.
- Matrices are pbrt `SquareMatrix<4>` (M p, translation in the last column), turned into
  `Transform`s as the Transform directive does: the same numbers give the same bits as text.
- `ImageSink` has no `Tile()` yet: in this step pixels still go over the display
  connection. The in-process sink comes with the render servers (P1.8).
- `WriteText()` / `Snapshot()` are not declared yet (step 2 / P10).
- plymesh buffer parameters: `"point3 P"`, `"integer indices"`, `"integer quadindices"`,
  `"normal N"`, `"point2 uv"`, `"integer faceIndices"`; deformation poses `"point3
  punkraymotionP"` (poses 1..N-1, one after another) and optional `"normal
  punkraymotionN"`, with `"float motiontimes"` as before; per-vertex primvar values `"float
  punkrayprimvar:<name>"` in place of the file in `"string punkrayprimvars"`.

**Known limits (as planned):** a full rebuild retires the old world without freeing it
(P1.1); pbrt's `ErrorExit` inside `Create*` (unknown type names, bad PLY) still exits the
process (P1.8). One `Scene` per process: pbrt's `Options` and the render origin are global.

**For step 2:** the parity converter must give cameras the builder's exact world-from-camera.
The API inverts nothing for shapes, instances, lights, media and textures, but a camera
given as world-from-camera has its inverse recomputed: bit-identical when the inverse is
exact (axis-aligned cameras, as in the step 1 test), maybe not otherwise.

**Tests:**
- `pbrt_test --test-filter 'PunkRayAPI*'`: buffer-backed parameters, errors (wrong handle
  kinds, buffer sizes, key counts), buffer adoption (pointer identity) and use counts
  (released after the build, and when deleted), and parity: a scene with a plymesh (PLY
  file vs buffers), an emitting sphere, two instances and a dome, rendered from text and
  through the API, bit-identical on CPU volpath, CPU wavefront and the GPU (HIP, `pbrt_test --gpu`, gfx1151). A
  moved mesh (x -1 → -0.99) fails it (149 values differ), so the check has teeth. Then a
  camera move rebinds ("view") and a material edit rebuilds ("world").
- Text path unchanged: the 80 scenes of `gpu_work/scenes.txt` rendered by a build of the
  previous fork commit (`f1f1a05`) and this one, 4 spp: 80/80 bit-identical with volpath,
  80/80 with `--wavefront`, and 80/80 with `punkray-hip --gpu` (HIP, gfx1151; both
  binaries built the same way, 2026-12-04).

### Step 2 (2026-12-04): pbrt patch 87

`src/pbrt/punkraytrace.h/.cpp` (the converter), `Scene::WriteText`, `punkray --to-api-trace`
(`--replay`), a recording mode in `BasicScene`, tests in `punkrayapi_test.cpp`.
Commits: pbrt fork `cb8c62b` (patch 87); Punk Ray `5c2a18e` (patches).

**Done:**
- **Recording parse:** `BasicScene` gets an optional `PunkRayRecord`. With it set, the
  `Add*` calls store the entities in order and build nothing; the builder attaches its exact
  transforms (both CTMs, the transform times, and patch 6's N keys for instances) to each
  entity. `Option` directives are recorded too. Without a record nothing changes (text path
  checked bit-identical, below).
- **Converter** (`RecordFiles`/`RecordString`, `ConvertRecord`): recorded entities → API
  calls in dependency order (options, settings, media, camera, textures, named materials,
  lights, prototypes, shapes, animated shapes, instances). Parameters go across in pbrt's
  lookup order (dictionaries store them reversed, attributes after). Names become handles:
  textures, named materials (also inside `mix`'s `"materials"`), media, and
  `punkrayltexture` (new `Params::TextureString`). Anonymous materials are created on first
  use: each imported file's builder adds a default material that nothing may use.
  Consecutive instance uses that share a definition, key count and links become one
  `CreateInstances` call (ids, links, primvars). Empty object definitions are skipped.
- **Trace:** `punkray --to-api-trace scene.pbrt` prints one call per line (`tex#2 =
  CreateSpectrumTexture("checkerboard", ...)`), buffers as `CopyBuffer(Matrix4, n, hash
  <FNV-1a>)`, and call/shape/instance/buffer counts on stderr (not with `--quiet`).
  `--replay` builds the `punkray::Scene` and renders it with the usual output options
  (`--outfile`, `--spp`, `--gpu`, `--wavefront`...).
- **`Scene::WriteText(std::ostream &)`:** the description as `.pbrt` text: color space,
  options, one `TransformTimes`, the settings, media (options block), the camera with its
  medium, then textures, named materials, lights, prototypes as `ObjectBegin`, shapes, N-key
  shapes as one-shape objects, and instance uses (per-instance values as `Attribute
  "shape"`). Handles are named `tex3`, `mtl5`...; graphics state is reset after the camera
  (pbrt keeps `MediumInterface` across `WorldBegin`).
- **API addition:** `XformKeys::objectFromWorld`, optional exact inverses (not needed after
  all; see below).

**Finding for step 4 (corrected in step 3):** the first version of this log said cameras
need their exact inverse for bit parity. That was wrong: the mutation behind it
(`if (false && camera)`) handed the camera its camera-from-world as world-from-camera, a
wrong camera, not a missing inverse. Dropping only the inverse leaves scenes A and B and all
80 test scenes bit-identical (step 3). What reaches the image is the camera's forward
matrix (world-from-camera); see step 3's note for step 4.

**Limits:**
- A texture name used as both a float and a spectrum texture is an error (the API has one
  handle namespace).
- One color space per scene: a scene whose entities use several is an error.
- `mix` hashes material addresses to choose, so it isn't bit-reproducible even text vs text;
  the tests define a mix but render other materials.
- `WriteText` writes the camera as camera-from-world: a rotated camera's world-from-camera
  comes back recomputed after a round trip (so the round-trip test uses scene B, translated
  camera).
- `TransformTimes` is one per scene (pbrt's is global in the options block): all 2-key
  transforms share the first one's times.
- Not done: BDPT parity (only volpath and wavefront tested); the record stream is step 3.
- Found, pre-existing, not fixed: `coateddiffuse` with a 3D `checkerboard` float texture as
  `roughness` fails pbrt's NaN pdf check in `DielectricBxDF::Sample_f` (text path too).

**Tests:**
- `pbrt_test --test-filter 'PunkRayAPI*'`: 6/6 on CPU and on the GPU (`build/pbrt-hip`,
  `--gpu`). New: `ConvertedScenes` renders two scenes from text and through the converter,
  volpath and wavefront, bit-identical. Scene A: rotated `LookAt` camera, infinite and spot
  lights, a spectrum and a 3D float checkerboard (rotated, scaled), named and anonymous
  materials, `ReverseOrientation`, an `Option`. Scene B: a camera medium, a medium interface
  sphere, a 2-key moving sphere, an object with an emitter, instances with an id and links,
  2-key and 3-key (N-key) motion; plus the WriteText round trip, identical to the API render.
  `ConvertErrors`: a float/spectrum name clash. Mutations caught: a wrong camera matrix (745
  and 1131 values), no shape `MediumInterface` in WriteText (159 and 102).
- Full CPU `pbrt_test`: 452/452.
- `--replay` vs text, the 80 scenes of `gpu_work/scenes.txt`, 4 spp: 80/80 bit-identical on
  CPU volpath, 80/80 on CPU `--wavefront`, 80/80 with `punkray-hip --gpu` (HIP, gfx1151).
- Text path unchanged: the new build's text renders equal step 1's (0/80 differ, volpath
  and wavefront).

### Step 3 (2026-12-04): pbrt patch 88

`src/pbrt/punkrayremote.h/.cpp`, `SceneInterface` in `punkrayapi.h`, `punkray --serve
--api`, `--api-stream`, stream files for `--replay` and `--to-api-trace`, tests in
`punkrayapi_test.cpp`. Commits: pbrt fork `5c85f6f` (patch 88); Punk Ray `928ea05`
(patches).

**Done:**
- **`SceneInterface`:** the calls as an abstract class. `Scene` (in-process) and
  `RemoteScene` (serialized) derive from it; the converter emits into either. The delegate
  writes its `Emit` code once (section 6's "two transports, one code path").
- **Record format** (private, versioned): a stream header (magic `PRAYAPI`,
  `kApiStreamVersion`, `sizeof(Float)`), then records (`u64` payload bytes, `u32` op, `u32`
  descriptor count, payload; native byte order). A version or Float-size mismatch is refused
  with an error.
- **`RemoteScene`** (client stub): `Connect(socket, SceneOptions)` sends the header and a
  hello and waits for the server's Scene. Handles are allocated by the client, so `Create*`
  calls don't wait. An error found by the server in a call without a reply is returned by the
  next `Commit` (which then builds nothing). `Commit`, `WriteText` and the hello are round
  trips; the render's sink events come back as replies and reach the host's `ImageSink` on
  the client's reader thread. `Stop` is a record (the server reads while rendering).
- **Buffers:** at least `RemoteOptions::fdThreshold` (64 KiB) bytes go as sealed memfds
  (`SCM_RIGHTS`); the server maps them and adopts the mapping (no copy). Smaller buffers are
  inline; the server adopts the record's own memory (data 16-byte aligned in the payload).
  The client copies once into the memfd.
- **`ServeApi`** (server stub): decodes records into a `Scene`, mapping client ids to handles.
  `punkray --serve --api` serves on stdin (a socket), with the warm-spare start of `--serve`;
  pixels go to the Render record's display server, or `--display-server`'s.
- **Stream files (`.prapi`):** the same records, buffers inline.
  - `PUNKRAY_API_CAPTURE=<file>` (or `RemoteOptions::capturePath`) makes a `RemoteScene`
    also write everything it sends.
  - `punkray --to-api-trace --api-stream <file> scene.pbrt` writes the converter's calls
    plus a Commit and a Render (with `--replay`, then renders that file).
  - `punkray --replay <file.prapi>` renders a stream (each Render record to the end).
  - `punkray --to-api-trace <file.prapi>` prints it (`MakeTraceScene`, a `SceneInterface`
    that prints each call and passes it on).
- **Fix (step 2):** the converter's trace hashed buffer *pointers*: `Hash(Matrix4 *, n)`
  found `pbrt::Hash` (variadic, hashes its arguments) by argument-dependent lookup. Hashes now
  cover the data and print all 64 bits.

**Correction (step 2's camera finding):** cameras don't need exact inverses; the step 2
mutation was a wrong camera, not a dropped inverse. Checked: the converter without camera
inverses, 80 scenes through `--replay`, 80/80 bit-identical (CPU volpath). What does reach the
image is the forward matrix: the WriteText round trip of scene A's rotated camera (written as
camera-from-world, recomputed by the parser) differs in 697 values.

**For step 4:** the text path's camera is `Transform` of the delegate's `view * flip`
(camera-from-world, printed), inverted by the parser. For bit parity with it, the delegate
must hand the API that same inversion's result. Simplest: let `CreateCamera` take
camera-from-world keys (`objectFromWorld` only) and invert as the parser does. Otherwise
expect small camera differences between the two paths (not an error, but parity tests
would need a tolerance for cameras).

**Limits:**
- The delegate doesn't link pbrt. `RemoteScene` and `Params` are in libpbrt and use pbrt's
  vector types, so step 4 must build them into the delegate: split `Params` and the record
  code out of `punkrayapi.cpp` into a small library that needs only pbrt's headers.
- `CreateBuffer` copies once into the memfd. Zero copy would need the host to write into
  memory the API allocates (`AllocateBuffer`); not needed until profiles say so.
- `Create*` on a `RemoteScene` never returns a null handle for a server-side error (it
  doesn't know yet); `LastError()` covers only the connection.
- pbrt's `ErrorExit` inside a server call still ends the server; the client sees "the server
  closed the connection" (P1.8).
- Replaying a captured interactive session renders every Render record to the end (renders
  a live session stopped are replayed in full).

**Tests:**
- `pbrt_test --test-filter 'PunkRayAPI*'`: 8/8 on CPU and on the GPU (`build/pbrt-hip`,
  `--gpu`). New:
  - `RemoteScenes`: scenes A and B converted into a `RemoteScene` over a socket pair, served
    by `ServeApi` in a thread. Bit-identical to the text render on volpath and wavefront,
    with every buffer as a memfd and with all inline. The sink hears Begin and End;
    `WriteText` answers. The capture file replays to the same image.
  - `RemoteErrors`: a bad handle comes back from `Commit`; Render before a good Commit ends
    with an error at the sink; streams with another version, cut inside a record, or not a
    stream at all are refused; a server that can't create the Scene fails `Connect`.
- Full CPU `pbrt_test`: 454/454.
- The 80 scenes of `gpu_work/scenes.txt`, 4 spp, text vs `--to-api-trace --api-stream
  <file> --replay` (convert, write the stream, replay the file): 80/80 bit-identical on
  CPU volpath, 80/80 on CPU `--wavefront`, 80/80 with `punkray-hip --gpu` (all exit 0; the 80 streams are 1.3 MB).
- `punkray --serve --api` as a process, fed scene B's stream from a Python socket client:
  hello, commit, render events, clean exit at EOF, image bit-identical to the text render.

### Step 4 plan (2026-12-04)

Step 4 is big, so it goes in three parts, each committed on its own:

- **4a (pbrt patch 89): a client library without pbrt.** The delegate doesn't link pbrt, so
  the API's host side moves into `punkrayclient.h/.cpp`: the calls (`SceneInterface`),
  `Params`, handles, value types and `RemoteScene`, needing only the C++ standard library
  and POSIX. Also: cameras as camera-from-world keys, and `Params::Parse` for the
  parameter lists the delegate already builds as text.
- **4b: the delegate emits through the API**, behind a switch (`PUNKRAY_SCENE_API=1`), with
  the text writer still the default. Each prim's `Write` gets an `Emit` that makes the same
  calls with the same numbers: parameter text the delegate builds today is read by
  `Params::Parse` (the parser's number reading, so the bits match), PLY files become
  buffers, and handles are kept per prim so an unchanged prim isn't sent again. The session
  runs `punkray --serve --api`.
- **4c: parity, then the switch.** Section 4's 80 renders, text path vs API path,
  bit-identical; the Houdini live tests. Then the API path becomes the default and the text
  writer goes (`pbrt:exportPath` uses `WriteText`). Removing the text writer is Jens's call.

### Step 4a (2026-12-04): pbrt patch 89

`src/pbrt/punkrayclient.h/.cpp` (new), `punkrayrecord.h` (new, private), `punkrayapi.h/.cpp`,
`punkrayremote.h/.cpp`, `punkraytrace.h/.cpp`, CMake target `punkray_client`, tests in
`punkrayapi_test.cpp`. Commits: pbrt fork `0f35c43` (patch 89); Punk Ray `807f89f` (patches), pushed.

**Done:**
- **The split.** `punkrayclient.h` holds what a host needs: `SceneInterface`, `Params`,
  handles, `XformKeys`, `ShapeBinding`, `SceneOptions`, `ImageSink`, `RemoteScene`,
  `MakeTraceScene`. Its value types (`Point3f`, `Normal3f`, `RGB`, `Matrix4`, `Span`, ...)
  have pbrt's layouts but no pbrt code; `punkrayapi.h` adds the in-process `Scene` and
  converters (`ToPbrt`, `FromPbrt`, `ApiSpan`). The record code shared by client and server
  is in the private `punkrayrecord.h`; `punkrayremote.h` keeps only the server (`ServeApi`).
  The CMake target `punkray_client` builds `punkrayclient.cpp` without pbrt's definitions or
  libraries, so a stray pbrt dependency breaks the build. Checked as well by compiling it in
  a directory holding only its two headers: no warnings with `-Wall -Wextra`, no pbrt symbols.
- **Cameras as camera-from-world** (`XformKeys::FromObjectFromWorld`). The Scene inverts such
  keys as the parser inverts a `Transform [...]` CTM, so a host passing the numbers it would
  have printed gets the parser's camera to the bit. The two inversion orders really differ:
  for a LookAt camera printed with `%.9g`, `Transpose(Inverse(C^T))` and `Inverse(C)` differ in
  all nine rotation elements.
- **`Params::Parse`** reads a .pbrt parameter list as the parser does: quoted strings with
  escapes, `[...]` lists, comments, quoted "true" kept as a string. Numbers are read as
  `parseFloat` reads them: integers through a `long`; other numbers correctly rounded straight to
  Float (double-conversion's `StringToFloat`, here `std::from_chars`), never through double.
  Texture names resolve through a callback. `ParseFloats` does the same for a bare list (a
  `Transform`). Also new: `Params::Remove`, `GetString`.
- The converter still passes cameras as an exact pair (world-from-camera and its inverse):
  a LookAt or Rotate CTM carries an analytic inverse that inverting its matrix wouldn't give.
- Trace floats print as the shortest text that reads back (`TraceFloat`; was pbrt's `%f`,
  the same digits).

**Finding:** images often can't show ulp-level camera differences. Patching the inversion to
`Inverse(C)` left the test image (sphere, ground, dome, sun or point light) bit-identical; even
moving one rotation element by 3e-5 changed nothing (pbrt re-projects sphere hits; flat lit
regions are constant). So the new test compares the camera's transforms themselves
(`Scene::CameraTransformString`). With that check, the mutation fails. Not
`CameraTransform::ToString`: `AnimatedTransform` leaves `hasRotation` uninitialized for static
transforms, which made the GPU run "differ".

**Tests:**
- `pbrt_test --test-filter 'PunkRayAPI*'`: 10/10 on CPU and on the GPU (`build/pbrt-hip`,
  `--gpu`). New:
  - `HostText`: a scene as a host writes it (`Transform [...]` camera printed with `%.9g`,
    parameter lists as text, comments) against the same numbers through `Params::Parse`,
    `ParseFloats` and camera-from-world keys. The camera transform equals the parser's, the
    image is bit-identical, and the WriteText round trip renders the same.
  - `ParamsParse`: strings, escapes, quoted bools, integers, floats at the edges of the
    range, textures through the callback; malformed lists fail and leave `Params` unchanged.
- Full CPU `pbrt_test`: 456/456.
- The 80 scenes, text vs `--to-api-trace --api-stream <file> --replay`: 80/80
  bit-identical on CPU volpath, CPU `--wavefront` and `punkray-hip --gpu` (all exit 0).

### Step 4b (2026-12-04): pbrt patch 90, delegate behind `PUNKRAY_SCENE_API=1`

pbrt: `src/pbrt/punkraybuilder.h/.cpp` (new, in `punkray_client`), `punkraytext.h` (new,
private), `punkrayclient.h/.cpp`, `parser.cpp`, `cmd/punkray_textclient.cpp` (new), tests in
`punkrayapi_test.cpp`. Delegate: `session.h/.cpp`, `renderDelegate.cpp`, `CMakeLists.txt`.
Commits: pbrt fork `3693689` (patch 90); Punk Ray `9c7a7be`, pushed.

**Deviation from the plan (agreed by Jens, 2026-12-04).** Section 6 and the 4b plan have each
prim's `Write` get an `Emit`. 4b instead reads the delegate's finished scene text on the
host side: `punkray::SceneBuilder` keeps pbrt's graphics state and turns the directives into
the same `SceneInterface` calls the step 2 converter makes. That gives the API path with no
change to any prim's code, and parity is easy to check (same text in, same calls out). What
it does not give yet: PLY files are still written and read by pbrt (`plymesh` shapes, not
buffers); no per-prim handles or dirty bits (a world edit sends the whole scene to a new
process, as the text path does). The per-prim `Emit` can replace the text one prim type at a
time later, with SceneBuilder as the reference.

**Done:**
- **SceneBuilder.** Attribute scopes, CTM (start/end keys), materials (anonymous ones made on
  first use), named materials, textures (float/spectrum namespaces), media, area lights,
  `Attribute` defaults, object definitions and instances. Consecutive `ObjectInstance`s with
  the same layout become one `CopyBuffer` + `CreateInstances` (with `punkrayinstanceid`,
  `punkraylinks`, primvars and N-key motion), as the converter groups them. Its trace equals
  the converter's for the same text (`BuilderMatchesConverter`).
- **Exact transforms.** Products use pbrt's compensated inner product with explicit FMAs, so
  the bits don't depend on how the compiler contracts. Translate and Scale are exact. Rotate
  uses pbrt's formula: bit-exact about the coordinate axes (all the delegate writes); about
  other axes pbrt's own bits depend on its compiler (GCC `-O3 -march=native` contracts, the
  HIP build uses `-ffp-contract=off`).
- **Not supported (errors):** `LookAt`, `Include`, `Import`, `CoordinateSystem`,
  `CoordSysTransform`, `TransformBegin/End`, a camera CTM made of anything but
  `Transform`/`ConcatTransform`/`Identity`, and a second color space. The delegate writes
  none of these.
- **TextScene.** The first `Update` sends all of the text. Later ones send only the view
  (lines before `WorldBegin` other than `Integrator`, `Accelerator`, `Option`, `ColorSpace`)
  while the rest is byte-identical, so a camera move commits as a view rebind (patch 63's
  path). It resets the filter to pbrt's default and deletes the old camera. This replaces
  patch 63's `WorldKey` text diff on the API path.
- **The alias table** (`hdpbrt*` -> `punkray*`) moved to the client and now also applies to
  `Params::Parse`; the parser calls it from there. `Params` gained `GetStrings`, `GetInts`
  and `GetFloats`.
- **RemoteScene** sends each record under a mutex, so `Stop` may come from another thread.
- **`punkray-textclient [--device cpu|gpu] [--trace] scene.pbrt out.prapi`** reads a .pbrt
  file through SceneBuilder into a stream file (`punkray --replay` renders it).
- **Delegate.** With `-DPBRT_SOURCE` the delegate builds `punkrayclient.cpp` and
  `punkraybuilder.cpp` in and defines `PUNKRAY_SCENE_API`. With `PUNKRAY_SCENE_API=1`,
  `StartRender` calls `PbrtSession::StartApi` instead of writing the scene file
  (`pbrt:exportPath` still writes the text). `StartApi` runs `punkray --serve --api`, using
  the warm spare when there is one, connects a `RemoteScene` and updates its `TextScene`.
  Commit and Render run on a worker thread. The end comes back through an `ImageSink` on the
  reader thread; the server loop turns it into the same "done ok/stopped/failed" handling as
  the text path. Pixels still come over the display socket; the final image comes from the
  film's PFM.
- **Bug found and fixed:** a camera move during a Commit sent `Stop` before the `Render`
  record. pbrt ignores a Stop when no render is running, so the stale render ran to the end.
  On the GPU that took more than the 2 s stop wait, so every move killed the process (21
  processes for 20 moves). Now the worker checks a stop flag under the same lock it holds to
  send `Render`.

**Tests:**
- `pbrt_test --test-filter 'PunkRayAPI*'`: 14/14 on CPU and GPU. New: `BuilderMatchesConverter`,
  `BuilderParity` (volpath and wavefront images bit-identical, camera transforms equal the
  parser's), `BuilderErrors` (12 cases), `TextScene` (a camera move commits as "view" only;
  a world or integrator change is refused).
- Full `pbrt_test`: 460/460 on CPU, 461/461 on GPU.
- The 80 scenes through `punkray-textclient` and `--replay` vs text: 75/80 bit-identical on
  CPU volpath, CPU wavefront and GPU. The 5 others (`pbrt_inst`, `pbrt_inst2`,
  `pbrt_moving2`, `pbrt_movingN`, `pbrt_pvinst`) are hand-written scenes using `LookAt`,
  which is refused, as expected.
- The delegate in Houdini (hython), text path vs `PUNKRAY_SCENE_API=1`, on the 13 USD test
  scenes in `tests/`: 13/13 final images bit-identical on CPU and on GPU, and the API runs
  wrote no scene file.
- Live (headless `UsdImagingGL` engine, `tests/restart/restart_timing.py` and two variants):
  - Camera orbit, 8 moves: median restart 0.17 s with the API (0.18 s text), one process,
    on both CPU and GPU.
  - 20 moves, each stopping a 64 spp render: final image after 1.59 s CPU / 1.50 s GPU with
    the API (1.53 / 1.50 s text). One process plus the spare.
  - 6 light edits, one during a render: the same times as text on both devices, no errors.

**Left for 4c:** the generated scenes of section 8's 80 through the delegate, the Houdini
viewport tests (`tests/viewport`) in API mode, then making the API path the default.
Removing the text writer is Jens's call.

### Step 4c (2026-12-04): the API path is the default, pbrt patch 91

Delegate: `renderDelegate.cpp`, `renderPass.cpp`; `scripts/build.sh` (the Blender flavor gets
`-DPBRT_SOURCE` too), `tests/gpu/collect_scenes.sh`, README, BUILD_NOTES. pbrt:
`punkrayremote.cpp`, test in `punkrayapi_test.cpp`. Commits: pbrt fork `de6012d` (patch 91);
Punk Ray `ecdb39d`, pushed.

**Done:**
- **The switch.** The delegate sends every render through the scene API. Three things fall
  back to writing `scene_N.pbrt`: `PUNKRAY_SCENE_API=0`, `PUNKRAY_PERSISTENT=0` (a new pbrt per
  render reads its file), and a build without `-DPBRT_SOURCE`. `pbrt:exportPath` still writes
  the text. `tests/gpu/collect_scenes.sh` needs the files, so it sets `PUNKRAY_SCENE_API=0`.
  The text writer stays: removing it is Jens's call, and the delegate still builds the text
  for the API path to read.
- **Blender** builds the client too (`-DPBRT_SOURCE` in `scripts/build.sh`).
- **Final-image race fixed (text and API paths).** `HdPunkRayRenderPass::_Execute` took its
  image snapshot and only then asked whether pbrt had finished. A render that ended in between
  was reported converged with its last progressive image. Blender's final render kept that
  image: in text mode its PNG differed from run to run (537 pixels between two runs, a band of
  unfinished rows), while pbrt's PFM didn't. The pass now reads "finished" before the snapshot.
  The session loads the final PFM (a new image version) before setting it, so "finished" means
  the snapshot has the final image. Now 4 text runs and 2 API runs give the same PNG to the
  pixel.
- **Unused warm spares** no longer log "the stream ends inside a record" when the host exits:
  a socket closed before its first byte ends `punkray --serve --api` cleanly (patch 91).

**Tests:**
- The delegate's 74 USD renders of section 4's 80 (the 5 `pbrt_*` scenes and
  `curves_points_nodome` are pbrt-only), text vs API, final images:
  - CPU: 74/74 bit-identical.
  - GPU: 73/74. `mat_open_pbr--displacement` differed in 1 pixel of 65536 once, during
    concurrent builds; reruns gave 0 differences (text vs text, and API twice).
- Houdini live viewport (headless gnome-shell + Xwayland, `tests/viewport`), CPU and GPU:
  - `vp_test` with 6 camera moves during renders: flipbooks pixel-identical text vs API, one
    pbrt process (plus the GPU spare), no scene files.
  - `vp_pick`: 7/7 in text, API CPU and API GPU.
- Blender (`tests/blender_test.py`): pbrt's PFM bit-identical text vs API; PNGs identical
  after the race fix.
- `pbrt_test`: 460/460 on CPU, 461/461 on GPU; `PunkRayAPI*` 14/14.

**Next (step 5 and later):** per-prim `Emit` with handles and Hydra's dirty bits (edits without
a new process), PLYs as buffers. Whether the text writer goes is Jens's call.

### Step 5a (2026-12-04): freeable CPU worlds (PERFPLAN P1.1, CPU part), pbrt patch 92

Per-prim edits only pay off if a changed world can be rebuilt in the running process. pbrt
never freed a world, so a rebuild there leaked the old one; that's why a world change took a
new process. 5a frees CPU worlds; GPU worlds come later (P1.1's GPU part).

Delegate: `hdPunkRay/session.cpp`. pbrt: `punkrayapi.cpp/.h`, `punkrayclient.*`,
`punkrayrecord.h`, `punkrayremote.cpp`, `punkraybuilder.*`, `util/memory.*`,
`util/buffercache.*`, the caches' files, `cpu/aggregates.*`, `cpu/render.*`, `gpu/memory.h`,
`cmd/pbrt.cpp`, tests in `punkrayapi_test.cpp`. Commits: pbrt fork `4d822a6` (patch 92);
Punk Ray: the commit with this entry.

**Done:**
- **Freed worlds.** On the CPU (volpath and wavefront) a world is built with the scene's
  capture resource as pstd's default resource. A full rebuild deletes the CPU world and the
  wavefront integrator, clears the world caches, then frees everything the capture holds.
  GPU worlds are still retired.
- **World caches.** Every global cache holding world-allocated objects registers a clear
  function (`PunkRayRegisterWorldCache`): named spectra, image textures, ptex, VDB points and
  volumes, point clouds, measured BxDFs, gamma encodings, triangle and bilinear meshes, the
  buffer caches, displacement-graph images. `GPUVisibleNew`'s per-thread buffers restart per
  world generation. The BVH's nodes and prims come from the world's allocator.
- **`Reset()`** (stream version 2, `OpReset`) drops all entities and settings;
  `TextScene::Replace` sends a changed world to the same Scene.
- **glibc's adaptive mmap threshold** made later worlds' big blocks come from the per-thread
  arenas, which fragmented: RSS grew ~2 MB per rebuild. `Scene::Create` fixes it at 256 KB.
- **Delegate:** a world change on the CPU goes to the running pbrt (`Replace`) instead of a
  new process. GPU world changes still take the warm spare. `PUNKRAY_WORLD_IN_PLACE=0` turns
  it off; a failed render also takes a new process.
- `punkray --replay a.prapi b.prapi ...` replays several streams in one process
  (`--outfile` with `%s`).

**Tests:**
- `PunkRayAPI.FreedWorlds`: 50 rebuilds of a 180k-triangle textured world. RSS grows under
  1 MB per 10 worlds and stays under 10 MB in total (it grew ~15 MB per world when retired).
  The image after the rebuilds matches the first. Clean under ASan.
- `TextScene` test: `Replace` gives the same image as a cold render of the edited text.
- The 74 scenes as API streams replayed in one process, freeing each world before the next:
  74/74 bit-identical to the text renders with volpath and with wavefront; ASan clean on both.
- Delegate, 6 light edits on CPU (`world_edits.py`): 0.73-0.85 s per edit in place vs
  1.32-1.99 s with a new process; final image bit-identical.
- `pbrt_test`: 461/461 on CPU, 462/462 on GPU.

**Next:** P1.1's GPU part (step 5b), then per-prim `Emit` with dirty bits and PLYs as buffers.

### Step 5b (2026-12-05): freeable GPU worlds (PERFPLAN P1.1, GPU part), pbrt patch 93

Delegate: `hdPunkRay/session.cpp`. pbrt: `gpu/memory.*`, `gpu/hiprt.cpp`, `gpu/backend.h`,
`textures.cpp`, `lights.cpp`, `pbrt.cpp`, `shapes.cpp`, `wavefront/wavefront.*`,
`punkrayapi.cpp`, `cmd/pbrt.cpp`, `cmd/pbrt_test.cpp`, tests in `punkrayapi_test.cpp`.
Commits: pbrt fork `0590614` (patch 93); Punk Ray: the commit with this entry.

**Done:**
- **Capture sets.** `CUDATrackedMemoryResource` had one capture, used by the view rebind.
  Each allocation now records the set it was made in; `BeginCapture` returns a set id and
  `FreeCaptured(id)` frees that set's live allocations only. A world's set stays open while
  the world lives (its renders' allocations are the world's too); a view rebind's set nests
  inside it and is freed first.
- **Process memory** (`CUDATrackedMemoryResource::ProcessResource`): tracked memory in no set
  and outside the arena. GPU runs build their startup data (color encodings, spectra, the
  mesh lists) with a monotonic buffer over it: its later chunks, taken when the mesh lists
  grow during a world, outlive that world. The light spectrum cache uses it too. The first
  GPU run in one process crashed in `LightBase::LookupSpectrum` without it.
- **L2 arena** (`--gpu-memory device`): `ArenaMark` before a world, `ArenaReset` back to it
  (unfrozen) when the world is freed.
- **HIPRT** geometries and function tables, and **hardware texture** objects and mip arrays
  (`PUNKRAY_GPU_TEXTURES=hardware`), are destroyed with the world (world-cache registry).
- **Delegate:** GPU world changes go to the running pbrt too.

**Tests:**
- `PunkRayAPI.FreedWorlds` runs on the GPU: over 50 rebuilds the tracked GPU memory stays at
  69.9 MB and the driver's device memory (`hipMemGetInfo`) at 218.6 MB, with managed, device
  and host memory and with hardware textures. With the HIPRT destroy disabled the device
  memory grows 40 MB per world and the test fails. (Under ASan the RSS bound is skipped: its
  quarantine holds freed memory.)
- The 74 scenes as API streams in one GPU process: 74/74 bit-identical to separate GPU text
  renders, with managed and with device memory. With hardware textures all 74 match each
  scene's own process.
- Delegate, 6 light edits on the GPU: 0.97-1.14 s per edit in place vs 1.44-2.05 s with a new
  process; 2 pbrt processes instead of 8; final image bit-identical.
- `pbrt_test`: 461/461 on CPU, 462/462 on GPU; `camera_moves.py` passes (cpu, cpu-wf, gpu);
  the CPU's 74 scenes in one process still identical (volpath, wavefront).

**Next:** per-prim `Emit` with dirty bits, and PLYs as buffers.

### Step 5c (2026-12-05): image textures kept across worlds (P1.1's last item), pbrt patch 94

Measured first (`PUNKRAY_TIMING=1`, light edits on
`typhoon-test-suite/materials/standard_surface/textured.usda`, 1 spp): of a 1.1 s edit the
delegate's text and send took ~1 ms and pbrt's world ~1.0 s, 0.81 s of it the image textures
(EXR read ~0.1 s, MIP map build the rest). So textures before per-prim calls.

Delegate: `hdPunkRay/session.*`, `hdPunkRay/renderDelegate.cpp` (`PUNKRAY_TIMING`). pbrt:
`textures.*`, `gpu/memory.h`, `util/color.cpp`, `util/image.cpp`, `cpu/render.cpp`, tests in
`punkrayapi_test.cpp`. Commits: pbrt fork `1b2b684` (patch 94); Punk Ray: the commit with this
entry.

**Done:**
- **Texture cache.** `ImageTextureBase`'s MIP maps live in process memory
  (`PunkRayProcessAllocator`) and outlive worlds while the file's modification time and size
  are unchanged; a changed file loads again. At a world's end, textures that world didn't
  use are evicted, oldest first, while the cache is over `PUNKRAY_TEXTURE_CACHE_MB` (default a
  quarter of the RAM; 0 keeps none). With the L2 arena (`--gpu-memory device`) they stay per
  world.
- Kept images point to gamma color encodings, which are now process memory too, and an
  `Image`'s channel names now use the image's allocator (they were in the default one, a
  world's: ASan caught the use after free).
- `PUNKRAY_TIMING=1` prints a render's phases (scene text, sent, pbrt's commit, first pixels).

**Tests:**
- `PunkRayAPI.TextureCache`: a second world loads nothing; a changed file loads again and
  renders differently, the restored file renders as before; a 1-byte budget evicts what the
  last world didn't use. Passes on CPU, ASan and GPU (managed, host, device).
- Light edits on the textured shader ball: CPU 0.35-0.40 s per edit (pbrt's world 0.16 s)
  vs ~1.1 s; GPU 0.63-0.98 s (world 0.47 s) vs ~1.3 s.
- The 74 scenes in one process: identical on CPU (volpath, wavefront) and GPU (managed,
  device); ASan clean (volpath, wavefront). `pbrt_test` 462/462 CPU, 463/463 GPU.
- `FreedWorlds`' tracked-GPU bound is now 4 MB: the live world's per-thread 1 MiB
  `GPUVisibleNew` buffers vary by a MiB between worlds, which failed the 1 MB bound
  after the other tests had run.

**Known, older than this step:** under `--gpu-memory device`, `pbrt_test`'s `ParityWithText`,
`TextScene` and `ConvertedScenes` fault on the GPU (also at patch 93): each renders a one-shot
text scene, then an API scene in the same process. The delegate and `punkray --replay` never
do that, and their 74 scenes match in device mode.

**Fix after this step (pbrt patch 95):** pbrt crashed (SIGSEGV or abort) on light and camera
edits of `examples/shaderballs`, and the delegate fell back to a new process each time. A
render thread's `ScratchBuffer` (`PunkRayShadowPassThrough`'s thread_local one, for shadow rays
through punkraylayered materials) came from the view's memory and was freed at the next
camera move. `ScratchBuffer` now uses the heap. Test: `PunkRayAPI.ScratchAcrossViews` (ASan
reports the use-after-free without the fix). Typhoon unchanged.

**Next (Jens, 2026-12-05: "Incremental commit first"):** shaderballs' key-light edit is 0.92 s
CPU / 1.65 s GPU, of which pbrt's world rebuild is 0.87 s (BVH 0.49, dome map 0.15, PLY reads
0.14) and the host 1 ms. So pbrt keeps the world when only lights changed, before per-prim
`Emit` and PLYs as buffers.

### Step 6a (2026-12-05): lights-only commits on the CPU (PERFPLAN P1.3), pbrt patch 96

pbrt: `punkrayapi.cpp`, `cpu/render.*`, `lights.h`, `paramdict.cpp`, tests in
`punkrayapi_test.cpp`. Delegate: `hdPunkRay/session.cpp` (the timing line names what was rebuilt).
Commits: pbrt fork `a69d51d` (patch 96); Punk Ray: the commit with this entry.

The delegate is unchanged: a world change still goes as `TextScene::Replace` (Reset and every
call again). pbrt decides what to rebuild.

**Done:**
- **World description.** At a Commit after a world change, the Scene compares its description
  with the one the world was built from. It covers everything but the lights and the view. Ids
  count as positions in their kind, buffers as a hash of their bytes, and a string that names a
  file also as its modification time and size (a PLY rewritten in place is a change). If only
  lights differ, the CPU world stays and the report says `lights` (with `view`).
- **Other lights** (distant, dome, point, spot, ...) that changed are made again, each in its
  own memory, freed when it's made again. Unchanged ones stay, so an image dome keeps its map.
  With a light more or fewer, all of them are made again.
- **Area lights** (USD rect, disk, sphere and cylinder lights; emissive shapes) of top-level
  static shapes without an emission image are made again in place with the new
  `AreaLightSource` parameters (the aggregate's primitives point to them), up to 100k
  triangles' worth. Others, and any shape or material change, rebuild the world.
- The kept world keeps its render origin, as a camera move does.
- Textures, materials and media are named by position in their kind (`tex3`), not by id, so a
  resent world names them as the kept one did.
- Spectrum files are cached in process memory, keyed by file stamp, and locked.

**Tests:**
- `PunkRayAPI.LightsOnlyCommit`: 17 edits (light radiance, a light more and fewer, a light in
  a medium, with a camera move, emissive shapes and an `interface` emitter, an image dome
  kept and changed, a material, a transform, a PLY rewritten in place). Each image is
  bit-identical to a cold build of the edited scene, and each edit keeps or rebuilds the world
  as expected. Clean under ASan.
- Delegate light edits at 1 spp (CPU), edit and pbrt commit:
  - shaderballs key light: 0.92 s (commit 0.78 s) -> 0.18 s (0.008 s);
  - shaderballs dome: 0.36 s (0.14 s: its map is read again);
  - textured shader ball 0.36 -> 0.18 s; hair 0.38 -> 0.19 s.
  The 0.18 s that's left is the delegate's restart pause and the render.
- `pbrt_test` 464/464 CPU, 465/465 GPU; the 74 scenes in one process identical (CPU volpath,
  wavefront, GPU).

**Next:** the same for wavefront and GPU worlds (step 6b); then material edits.

### Step 6b (2026-12-05): lights-only commits on wavefront and GPU worlds, pbrt patch 97

pbrt: `punkrayapi.cpp`, `wavefront/integrator.*`, `wavefront/wavefront.*`, `cpu/render.*`,
`gpu/memory.*`. Commits: pbrt fork `efe7ccb` (patch 97); Punk Ray: the commit with this entry.

**Done:**
- The wavefront integrator (CPU `--wavefront` and the GPU) keeps its lights, media and textures
  as a CPU world record without aggregate. The same functions replace its other lights and
  update its area lights in place. Then it makes its infinite-light list and light sampler again.
- A world without the escaped-ray queue (no infinite light when built) rebuilds when an
  infinite light comes.
- With the L2 arena (`--gpu-memory device`) every world change rebuilds: the host's copy of the
  world isn't the GPU's.
- On GPU runs, lights made again go to a capture set of the tracked GPU memory
  (`EndCapture` closes a set without freeing it). They're bump-allocated in 1 MiB blocks: an
  image dome's thousand small arrays took 0.8 s as single managed allocations, 0.17 s now.

**Tests:**
- `PunkRayAPI.LightsOnlyCommit` on CPU volpath, CPU wavefront and the GPU, each image
  bit-identical to a cold build (skipped with the arena).
- Delegate light edits at 1 spp on the GPU, edit and pbrt commit:
  - shaderballs key light: 1.65 s -> 0.27 s (0.007 s);
  - shaderballs dome: 0.45 s (0.17 s);
  - textured shader ball: 0.18 s.
- `pbrt_test` 464/464 CPU, 465/465 GPU; the 74 scenes identical (CPU volpath, wavefront, GPU).

**Next:** material edits on a kept world (step 7), then per-prim Emit and PLYs as buffers.

### Step 7 (2026-12-05): material parameter edits keep the world (PERFPLAN P1.4), pbrt patch 98

pbrt: `punkrayapi.cpp`, `cpu/render.*`, `wavefront/integrator.*`, `wavefront/wavefront.*`.
Commits: pbrt fork `681beac` (patch 98); Punk Ray: the commit with this entry.

**Done:**
- A material's parameters leave the world description. Its type and normal map stay in it, and
  an `interface` material stays whole.
- When only lights and materials' parameters changed, the world stays. Each changed named
  material is made again (with the world's textures, named materials and the old normal map) and
  moved over the old object, which the primitives point to. The memory of its previous remake is
  freed.
- These rebuild: a material of another class; on wavefront/GPU, a material whose evaluation
  needs kernels the integrator doesn't launch (basic or universal evaluation, subsurface); any
  texture change.
- The CommitReport says `materials`, then `lights` if they changed too.

**Tests:**
- `PunkRayAPI.LightsOnlyCommit` gains material edits: a parameter, a parameter more, a texture
  for a color and back, an edit after a rebuild. A texture's parameter and a material's type
  still rebuild. All bit-identical to cold builds on CPU volpath, wavefront and the GPU.
- `ParityWithText`'s material edit now keeps the world.
- Delegate, shaderballs gold `base_color` at 1 spp: 0.18 s on the CPU, 0.27 s on the GPU (pbrt
  commit under 0.01 s). These were full rebuilds (0.92 s and 1.65 s).

**Next:** texture edits (step 8), then per-prim Emit and PLYs as buffers.

### Step 8 (2026-12-05): texture edits keep the world (PERFPLAN P1.4), pbrt patch 99

pbrt: `punkrayapi.cpp`, `cpu/render.*`. Commits: pbrt fork `d498032` (patch 99); Punk Ray: the
commit with this entry.

**Done:**
- A texture's parameters and transform leave the world description. Its kind (float or
  spectrum) and type stay in it.
- Textures that displacement reaches stay whole in the description: they're evaluated into the
  shapes when the shapes are made, so editing them rebuilds.
- Each changed texture is made again the way `BasicScene::CreateTextures` makes it: a float
  texture, or a spectrum texture's albedo, unbounded and illuminant versions, with the world's
  textures. It's moved over the old objects, which materials, lights and shapes point to.
  Materials using it need no remake.
- A texture of another class rebuilds. Same-class textures keep the wavefront evaluator's
  needs.
- The CommitReport says `textures`.

**Tests:**
- `LightsOnlyCommit` gains texture edits: a checkerboard's scale and color, an image texture's
  scale, a texture with a material. A displacement texture rebuilds. All bit-identical to cold
  builds on CPU volpath, wavefront and the GPU.
- `TextScene`'s Replace edit is now a shape's, since a texture edit keeps the world.
  `TextureCache` makes each render a new world.
- Delegate, `textured.usda` uv tiling at 1 spp: 0.18 s on the CPU and the GPU (pbrt commit
  about 0.01 s).

**Next:** per-prim Emit and PLYs as buffers (geometry edits).

### Step 9 (2026-12-05): shape edits keep CPU worlds (PERFPLAN P1.5), pbrt patch 100

pbrt: `scene.*`, `punkrayapi.cpp`, `cpu/render.*`, `util/memory.*`, `gpu/memory.h`,
`util/buffercache.h`, the world caches' files (`textures.cpp`, `bxdfs.cpp`,
`util/punkraypoints.cpp`, `util/punkraygraph.cpp`), tests in `punkrayapi_test.cpp`. Commits:
pbrt fork `33d0a51` (patch 100); Punk Ray: the commit with this entry.

Measured first (Jens chose this before per-prim Emit): a shader-ball transform edit took 0.8 s,
the delegate's part 2 ms. pbrt rebuilt one BVH over all 2.9M triangles (0.47 s) and every shape
(0.12 s). The delegate already writes meshes in object space with a `Transform`, so a move
changes only the transform. Per-prim Emit wouldn't have changed the 0.8 s.

**Done:**
- **A BVH per shape.** CPU worlds built through the API (`bvh` accelerator) give each
  top-level static shape its own BVH (or its one primitive) under a top-level BVH over those
  roots, the animated shapes and the instances. The triangles stay in render space, so hits are
  the same as with one BVH: 75/75 scenes bit-identical to the text path (which keeps one BVH).
  Render time over the 80 test scenes: +1% in all (subsurface scenes about +9%, displacement
  +4%).
- **Shape edits.** A static top-level shape without area lights and with a `punkrayprimid`
  (a dielectric nesting id comes from it) leaves the world description whole: its type,
  parameters, binding and transform. When only such shapes changed (with lights, materials and
  textures), each is made again from its entity alone, in parallel, and the top level is rebuilt.
  A PLY rewritten in place counts (its file stamp). The report says `shapes`.
- **Still rebuilds:** an emissive shape's transform, animated or instanced shapes, a shape more
  or fewer, a shape without a prim id, and wavefront and GPU worlds (next).
- **Memory.** The shapes made together share memory of their own, freed when all of them have
  been made again; the top level likewise. `GPUVisibleNew`'s per-thread buffers start over at
  each such memory (`PunkRayAllocatorEpoch`), so a freed block's address coming back can't
  reuse a stale buffer.
- **World caches (bug found by ASan, also in steps 6-8).** While anything is made again in
  memory of its own, the world caches neither give nor take (`PunkRayOwnMemory`): vertex
  buffers, point clouds, VDB points, volume samples, ptex, measured BRDFs, graph images. A
  remade mesh's buffers went into the buffer cache and were freed with that memory; the 8th
  move in a row of the same object crashed pbrt. A texture or material whose file changed could
  meet the same.

**Tests:**
- `LightsOnlyCommit`: the transform and PLY edits now keep the world on CPU volpath; new edits:
  a transform, a parameter, a shape and a light, a displaced mesh's transform, two shapes, an
  emitter's transform and a shape more (both rebuild), and after a rebuild.
- `ShapeEdits` (new): 25 edits in a row of three 12.8k-triangle meshes; the last image equals a
  cold build's.
- Both bit-identical to cold builds on CPU volpath (and rebuilding on wavefront), clean under ASan.
- `TextScene`'s rebuild edit adds a shape.
- `pbrt_test` 465/465 CPU, 466/466 GPU; ASan `PunkRayAPI*` 19/19.
- Delegate, shaderballs gold ball moved at 1 spp on the CPU: 0.8 s -> 0.27 s per edit (pbrt
  commit 0.07 s). pbrt's RSS flat over 100 moves (789 -> 791 MiB from move 20 to 100).

**Next:** the same on wavefront and GPU worlds (a HIPRT geometry per shape); then deformation
timings and emissive shapes' transforms. (Done: step 10.)

### Step 10 (2026-12-05): shape edits keep wavefront and GPU worlds (PERFPLAN P1.5), pbrt patch 101

pbrt: `wavefront/aggregate.*`, `wavefront/integrator.*`, `wavefront/wavefront.*`,
`gpu/hiprt.*`, `cpu/render.*`, `punkrayapi.cpp`, tests in `punkrayapi_test.cpp`. Commits: pbrt
fork `32d570c` (patch 101); Punk Ray: the commit with this entry.

**Done:**
- **Wavefront worlds** (CPU and GPU) keep step 9's per-shape roots. A shape edit makes the
  changed shapes again, then the top level, then preprocesses the lights again for the new
  bounds (in new sampler memory, as a lights-only commit). The key also keeps each in-place
  shape's type and whether it has media, which change what a wavefront world sets up.
- **HIPRT per shape.** On the GPU, a world starts with the flat HIPRT geometries as before, so
  a world nobody edits renders at full speed. Its first shape edit switches to one HIPRT
  triangle geometry and one custom geometry per shape (the others, animated shapes and
  instances, as one more), under two HIPRT scenes with identity frames. The two traversals stay
  as before: hardware triangles checked by pbrt, then custom leaves. A kind with one geometry
  is traversed alone. Later edits build only the changed shapes' geometries and the scenes. Old
  geometries are freed at once; everything is freed with the world.
- **Cost of the scenes** (measured with scenes from the start, 74 GPU scenes, 64 spp): +4.5% in
  all, up to +11% on small scenes, subsurface +6%; with one custom geometry traversed alone,
  `gen_primvar_motion` went from +9% to -2%. Hence the flat start: only a session that moves
  shapes pays it. Text vs API on the GPU: 74/74 bit-identical.
- **Still rebuilds:** as step 9 (emissive shapes' transforms, animated or instanced shapes, a
  shape more or fewer, a shape without a prim id), and the device-memory arena.

**Tests:**
- `LightsOnlyCommit` and `ShapeEdits` expect `shapes` on every world (CPU volpath, CPU
  wavefront, GPU), images bit-identical to cold builds. Keeping a stale HIPRT shape on purpose
  makes both fail on the GPU.
- `pbrt_test` 465/465 CPU, 466/466 GPU; ASan `PunkRayAPI*` 19/19.
- Delegate, shaderballs gold ball moved at 1 spp on the GPU: 1.64-3.0 s -> 0.44-0.6 s per
  edit (the first edit, which switches to per-shape HIPRT, 0.62 s). CPU unchanged at 0.27 s.

**Next:** emissive shapes' transforms and deformation timings. (Emitters: step 11.)

### Step 11 (2026-12-05): emitters' shape edits keep the world (PERFPLAN P1.5), pbrt patch 102

pbrt: `scene.*`, `cpu/render.*`, `punkrayapi.cpp`, tests in `punkrayapi_test.cpp`. Commits: pbrt
fork `42c02ae` (patch 102); Punk Ray: the commit with this entry.

**Done:**
- **Emitters made again alone.** A shape with a diffuse area light (without an image) is now
  made again in place too. Its new primitives point at its existing lights; lights made on the
  new shapes (as `CreateLights` makes them: alpha, media, emission texture) are moved into the
  old ones once every changed shape has been made, so the light handles stay (lights list,
  light sampler, primitives). The light's parameters still go to the area-light part of the
  description, so a move and a radiance change in one commit both stay in place.
- **Fallback.** When an emitter's number of lights changes (a triangle more), `ShapesBuild`
  declines before changing anything and the world is built again.
- **No prim id needed** unless the shape can nest (a dielectric priority, or a `dielectric`
  material): only those take a nesting id, which comes from a counter without a prim id. UsdLux
  light shapes have no prim id, so a rect light move used to rebuild.
- **Still rebuilds:** an emitter with an emission image, animated or instanced shapes, a shape
  more or fewer, and the device-memory arena.

**Tests:**
- `LightsOnlyCommit`: an emissive sphere's transform (now `shapes`), its transform with its
  radiance, an interface rect light's transform without a prim id, and a triangle more on that
  light (rebuilds); bit-identical to cold builds on CPU volpath, CPU wavefront and GPU.
  Not moving the new lights into the old ones on purpose makes the three edits fail.
- `FreedWorlds` adds a shape on every other build, so each build still rebuilds.
- `pbrt_test` 465/465 CPU, 466/466 GPU; ASan `PunkRayAPI*` 19/19.
- Delegate, shaderballs key rect light moved at 1 spp: CPU 0.18 s, GPU 0.36-0.54 s per edit
  (before, a full rebuild: about 0.8 s and 1.6-3 s, as the gold ball's move).

**Deformations** (measured after step 11, no change needed): the delegate rewrites a deformed
mesh's PLY in place and the shape is made again alone. Shaderballs gold ball's
`PreviewSurface` (3038 points, subdivided) with its points scaled, at 1 spp: CPU 0.28-0.33 s,
GPU 0.37 s per edit; pbrt's RSS flat over 40 edits (CPU 755 MiB at edits 20 and 40, GPU
294 MiB).


### Step 12 (2026-12-05): moved shapes become instances (PERFPLAN P1.5b), pbrt patch 105

pbrt: `scene.*`, `cpu/render.*`, `cpu/primitive.*`, `gpu/hiprt.*`, `punkrayapi.cpp`, tests in
`punkrayapi_test.cpp`. Commits: pbrt fork `abaa664` (patch 105); Punk Ray: the commit with this
entry.

**Done:**
- **A move is detected from the description.** `Describe` records where each in-place shape's
  transform starts (`WorldDesc::shapeXformAt`); a changed shape whose bytes are equal up to that
  point is a move, unless it is an area light, has displacement, dicing or graph parameters, or
  `PUNKRAY_PROMOTE=0` (read on every commit).
- **First move: promoted.** The shape is made once more, in its own space (an identity
  transform), as a single-instance prototype (a BVH made as instance definitions make theirs) in
  its own memory, and its root becomes a `TransformedPrimitive` over it, with the render-from-
  object frame computed as `AddInstances` computes it. Later moves only make a new root (no
  shape is made). A change that isn't a move makes the shape again in render space and drops the
  prototype.
- **GPU: hardware instances.** A promoted shape whose prototype is all triangles is a HIPRT
  instance of the prototype's geometry under the frame from its transform (geometry kept while
  the prototype is; a move rebuilds only the two scenes). The hit is confirmed through
  `TransformedPrimitive`'s own transform-in/transform-out (`PunkRayToLeaf`/`PunkRayFromLeaf`,
  the second half out of line: inlined, it cost every GPU render 4-13% in the trace kernels).
  Other prototypes stay one custom leaf (`PUNKRAY_HIPRT_INSTANCES=0` forces that).
  Since patch 204 authored instances are HIPRT instances too, under the same condition: one
  geometry per prototype, made at the first build (`HiprtShapes::SplitOthers`).
- **Fix: the world's transform cache on GPU worlds** is tracked memory in no capture set. It
  grew while an edit's own set was open, and the next edit freed that chunk: moving every shape
  of shaderballs crashed the second edit (also before this step, with promotion off).

**Tests:**
- `PromotedMoves`: a wavy PLY grid and an analytic sphere moved with oblique rotations and
  scales (4 poses; the last also changes the radius, so it is made again): bit-identical to a
  cold build that authors the shape as an instance, within tolerance (means 1%, MAD/mean 5%) of
  a plain cold build; CPU volpath, wavefront, GPU. Identity HIPRT frames (mutation) fail it.
- `ManyShapeMoves`: 80 spheres and a light moved together over 6 edits, promotion off
  (bit-identical to cold) and on (within tolerance). Fails (segfault) with the old allocator.
- `LightsOnlyCommit` runs with `PUNKRAY_PROMOTE=0` (it checks bit-identity of remade shapes).
- `pbrt_test` 467/467 CPU, 468/468 GPU; ASan `PunkRayAPI*` 21/21; 74 GPU scenes bit-identical
  to before (73/74, the splat-only scene as before), 40.0 vs 39.8 s.

**Measured** (shaderballs, gold ball moved, replayed capture):
- Commit "shapes": CPU 0.065 -> 0.0001 s, GPU ~0.008 s; the first move costs one make (CPU
  0.065 s, GPU 0.33 s).
- Render at 64 spp, one shape promoted: CPU 1.92 -> 1.96 s (+2%), GPU 3.81 -> 3.91 s (+3%).
- Whole world moved (54 shapes promoted): CPU +2%, GPU 3.81 -> 4.6 s (+21%; as custom leaves
  6.1 s); commit shapes CPU 0.17 -> 0.0004 s, GPU 0.52-0.64 -> 0.009 s.

**Still open:** emitters are not promoted (made again in place, step 11); animated and instanced
shapes still rebuild.

### Step 13 (2026-12-05): the world as per-prim chunks (PERFPLAN P1.2), pbrt patches 106-107

pbrt: `punkraybuilder.*` (ChunkScene), `punkrayclient.h`, `punkrayapi.cpp`, tests in
`punkrayapi_test.cpp`. Delegate: `renderDelegate.cpp`, `session.*`, `geom.cpp`, `volume.cpp`,
`hdPunkRay.h`, the prims' `Sync`. Commits: pbrt fork `8e89dff` (patch 106), `11afb39` (patch
107); Punk Ray: the commit with this entry.

**Measured first** (5000 cubes, one moved or the light changed, CPU 1 spp): every edit cost
~55 ms of whole-scene work, about 11 µs per prim: the delegate's text 13-15 ms, parsing and
sending it 20-26 ms, pbrt's describe 17-20 ms (more than the 40 ms render). Shaderballs: 2 ms.

**Deviation from section 6 (Jens, 2026-12-05: "per-prim chunks first").** Section 6 has each
prim's `Write` rewritten as `Emit`; this step keeps `Write` and sends each prim's text as its
own chunk, so all prim types are per-prim at once and SceneBuilder stays the reference. A typed
`Emit` (meshes with buffers) comes next.

**Done:**
- **13a, `punkray::ChunkScene`** (host side). The world is keyed chunks of .pbrt text, kept in
  one Scene. An unchanged chunk is skipped. A changed chunk is first built dry (calls recorded
  with provisional ids): with the same structure (objects, types, references) it becomes
  `SetParams`/`SetTransform`/`SetBinding`/`SetInstances`/`UpdateBuffer` on the kept objects,
  so their handles and positions stay and Commit's in-place paths apply. Otherwise its objects
  are deleted and it is made again, with the chunks that used its names (textures, media, named
  materials, shared through `SceneBuilder::ShareNames`). The header's view lines are sent when
  they change; its world lines (Integrator, Accelerator, Option, ColorSpace) reset everything.
  A chunk whose text changes but no object does (a comment) sends its objects with string
  parameters again, so files rewritten under the same name are read again.
- **Fix in pbrt:** an in-place world commit binds the view again, so the film starts over.
  `Replace` always sent the view too; without it the film went on accumulating the old
  world's image (in-place edits came out as a blend of before and after).
- **13b, describe only what was edited.** Commit keeps each object's described bytes and
  describes again only objects edited since (`SetParams`, `SetTransform`, `SetBinding`,
  `SetInstances`). A create, delete, buffer update, setting or Reset describes everything
  (positions move). Kept bytes hold file stamps: a host sends an object again when its file
  changes (ChunkScene: when the chunk's text changes).
- **13c, the delegate sends chunks** (`PUNKRAY_CHUNKS=0`: the whole text, TextScene, as
  before; also with `PUNKRAY_WORLD_IN_PLACE=0`). Chunks: one per light, one per material's
  textures (no longer written into the first geom using them), one per geom (sorted by path).
  Object and volume names carry the geom's path, so a geom's text doesn't depend on the others.
  `# punkray rewritten files N` (COP images) leads every chunk. Each geom's text is kept and
  written again only when `HdPunkRayGeom::TextKey` changes: the prim's Syncs, its material's
  and instancers' Syncs, the camera's dicing if it was displaced, and what all geoms share
  (settings version, light-link bits, fields, shutter, render tags).
  `PUNKRAY_VERIFY_CHUNKS=1` writes every geom anyway and warns where kept text is stale.

**Tests:**
- `ChunkEdits` (CPU volpath, wavefront, GPU): first build, nothing, a move, a light, a
  material, a texture (in place: bit-identical to cold builds of the same chunks), a texture
  renamed (two chunks made again), a shape type change, a light removed, a prim added (within
  tolerance); a cold ChunkScene equals TextScene over the same text. Ignoring the edited set in
  13b, or dropping the view rebind, fails it.
- `ChunkFileRewrite`: an image rewritten under the same name is read again when only the
  comment changes (fails without the re-send), and not sent when the text is the same.
- `pbrt_test` 468/468 CPU, 469/469 GPU; ASan `PunkRayAPI*` 23/23; `camera_moves.py` passes.
- Delegate with `PUNKRAY_VERIFY_CHUNKS=1`: shaderballs moves, deformations and material edits,
  camera orbits over displacement, linking, splats and pyro, GPU moves and deformations: no
  stale text. Typhoon at baseline in chunk mode.

**Measured** (5000 cubes, one moved, CPU 1 spp, render done after the edit):

| | text (`PUNKRAY_CHUNKS=0`) | chunks |
|---|---|---|
| delegate: text | 15 ms | 1 of 5000 geoms written, 5 ms (header, lights, joining) |
| delegate: send | 20-22 ms | 2 ms |
| pbrt: describe | 19-20 ms | 5 ms |
| render done | 103-112 ms | 65 ms |

Shaderballs edits: unchanged (the harness's 0.077 s per call dominates).

**Still open:** the view is bound again on every edit (~8 ms: the Film's file name changes
per render); describe still joins every object's bytes (5 ms at 5000); PLYs are still files
(next: meshes as buffers).

### Step 14 (2026-12-05): meshes as buffers, pbrt patch 108

pbrt: `punkrayclient.*` (`Params::Parse` reads `"buffer P" "name"`), `punkraybuilder.*`
(`SceneBuilder::ShareBuffers`, `ChunkScene::Chunk::buffers`), `punkrayapi.cpp`
(`UpdateBuffer`), test `ChunkBuffers`. Delegate: `mesh.cpp`, `geom.cpp`, `renderDelegate.cpp`,
`session.*`, `hdPunkRay.h`. Commits: pbrt fork `5faeb43` (patch 108); Punk Ray: the commit with this
entry.

**Measured first** (gold shader ball, 93k triangles, deformed, CPU 1 spp): pbrt's rebuild of
the shape took 58 ms, 25 ms of it reading the 10 MB PLY (`TriQuadMesh::ReadPLY` timed alone);
the delegate wrote the file on every Sync.

**Done:**
- **Buffers in chunks.** A chunk carries buffers (name, element type, count, shared data),
  made before its text is read; the text names them with `"buffer <param>" "<name>"`
  parameters (`Params::Parse` with a buffer resolver, `SceneBuilder::ShareBuffers`). A chunk
  counts as changed when a buffer's data pointer or size changes; the dry build compares bytes,
  so only changed buffers are sent (`UpdateBuffer`, also with a new size) and the shape is made
  again in place. Buffers added or dropped change the structure: the chunk is made again.
- **`UpdateBuffer` describes only the buffer's users** (shapes, area lights, instances,
  textures, materials, media, lights naming it) when its size stays; a new size, or a camera
  or setting naming it, describes everything, as before.
- **The delegate's meshes** keep their plymesh data in memory (`_PlyData`: P, N, uv,
  indices, shared with the chunks sent) and write the PLY only when a path is needed
  (`_PlyFile`: the whole-text path, `pbrt:exportPath`, checkpoints, bakes). The chunked path
  sends `Shape "plymesh" "buffer P" "<path>:P" ...`. Files still: deformation blur's poses,
  displacement primvars, curves. `PUNKRAY_MESH_BUFFERS=0` sends files as before. An export
  or a checkpoint (its scene hash reads the files) keeps the file form; the text cache keys
  on it.

**Tests:**
- `ChunkBuffers` (CPU, GPU): the same buffers skipped; new buffers with the same bytes sent
  as nothing; moved points (P and N updated) and a finer grid (four buffers resized) edited
  in place; N dropped makes the chunk again. Each kept render is bit-identical to a cold build
  of the same mesh written inline in the text. Not marking the shapes edited on
  `UpdateBuffer` fails it.
- `pbrt_test` 470/470 CPU, 471/471 GPU; ASan `PunkRayAPI*` 24/24.
- Typhoon at baseline, and its 52 materials and linking renders are byte-identical to the
  PLY-mode run; no mesh PLY written (shaderballs: 0 with buffers, 53 without).
  `PUNKRAY_VERIFY_CHUNKS=1` on deformations (CPU, GPU): no stale text.

**Measured** (render done after the edit, 1 spp):

| | PLY files | buffers |
|---|---|---|
| gold ball deformed, CPU: pbrt rebuild | 58 ms | 34 ms |
| gold ball deformed, CPU: render done | 124 ms | 99 ms |
| gold ball deformed, GPU: committed / render done | 89 / 157 ms | 64 / ~128 ms |
| 5000 cubes, first render: render done | 249 ms | 209 ms |

Describe of the deformed shape went 0.3 → 3 ms (it hashes the 10 MB of buffers).

**Still open:** deformation blur's poses as `punkraymotionP` buffers; displacement primvars
(`.raw` files) and curves as buffers; the mesh is unwelded (280k vertices for 93k triangles,
face-varying corners), which costs memory and copy time on both sides; the view rebind per
edit (~8 ms).

### Step 15 (2026-12-05): welded meshes (delegate only)

`mesh.cpp`. A mesh with face-varying normals or uvs was written with one PLY vertex per
triangle corner (the gold shader ball: 280k vertices for 93k triangles). Now corners share a
vertex when their point, normal and uv are bitwise equal, so every corner keeps its values
(47k vertices). Other face-varying primvars (displacement graphs, read at write time) take the
welded vertex's first corner. `PUNKRAY_WELD=0`: one vertex per corner, as before.

**Measured:** pbrt's memory on shaderballs 1055 → 728 MiB; temp files of a PLY-mode run
306 → 85 MB; gold ball deform with PLY files: pbrt rebuild 62 → 43 ms. With buffers the
rebuild stays ~35 ms (the BVH dominates).

**Checked:** Typhoon at baseline; 41 of 42 materials renders and all 10 linking renders
byte-identical to unwelded; husk stills of shaderballs and the displaced rock pixel-identical.
Displaced meshes with face-varying data change slightly, because shared edges now refine
together: Typhoon's `open_pbr--displacement` mean difference 0.0023, distance to the
reference 0.02739 → 0.02738; the displacement test scene's cube shows no visible difference
(unwelded is slightly grainier); the deforming primvar scene differs in 0.05% of pixels.

### Step 16 (2026-12-05): blur poses, primvars and curve tubes as buffers (delegate only)

`geom.cpp`, `mesh.cpp`, `curves.cpp`, `hdPunkRay.h`. On the chunked API path the remaining
per-geom temp files become buffers (pbrt already read these parameters as arrays):
- **Deformation blur:** the poses are computed in memory (`_UpdateMotion`); the first pose is
  the plymesh's P/N, the others go as `punkraymotionP` (and `punkraymotionN` when every pose
  has normals). Files (`_MotionPlys`) only for the text form.
- **Displacement primvars:** `_PrimvarValues` (mesh, tubes) keeps the per-vertex values in
  memory; they go as `"buffer punkrayprimvar:<name>"`, with an empty file name in
  `punkrayprimvars`. `HdPunkRayGeom::_PrimvarFile` writes the file for the text form.
- **Curve tubes:** `_TubeMesh` builds the mesh in memory; `_TubePly` writes it for the text
  form.
- Shared helpers: `HdPunkRayPlyData`, `_Buffers`, `_Buffer`, `_PlyBufferShape`.
  `PUNKRAY_MESH_BUFFERS=0` turns all of it off. Still files: splats (`.bin`, pbrt reads only
  files), volumes, images.

**Checked** (husk stills, CPU, buffers vs `PUNKRAY_MESH_BUFFERS=0`): the deforming displaced
primvar scene (blur poses and primvars) and the displacement scene pixel-identical, with no
PLY or `.raw` file written (before: 8 PLY + 4 raw, 4 PLY). The hair example with tubes writes
no file either; its renders aren't deterministic (two file-mode runs differ in 40k values), so
they can't be compared bit for bit (buffers vs files: 32k). Typhoon at baseline.

### Step 17 (2026-12-05): a cheaper view rebind, pbrt patch 109

pbrt: `film.cpp`, `util/containers.h`. Commit: pbrt fork `2ab36e8` (patch 109).

**Measured first** (temporary timers, 5000 cubes moved, CPU, 640x400): the view rebind took
9.3 ms on every edit (the film's file name changes per render, and an in-place world commit
restarts the film anyway). Filter and sensor: under 0.1 ms; the RGBFilm constructor: 6.3 ms,
constructing its ~20 MB pixel array (about 80 bytes per pixel) on one thread.

**Done:** `Array2D` gets an allocate-only constructor (`Unconstructed`); RGBFilm constructs
its pixels with `ParallelFor`. Keeping the film and clearing it would save little more: the
pixels must be reset either way.

**Measured:** film constructor 6.3 → 1.4 ms; view rebind 9.3 → 3.1 ms; a camera orbit's commit
~11 → 5-6 ms; 5000 cubes, one moved: committed 26 → 21 ms, render done 65 → 63 ms. GPU moves
unchanged (the film is in managed memory).

**Tests:** `pbrt_test` 470/470 CPU, 471/471 GPU; ASan `PunkRayAPI*` and film tests 26/26;
Typhoon at baseline.

### Step 18 (2026-12-05): splats as buffers; big buffers hashed and compared once, pbrt patch 110

pbrt: `shapes.cpp` (`punkraygaussians` from parameters), `punkrayapi.cpp` (`BufferHash`),
`punkraybuilder.cpp`, test `ChunkSplats`. Delegate: `splats.cpp`, `hdPunkRay.h`. Commits: pbrt
fork `9050c6a` (patch 110); Punk Ray: the commit with this entry.

**Measured first** (1M splats, SH degree 3, 236 MB of data; CPU): first render call 0.28 s,
pbrt's world 0.34-0.38 s, most of it the BVH over a million primitives; the first move
remade the cloud (0.33 s; later moves are promoted instances, 2 ms).

**Done:**
- `punkraygaussians` without a file reads `"float positions"`, `"orientations"` (x y z w),
  `"scales"`, `"opacities"`, `"shcoefficients"` and `"integer shdegree"`. The delegate keeps
  the splats in memory, sends them as buffers on the chunked path and writes the `.bin` only
  for the text form.
- **A buffer's describe hash is kept** until `UpdateBuffer`, and **ChunkScene doesn't
  memcmp a kept buffer against the same data**: edits to objects with big buffers no longer
  read all their bytes. 1M-splat cloud moved: describe 53 ms → 0.1 ms per edit (53 ms once,
  at the first commit).

**Result:** splats as buffers are **time-neutral** (first render 0.28-0.30 s, world 0.37-0.39 s
either way: reading 236 MB from the page cache is cheap next to the BVH, and buffers add their
own copies and the one-time hash). Kept because it removes a 236 MB write to disk per splat
Sync. The real cost is pbrt's BVH over the splats (open).

**Tests:** `ChunkSplats` (CPU, GPU): bit-identical to the cloud from a file, a move with the
same buffers is one call. Not resetting the hash on `UpdateBuffer` fails `ChunkBuffers`. The
splats example renders pixel-identical with and without buffers, writing no `.bin`.
`pbrt_test` 471/471 CPU, 472/472 GPU; ASan `PunkRayAPI*` 25/25; Typhoon at baseline.

### Step 19 (2026-12-05): the SAH BVH build scales with threads, pbrt patch 111

pbrt: `cpu/aggregates.cpp`, `cpu/aggregates.h`. Commits: pbrt fork `aedaac9` (patch 111);
Punk Ray: the commit with this entry.

**Measured first:** after step 18 the CPU BVH build was the main cost of big world builds
(1M splats 0.18 s, shaderballs' 2.9M primitives 0.42 s). pbrt's HLBVH builds 3-9x faster but
renders the hair example 8-13% slower at 64 spp; Jens chose a faster SAH build instead. The
build took 0.41 s on 1 thread and 0.15 s on 32: it stopped scaling past ~4 threads because
every node took a shared lock in `ThreadLocal::Get` and bumped two shared atomics.

**Done:** the allocator is passed down (a thread's own where subtrees go parallel), nodes are
counted per subtree and a leaf's primitives go at its range's offset (deterministic order).
Subtrees go parallel from 16k primitives (was 128k; 4k and 1k were no faster) and primitive
bounds are computed in parallel. Tried and dropped: per-node bounds, binning and
partitioning in parallel chunks (slower once the contention was gone).

**Result:** the same trees, renders bit-identical. Top-level build: 1M splats 0.18 -> 0.075 s,
shaderballs 0.42 -> 0.155 s. In the delegate (1M splats): pbrt world 0.37-0.39 -> 0.275 s, a
first move 0.33 -> 0.21 s. Open: `flattenBVH` is serial (0.05 s on shaderballs), and so is the
first split over all primitives.

**Tests:** `pbrt_test` 471/471 CPU, 472/472 GPU; ASan `PunkRayAPI*`, BVH and aggregate tests
30/30; Typhoon at baseline.

### Step 20 (2026-12-06): flattenBVH in parallel, pbrt patch 112

pbrt: `cpu/aggregates.cpp`, `cpu/aggregates.h`. Commits: pbrt fork `deb3ab4` (patch 112);
Punk Ray: the commit with this entry.

**Done:** build nodes carry their subtree's node count (set in `InitLeaf`/`InitInterior`, so
SAH and HLBVH both), so each node's place in the linear array is known and subtrees over 32k
nodes are flattened in parallel. The same layout: renders bit-identical.

**Result:** top-level build 1M splats 0.075 -> 0.057 s, shaderballs 0.155 -> 0.115 s (was 0.18
and 0.42 s before step 19).

**Tried and dropped:** the top nodes' passes (bounds, binning, partition) in parallel chunks
from 256k primitives: slower (shaderballs' root node 17.5 -> 36 ms, likely page faults on the
partition's fresh buffer). The serial top splits are ~25-40 ms of what is left.

**Tests:** `pbrt_test` 471/471 CPU, 472/472 GPU; ASan `PunkRayAPI*`, BVH and aggregate tests
30/30; Typhoon at baseline.

### Step 21 (2026-12-06): layered-material albedo tables 3x faster, filled during the world build, pbrt patch 113

pbrt: `bxdfs.cpp`, `bxdfs.h`, `materials.cpp`, `cpu/render.cpp`, `wavefront/integrator.cpp`,
test `AlbedoTablesWorldBuild`. Commits: pbrt fork `0bcf159` (patch 113); Punk Ray: the commit
with this entry.

**Measured first:** shaderballs' world build in the delegate was 0.85 s, and only 0.16 s of
it was shapes. 0.64 s was the first `punkraylayered` material: it computes the GGX albedo
tables for energy compensation, once per process. So every new render process pays it: the
first viewport render, every husk render.

**Done:**
- The four sums per table entry share one pass over the VNDF samples, in parallel over
  (eta, roughness) rather than over the 25 eta rows only: 0.64 -> 0.21 s. Each sum is
  accumulated in the same order with the same expressions, but GCC's FMA contraction
  differs: up to 6e-6 relative in `albedo`/`albedoIn` (`rt` and sheen are identical).
- Inside a world build (`PunkRayDeferredAlbedo`, CPU and wavefront), materials start the fill
  on a thread of its own, and the build waits for it (and uploads it for GPU runs) once the
  aggregate is made, so the fill overlaps shapes and BVH. Outside a world build (tests,
  in-place material edits) materials fill the tables before returning, as before.
- The table state is a mutex and a ready flag (was a `once_flag`), so tests can reset it.

**Result:** shaderballs' world build in the delegate 0.85 -> 0.29 s. CPU and GPU shaderballs
renders agree (means within 2.5e-5).

**Tests:** `AlbedoTablesWorldBuild`: the tables are ready after a world build with a layered
material (fails if the build doesn't wait) and not filled without one. `pbrt_test` 472/472
CPU, 473/473 GPU; ASan 38/38; Typhoon at baseline (6 transmission renders change by
a few diverging paths: mean abs <= 1.8e-4).

### Correction to step 21's numbers (2026-12-06)

Step 21's "0.85 -> 0.29 s" compared two different scenes. The 0.85 s was measured through a
wrapper script for `PUNKRAY_EXECUTABLE`; the delegate looks for `punkray-imgtool` next to the
executable, didn't find it there, and dropped shaderballs' dome light. The 0.29 s was measured
with the dome light. Measured alike (delegate, CPU, shaderballs world build):

| | dome light | no dome light |
|---|---|---|
| step 20 (before step 21) | 0.96-1.03 s | 0.80-0.85 s |
| step 21 | 0.29-0.30 s | 0.30-0.33 s |
| steps 22 + 23 | 0.27-0.30 s | 0.12-0.13 s |

With the dome light, its serial setup (2048x2048 map read and sampling distribution, ~0.15 s)
comes before the shapes and hid step 21's background fill. Wrapper scripts need
`punkray-imgtool` next to them.

### Step 22 (2026-12-06): shapes' primitives in parallel, pbrt patch 114

pbrt: `scene.cpp`. Commits: pbrt fork `b6be181` (patch 114); Punk Ray: the commit with this
entry.

The keep-shapes world build made each shape's primitives (a `GeometricPrimitive` per triangle)
in a serial loop: 2.9M on shaderballs, 0.057 s. Now in parallel over the shapes
(`GeometricPrimitive`s come from per-thread arenas): 0.008 s. Shaderballs world without the
albedo fill and dome light 0.168 -> 0.12 s.

### Step 23 (2026-12-06): albedo tables made at build time, pbrt patch 115

pbrt: `punkrayalbedo.h` (new), `cmd/punkray_albedo_gen.cpp` (new), `CMakeLists.txt`,
`bxdfs.cpp`, `bxdfs.h`, `materials.cpp`; step 21's changes to `cpu/render.cpp` and
`wavefront/integrator.cpp` reverted. Test `AlbedoTablesBuilt` (replaces
`AlbedoTablesWorldBuild`). Commits: pbrt fork `aa79395` (patch 115); Punk Ray: the commit with
this entry.

**Why:** step 21's fill still cost 0.21 s on all cores per render process, competing with the
shapes and BVH builds where nothing serial hides it (no dome light: world 0.30 s with the fill,
0.12 s without). Jens chose build-time tables over a disk cache or fewer samples.

**Done:** `punkray_albedo_gen`, a host tool built without the GPU definitions (like
`rgb2spec_opt`; stubs for the statistics hooks of `CHECK_RARE`), fills the tables with the code
in `punkrayalbedo.h` (0.4 s) and writes them as hex floats into a generated
`punkrayalbedo_tables.cpp` in the build directory (1.5 MB, not committed).
`PunkRayInitDielectricAlbedo` only uploads the tables for GPU runs. The Charlie and Ashikhmin
helpers moved from `bxdfs.h` to `punkrayalbedo.h`.

**Result:** nothing computed at run time. Every render of a build uses the same tables (step
21's runtime fill depended on how the compiler inlined it). The CPU build's tables are
bit-identical to step 21's; the HIP and ASan builds' differ by up to 2.4e-5 and 8e-5
(other compilers or flags). Shaderballs without a dome light 0.30 -> 0.12-0.13 s (with step
22); with one 0.29 -> 0.27-0.30 s.

**Tests:** `AlbedoTablesBuilt`: sampled entries computed at run time match the built tables
(1e-5 relative) and lookups aren't zero. `pbrt_test` 472/472 CPU, 473/473 GPU; ASan 34/34;
Typhoon at baseline.

**Next:** the dome light's serial setup (~0.15 s on shaderballs).

### Step 24 (2026-12-06): dome light setup in parallel and alongside the shapes, pbrt patch 116

pbrt: `lights.cpp`, `scene.cpp`, `scene.h`, `cpu/render.cpp`, `wavefront/integrator.cpp`,
`util/image.cpp`, `util/sampling.cpp`, `util/sampling.h`. Commits: pbrt fork `4eaccd3` (patch
116); Punk Ray: the commit with this entry.

**Measured first** (shaderballs, 2048x2048 float RGB dome map, ZIP): the light's setup took
~0.15 s, in serial passes the world build waited for before it made any shape. EXR read 35 ms,
infinite and NaN checks 30 ms, working-space conversion 30 ms, channel selection copy 13 ms,
two `PiecewiseConstant2D` 16 ms each, sampling distribution and average 7 ms.

**Done:**
- In parallel over rows: the infinite and NaN checks, the working-space conversion,
  `SelectChannels`' float copy and `PiecewiseConstant2D`'s conditional rows
  (`PunkRayConditionalRows`; each row computed as before). OpenEXR gets a thread count
  (`Imf::setGlobalThreadCount`, up to 16; little gain on this map). All give the same values.
- The world builds (CPU, and wavefront except with OptiX) wait for the lights that aren't area
  lights only after the aggregate (`CreateLights(..., nonAreaLater)`,
  `PunkRayFinishNonAreaLights`): their jobs start when the scene is described, so the map is
  read and prepared while the shapes are built. Lights stay in the same order.
- Tried and dropped: using the read image as it is instead of `SelectChannels`' copy. Image
  readers don't all allocate with the allocator they're given, so on GPU runs the map wasn't
  GPU-visible (`LightsOnlyCommit` hit an illegal memory access).

**Result:** shaderballs' world in the delegate with its dome light 0.27-0.30 -> 0.155-0.165 s
(without it 0.12-0.13 s): the dome now costs little more than the CPU time it shares with the
shapes.

**Tests:** `pbrt_test` 472/472 CPU, 473/473 GPU; ASan (`PunkRayAPI*`, piecewise, image, light
tests) 76/76; Typhoon at baseline, all 380 materials, linking and usdlux renders
byte-identical.

### Fix (2026-12-06): device-mode faults after a one-shot GPU render, pbrt patch 117

pbrt: `gpu/memory.cpp`, `punkrayapi_test.cpp`. Commit: pbrt fork `f7852ca` (patch 117).

Open since P1.1: under `--gpu-memory device`, six `pbrt_test` cases that make a one-shot
render and then an API scene in one process (ParityWithText, ParityWithTextWavefront,
ConvertedScenes, HostText, BuilderParity, TextScene) faulted at address 0 in the API world's
first kernel (closest hits).

**Cause:** the one-shot render's upload freezes the scene arena (later allocations are managed
memory, and the host must not write arena memory). `GPUVisibleNew`'s per-thread buffers still
held the rest of their arena blocks, and the API world's primitives were made in them: written
on the host after the upload, so the device saw zeros. The buffers only started over when an
API world was freed, so the first API world in a process was the one hit. (Unfreezing the
arena at the first API world, tried in P1.1, wasn't enough.)

**Fix:** freezing the arena starts `GPUVisibleNew`'s buffers over (`PunkRayNewAllocators`), and
so does `ArenaReset`, which hands the memory past its mark out again. ParityWithText expects a
material edit to keep the world only without the arena (`CanKeepWorld` rebuilds it there).

**Tests:** `pbrt_test --gpu` 473/473 with `--gpu-memory device`, `managed` and `auto`; CPU
472/472; ASan `PunkRayAPI*` 26/26; Typhoon at baseline.

### Fix (2026-12-06): step 24's dome light distribution race, pbrt patch 118

pbrt: `util/sampling.h`, `util/sampling.cpp`. Commit: pbrt fork `6d384f1` (patch 118).

Found while running PERFPLAN P9's experiment: a CLI render of test_scene (2048x2048 dome map)
gave a different image on every run and sometimes failed a check in
`EqualAreaSquareToSphere`. Step 24 built `PiecewiseConstant2D`'s rows in parallel, each
allocating from the light's allocator; image infinite lights get the scene's per-thread
monotonic buffer (`threadAllocators`), which only one thread may use. Maps under 64k pixels
were still built serially, which is why Typhoon (small dome maps) stayed byte-identical; the
shaderballs image compare planned for step 24 wasn't done, only its timing.

**Fix:** the rows are allocated on the calling thread and filled in parallel
(`PiecewiseConstant1D`'s sized constructor and `PunkRaySet`: the same arithmetic as its
constructor). test_scene: 12 runs, one image, byte-identical to the build from before step 24
(12 runs on the step-24 code: 10 different images, 2 aborts). New test
`PiecewiseConstant2D.PunkRayParallelRowsOneThreadAllocator` fails on the step-24 code.
Suites: CPU 473/473, GPU 474/474, ASan 77/77; Typhoon at baseline, 380 renders byte-identical.

### PERFPLAN P1.6 (2026-12-06): deformation refit, pbrt patch 119

pbrt: `cpu/aggregates.{h,cpp}`, `scene.{h,cpp}`, `shapes.h`, `cpu/render.{h,cpp}`,
`wavefront/{aggregate,integrator,wavefront}.{h,cpp}`, `gpu/hiprt.{h,cpp}`, `punkrayapi.cpp`,
`punkrayclient.h`, `punkrayapi_test.cpp`. Commit: pbrt fork `a3b4354` (patch 119).

A shape whose description differs from the kept one only in the hashes of its "P" and "N"
buffers (Describe records where they are, `shapeGeomAt`) is a deformation. A mesh shape
("trianglemesh", "plymesh") that isn't an emitter, isn't displaced, diced, a graph mesh or
motion-blurred, and that owns its mesh is refit in place:

- The first deformation of a shape remakes it as before (P1.5): its arrays are then its own
  (`ownMeshes`; a move promotes it and clears that).
- Later ones wait for the GPU, make the new shape with `Shape::Create` in temporary memory
  (freed right after), copy its render-space points, normals and tangents into the kept
  `TriangleMesh`, and refit the shape's BVH (`BVHAggregate::PunkRayRefit`: leaves from their
  primitives, interior nodes bottom-up, the top subtrees in parallel). A refit tree whose
  summed interior area is over `PUNKRAY_REFIT_GROWTH` (2) times the first refit's is
  remade. The top level is rebuilt as for any shape edit. GPU runs have no BVH of pbrt's over
  a shape (patch 190), and HIPRT doesn't tell how loose its updated tree is: there the shape's
  primitives in Morton order, from before its first deformation, stand for the tree
  (`BVHAggregate::PunkRayMakeRefitOrder`, patch 200). Embree keeps its own trees good.
- HIPRT keeps each geometry's partition on the host. A refit shape's geometry is updated with
  `hiprtBuildOperationUpdate` from the new vertices and boxes. HIPRT can't update BVHs with
  spatial splits (the `quality` builder), so its first refit builds the geometry with
  `hiprtBuildFlagBitDisableSpatialSplits`, later ones update it.
- `CommitReport::rebuilt` gets "refit" after "shapes". `PUNKRAY_REFIT=0` turns refits off.

**Timings** (commit, `pixelSamples=1`): 2M-triangle grid, CPU 0.17 -> 0.05 s, GPU 0.32 ->
0.11 s (HIPRT update 0.045 s vs a 0.13 s build); shaderballs gold ball (3038 points) CPU
0.016 -> 0.009 s, GPU 0.03 -> 0.021 s. RSS over 41 grid edits is the same as without refit.

**Tests:** new `PunkRayAPI.DeformRefit` (CPU volpath, CPU wavefront, GPU): six deformations,
byte-identical to a cold build, with and without the growth fallback; it fails when the BVH
refit is skipped. CPU 474/474, GPU 475/475 (`auto`, `device`), ASan `PunkRayAPI*` 32/32;
repeated runs identical.

### PERFPLAN P1.6 dicing (2026-12-06): camera moves keep displaced meshes' dicing

Delegate only: `hdPunkRay/{hdPunkRay.h,geom.cpp,mesh.cpp,curves.cpp,renderDelegate.cpp}`, the
Houdini parameter files, README.

Displaced meshes are diced for the camera (pbrt patch 39), and the dice camera was part of
each displaced geom's text key, so every camera move diced them all again (0.24 s CPU,
0.30 s GPU on the displaced shaderball). Now each displaced geom keeps the camera it was diced
for (`HdPunkRayDiceCamera`: pixel size, position, view, window, its text) and its world bounds
(the prim's extent, or its points' when none is authored, under its transform and instances).
Its text key and text use the kept camera while the current one is close for those bounds:

- the pixel footprint at the bounds' nearest point is within 1/(1+t) to (1+t)^2 of the kept
  one (t = `pbrt:dicingCameraTolerance`, default 0.25; finer by more than that dices again,
  coarser only wastes triangles);
- the new screen window's corners, seen from the kept camera, stay inside the kept window
  plus pbrt's 10% margin (where it dices at the full rate), less the move's parallax at the
  nearest point;
- orthographic cameras: only the same camera. t = 0 dices again at every change (as before).

**Timings** (displaced shaderball, camera inside the room, 2 degree orbit steps): commit
0.24-0.31 s -> 3-7 ms; time to the new image CPU 0.45 -> 0.18 s, GPU 0.54 -> 0.28 s. A 6
degree jump dices again. **Images:** at 256 spp the kept dicing's image equals fresh
dicing's for 1-1.5 degree drifts (pbrt's tessellation changes in steps). Typhoon at
baseline, 380 renders byte-identical.

### PERFPLAN P1.7 (2026-12-06): media in place, GPU curves, pbrt patch 120

Delegate: `hdPunkRay/{volume.cpp,hdPunkRay.h}`. pbrt: `punkrayapi.cpp`, `cpu/render.{h,cpp}`, `media.h`, `scene.cpp`, `cpu/aggregates.cpp`,
`gpu/memory.h`, `gpu/hiprt.{h,cpp}`, `punkrayclient.h`, `punkrayapi_test.cpp`.

**Survey first.** Edits of curves, points, splats, implicit surfaces and subdivision meshes
were already made again alone on a kept world (P1.5 takes any static top-level shape; a
subdivision mesh's points edit even refits, P1.6). What still rebuilt the world: volumes (a
medium's parameters and transform were in the world key), and curves on the GPU were slow
enough to look like it.

**Media in place.** A medium's parameters and transform go to `WorldDesc::media` (its type
stays in the key), with where its transform starts (`mediumXformAt`). `CanKeepWorld` lists
the changed ones; `LightsBuild` makes each again in its own memory with `Medium::Create` and
puts it in place of the world's (`PunkRayReplaceCPUMedium`: same class, its bytes copied over
the old object, so shapes, lights and the camera keep pointing to it; the made object is
never destroyed, its memory freed when the medium is made again). A move (only the bytes
after the transform changed) sets the transform alone (`PunkRaySetCPUMediumTransform`; grid,
RGB grid, cloud and NanoVDB media, which keep their bounds and majorants in medium space).
The commit report says "media". Pyro (29 MB VDB) move: commit 34 ms (world) -> 2-3 ms CPU,
~0.12 s (world) -> 7 ms GPU; a pyro material edit makes the NanoVDB medium again (reads the
file): 30-40 ms.

**GPU curves.** The delegate writes one pbrt curve per hair (3000 in the hair example). On
GPU runs every object of a shape was its own `hipMallocManaged` (three per curve segment,
behind one HIP lock): the world took 7.9 s (CPU 0.23 s). Shapes, and their BVHs' node and
primitive arrays, now come from `PunkRayShapeAllocator`: per thread, a bump allocator over
256 KiB blocks of tracked memory (aligned in memory; more than 64 KiB goes to the tracked
memory), started over with `GPUVisibleNew`'s buffers. Freeing an edit's 600 curves had also
been 1290 frees (0.1 s). And HIPRT built a geometry per changed shape after the first edit
(600 curves: 0.22 s; all 3006 at the first edit: 1 s); when building the changed shapes
would cost more than twice one geometry over all prims (about 1000 prims per geometry),
`HiprtShapes::Update` builds that one geometry (`whole`; 30k leaves in 6 ms;
`PUNKRAY_HIPRT_WHOLE=0`: never). Hair GPU world 7.9 -> 0.2 s, a lock's points edit commit
2.1 s -> 0.05 s.

**VDB swaps (delegate, `volume.cpp`).** A field's new file (a VDB sequence's next frame)
didn't reach pbrt: the volume converted its fields only in its own Sync, which Hydra doesn't
call when only a field changed (the field bumped `fieldVersion`, so the text was written
again, with the old file). The volume now keeps its field bindings and resolves them again
when it writes (`_ResolveFields`; converted when the files or grids differ). Swapping the
cloud's VDB: a "media" commit, 7-16 ms after its first conversion.

**Test:** `PunkRayAPI.MediumEdits`: a uniform grid (parameters, and moves with its box), a
homogeneous medium and a NanoVDB fog sphere written by the test (parameters, moves), each at
its own edits, the last image against a cold build's (bit-identical with
`PUNKRAY_PROMOTE=0`; with promotion the moved boxes are instances, `CloseImage` at 64 spp).
CPU volpath and wavefront, GPU. Mutations (no transform set; no copy; each for NanoVDB alone)
fail it.

### PERFPLAN P1.8 (2026-12-06): render-server mode, pbrt patch 121

pbrt fork `a73c83d` (patch 121): `cmd/pbrt.cpp`, `punkrayinproc.h` (new), `cmd/punkrayinproc.map` (new),
`cmd/punkray_inproc_test.cpp` (new), `util/error.{h,cpp}`, `util/parallel.{h,cpp}`,
`gpu/memory.{h,cpp}`, `punkrayapi.{h,cpp}`, `CMakeLists.txt`, test in `punkrayapi_test.cpp`.
Delegate: `hdPunkRay/session.{h,cpp}`, `scripts/build.sh`, README, BUILD_NOTES.

**libpunkray.so.** CMake target `punkray_inproc` (`libpunkray.so`; `libpunkray-hip.so` in
GPU builds) is `pbrt.cpp` built as a shared library with `PUNKRAY_INPROC`. Its two C entry
points (`punkrayinproc.h`): `punkray_inproc_version()` and
`punkray_inproc_serve(argv, fd)`, which runs what `punkray argv... --serve --api` runs, on
the given socket, and returns when its other end closes. pbrt is initialized at the first
call; a later call with other arguments (the display server aside) returns 2, a call while
another runs 3. A version script exports only `punkray_inproc_*`, `--exclude-libs,ALL` and
`-Bsymbolic` keep the statically linked libraries (Ptex, libdeflate, double-conversion,
utf8proc, glfw, ...) and pbrt's own calls inside: `nm -D` shows 2 symbols (6204 without the
script). OpenEXR 3.1, zlib and OIDN stay shared libraries (system sonames; OpenEXR's
namespaces are versioned, and Houdini's are `*_sidefx`). Shared libraries need
position-independent code: `build/pbrt-hip` is configured with
`CMAKE_POSITION_INDEPENDENT_CODE=ON` now, as `build/pbrt` was (`scripts/build.sh` too).

**Deviations to agree on.**
- In-process the host still talks the record stream over a socketpair (a
  `RemoteScene`), not direct `SceneInterface` calls into the library: only C functions
  cross the boundary (no C++ ABI to keep equal between a host's compiler and pbrt's), and
  the path is the one the child process takes, so parity holds by construction. Buffers of
  64 KiB and more already travel as memfd descriptors. Direct calls can come later if the
  stream ever measures as a cost.
- Symbols are hidden at link time (version script), not by compiling pbrt with
  `-fvisibility=hidden`, which would need pbrt's objects twice.

**The delegate.** `PUNKRAY_IN_PROCESS=1` (or the library's path): `_SpawnServe` for the API
loads `lib<executable>.so` from next to pbrt's executable once (`RTLD_LOCAL`), opens a
socketpair and calls `punkray_inproc_serve` on a session thread. The process is "ours"
(`Proc::inproc`, pid = getpid(), which is also what pbrt's display titles and stats carry):
nothing is killed or reaped; killing it closes the connection (after a Commit in flight
returns) and joins the thread. No warm spare. A Stop that pbrt doesn't answer in 2 s (a
Commit in progress) doesn't kill it: the worker won't start that render, and the next
StartApi waits for the Commit. Ignored, with a message, inside Houdini's interactive
application (`/proc/self/exe` named houdini, houdinifx, houdinicore, happrentice, hindie,
hescape): Houdini stays on the child process until ARCHITECTURE.md A6.

**Recoverable errors.** pbrt ends the process in `ErrorExit` (`quick_exit`): a bad or
unused parameter, a missing file, an unknown type. In a render server that would cost the
host. Now, while a `PunkRayRecoverScope` lives (counted, process-wide), `ErrorExit` prints
its message and throws `PunkRayFatalError`. `ParallelFor`/`ParallelFor2D` catch a step's
exception (later steps are skipped) and throw it on the calling thread when the loop is
done; `AsyncJob` keeps it and throws it from `GetResult`/`TryGetResult`. `Scene::Commit`
holds the scope, and on the error: `ThreadPool::Drain` (jobs still running use the
world), the default allocator back to the one from before the API's (when a view lived
at the start, the one from before its capture: the capture may be gone by then), the view
and the world freed, GPU capture sets begun during the commit freed
(`CUDATrackedMemoryResource::CaptureMark`/`FreeCapturesAfter`), and the next Commit is a
full build. The Commit returns "Commit: <pbrt's message>"; over the stream the delegate
reports it as before (it then takes a new server). Still ending the process: `CHECK`
failures, errors during a render, errors on threads outside the pool. Memory a failed
commit leaves behind: about 2 KB (RSS over 240 failing commits against the same loop
without errors, CPU).

**Bug found while testing:** the first `Recover` restored the default allocator it saw at
the start of the Commit. With a view alive that was the view's capture, which `FullBuild`
had already freed: later allocations went to a dead resource, and `LightsOnlyCommit`
crashed after the new test. The test now checks the default allocator at its end.

**Tests:**
- `PunkRayAPI.RecoverableErrors` (CPU volpath and wavefront, GPU auto/device/managed):
  a bad material on the first build; then on a kept world a bad light parameter, a bad
  material parameter, a missing PLY file (read in an async job), a bad shape parameter and
  an unknown shape type (made in a parallel loop). Each Commit returns the error, Render
  refuses, the good scene again is a full build bit-identical to a cold one, and the
  default allocator is the one from before. Mutations (no world freed; the stale allocator)
  fail it.
- `punkray-inproc-test <lib> <exe> <dir> [--gpu]`, a host linking only `punkray_client`:
  the library's image is byte-identical to the executable's (CPU and GPU), an error and the
  render after it, a second session with the same arguments (same image), refused other
  arguments and concurrent sessions, no pbrt symbols visible, and the host's own exported
  `pbrt::RunningThreads` (which aborts) never called by the library. Without the version
  script it fails both of the last two.
- Delegate in hython, shaderballs, 6 light edits, `PUNKRAY_IN_PROCESS=1` vs the child
  process: final images byte-identical on CPU and GPU; no child process (its log stays
  empty).
- `pbrt_test`: CPU 477/477; GPU auto 478/478, device 478/478, managed `PunkRayAPI*` 30/30.
  ASan: the new test, the edit tests and `Parallel.*` clean.
- Typhoon at baseline (34/8/0, 2/2/1, 326/328), 380 renders byte-identical.

### P1 hardening (2026-12-06): long sessions, pbrt patch 122

pbrt patch 122: `punkrayapi.cpp`, `scene.{h,cpp}`, `paramdict.h`, `film.{h,cpp}`,
`base/film.h`, `gpu/memory.h`, `gpu/backend.{h,cpp}`, `util/parallel.{h,cpp}`,
`util/progressreporter.cpp`, `wavefront/integrator.{h,cpp}`, `cmd/pbrt.cpp`; tests in
`punkrayapi_test.cpp`, `util/parallel_test.cpp`. Delegate side: `tests/soak/soak.py` and
`tests/viewport/vp_edits.py` (new), README.

**The soak.** `tests/soak/soak.py` (hython, headless UsdImagingGL) makes random seeded edits
to a scene with every prim kind the delegate edits in place (light intensity, color and
move, material color and roughness, material binding, transform, deformation, curves, an
instancer, camera, visibility, prims added and removed, render settings, renders
interrupted) and every `SOAK_CHECK` edits compares the converged image with a cold render
of the same stage in a new process (mean relative difference under `SOAK_TOL`). It logs per
edit the time, pbrt's RSS, VRAM and GTT, pbrt's pid and a hash of the film
(`soak.csv`, `checks.csv`). `SOAK_SABOTAGE` makes a check fail on purpose (it found a
check comparing a cached layer with itself). An hour each on the binaries of patch 121:
CPU child 21945 edits, GPU child 12172, CPU in-process 25536: no check failed (rel ~1e-5),
but:
- pbrt's CPU process grew linearly, 35 -> 573 MiB (about 27 KB per edit);
- the GPU child crashed twice (the delegate went on with its warm spare): once in
  `ProgressReporter::Done` ("invalid resource handle") and once with a segfault;
- the GPU in-process run ended with a segfault at edit 85 (taking hython with it), not
  reproduced in 2400 edits under gdb afterwards.

**Fixed:**
- *Commits with no render between them crashed* (gdb, a loop of commits): `SetOptions`
  makes the camera and sampler in async jobs, and the next Commit freed the view while the
  camera job still ran. `Impl::SetOptions` now waits for both, and `~BasicScene` (new)
  waits for and deletes every async job it started (`PunkRayKeepJob`;
  `PunkRayWaitJobDone`/`ThreadPool::WaitJobDone`; pbrt never deleted them: ~0.2 KB each).
  The delegate reaches this path when a Stop comes before a render.
- *GPU events:* `ProgressReporter` created a GPU event per sample pass and never destroyed
  them; after some thousands of renders HIP failed. The destructor now waits for the
  recorded ones and destroys all (`gpuEventDestroy`, also on SYCL). `Done()` waited on
  `gpuEvents[gpuEventsFinishedOffset]` while the progress thread advanced that plain `int`
  and queried the same event (a data race, two threads on one HIP event); it now waits for
  the last recorded event only (one stream, so in order) and the index, now atomic, is the
  progress thread's alone.
- *Memory each render left:* a CPU render makes its light sampler and per-thread sampler
  clones with the default allocator; now a per-render `PunkRayCaptureResource`, freed
  after the render (~1.7 KB per render).
- *Scene parameters:* the film, filter, camera and sampler parameters (freed after
  `SetOptions` makes them), the integrator's, accelerator's, materials', area lights',
  textures' (freed with the scene), lights' and media's (freed by their jobs once made),
  and the dictionaries of material, texture and medium edits were never freed (~2-4 KB per
  view rebind or edit). `ParameterDictionary::nOwnedParams` was uninitialized for a
  default-constructed dictionary (an unset accelerator's free then deleted garbage).
- *Small objects pbrt allocated with `new` and never freed:* the scene's per-thread
  `monotonic_buffer_resource` objects and `GPUVisibleNew`'s (now placed in their upstream
  memory), `PunkRayShapeAllocator`'s per-thread resource (now one per thread, started over
  each epoch), each emissive shape's light vector (now in the scene's memory), the film's
  filename string (`Film::PunkRayReleaseStrings`), the wavefront integrator's aggregate
  (`~WavefrontPathIntegrator`, new: ~0.5 KB per GPU world).
- An upstream test read a loop variable out of scope (`ThreadLocal.Consistency`, ASan).

**Found with:** LeakSanitizer on the soak's server (a wrapper as `PUNKRAY_EXECUTABLE`
starts the ASan `punkray` as a grandchild, so the delegate's SIGKILL leaves it to see its
socket close; `PUNKRAY_LSAN_AT_EXIT=1` runs the leak check before `--serve --api`'s
`_Exit`, ASan builds only), and for the HIP build (no ASan) an `LD_PRELOAD` tracker that
keeps a backtrace per live allocation. After the fixes: 300 mixed edits leave the same
48 KB as no edits (two seeds), and every mode of the loop test is flat.

**Test:** `PunkRayAPI.MemoryFlat` (CPU, GPU auto and device): renders only, light edits,
camera moves, commits with no render between them, world rebuilds, 150 each after a
warm-up; glibc's in-use heap floor (the least over the first and the last fifth, at least 10
iterations each) must not grow 96 KB. Ten-iteration windows were flaky: the threads' 1 MiB
malloc blocks can land in one window and not the other, +1 MiB in about half of full-suite
runs. Without the per-render memory it grows 484 KB (renders) and 283 KB (worlds) and
fails. GPU runs also print tracked allocations (flat). `PUNKRAY_MEMFLAT_N` sets the count.

**Live viewport:** `tests/viewport/vp_edits.py` (sun turns frames 1-12, material color
13-24, a cube moves 25-36, a mesh deforms 37-48; one frame every 300 ms, most renders
interrupted) then frame 48 against a cold start at 48 (`VPE_START=48`): same image on CPU
and GPU (means within 1e-4; the CPU and GPU scrubs are equal in the 8-bit flipbook), one
pbrt process for the whole scrub (GPU: plus its spare); picks 7/7.

**Open:**
- Under `--gpu-memory device` a light edit still leaves ~300 bytes of host heap; no
  allocation site in Punk Ray code holds even 40 of them (HIP runtime bookkeeping, spread
  over many stacks).
- An hour each on patch 122 before the `Done()` fix: CPU child 24461 edits, GPU child
  13628, CPU in-process 24181 clean; GPU in-process segfaulted at edit 13779 in
  `hipEventSynchronize` from `ProgressReporter::Done` (hython's GL thread faulted in Mesa
  at the same time). With the fix: GPU in-process 41876 edits (2.25 h) and GPU child 25004
  (1.5 h), no failure. The race is the likely cause but it was never reproduced on demand.
- CPU child RSS creeps (~43 to 52 MiB over 22k edits): not a leak. LSan finds the same
  48 KB after 1500 edits as after 300, and over 10000 edits glibc's in-use heap stays at
  3-5 MB and RSS after `malloc_trim` has no trend (freed memory glibc keeps).
