# Path caches (.prpaths)

`Integrator "volpath" "bool punkrayrecordpaths" true "string punkrayrecordfile" "shot.prpaths"`
writes the camera paths of a render instead of an image (PERFPLAN P14; for neural render
proxies, Punk-Manager A7). The paths use BSDF, phase function and free-flight sampling only:
no light is sampled and none is added. Any light rig can be gathered from the file afterwards.
Without `punkrayrecordfile` the name is the film's, with the extension `.prpaths`.

It records with volpath on the CPU, and with `--wavefront` and `--gpu`. All three give the same
estimate; the random numbers differ.

The film still gets its first-hit AOVs (albedo, normals, depth, ...); its colour is black.

## From husk and Houdini

Set `pbrt:recordPaths` ("Record Paths To" on the Render Settings LOP's Punk Ray tab) to the cache's
path; `$F`, `$F4` is the frame. Each frame of a batch render then writes a cache, on the device
`pbrt:device` names; the viewport ignores the setting. Samples, depth, resolution and time limits
are the render's. Denoising, checkpoints and other integrators don't apply to a recording.

- **The image:** the render still writes its EXR: black, with the first-hit AOVs, and the cache's
  path and size as `punkray:pathCache`.
- **If the cache can't be written:** the reason is in husk's output. Check that the file exists
  rather than husk's exit code: husk can exit with 0 after an error.
- **Lights for a gather:** in world units and the working space (ACEScg by default), USD's
  `intensity` x 2^`exposure` is the radiance (with `normalize` off): `cache.white(intensity)` for a
  white light. Lights without `visibleInPrimaryRay` are hidden from the camera (`camera=False`).
  The camera's exposure is in the cache's `outputResponse`. husk writes colour vars as Rec.709;
  a gather is in the working space. `tests/paths/husk_compare.py` is an example.
- **Light linking:** the cache names the render's visible lights by USD path, each with its link
  bit: `prpaths.Sphere(..., link=cache.link('/World/key'))`; `cache.lights` has them all. Always
  look the bit up: its number can differ between renders of the same scene. Only names and bits are
  stored, not the lights' shapes or colours.

## What a gather does

A path is a chain of vertices. Each vertex but the last carries `w`, the spectral throughput of
the straight segment from it to the next vertex, at the path's four wavelengths. For a light
that a segment reaches (before the next vertex):

    RGB += filterWeight * sum_i( w_i * L(lambda_i) * response(lambda_i) * invPdf_i / 4 )

and a pixel is that sum over its paths divided by the sum of their filter weights.
`tools/pathcache/prpaths.py` is the reference implementation (numpy).

- `w` is constant along a segment, also in coloured media: free flights are sampled with a gray
  majorant, so throughput only changes at collisions, and a null collision that changes it is a
  vertex (type 3). A light may stand anywhere, inside smoke too.
- The cache's paths go through USD-style lights (`interface` shapes), so it doesn't depend on the
  scene's own rig. In a render, a path that reaches such a light's shape ends there, from either
  side (camera rays pass lights hidden from the camera). To match it, a gather drops everything
  behind the nearest light shape on a path. Without that rule every light adds up on its own
  (`ends=False` in `prpaths.py`), as one image per light needs.
- Light linking: a segment leaving a scattering vertex is lit by a light with link bit `b` when
  bit `b` of `linkMasks[link]` is set. Segments before the first scattering vertex (types 1, 2)
  are the camera's: lights hidden from the camera are skipped there.

## File layout (version 1, little endian)

| Part | Content |
|---|---|
| start | `PRPATHS1`, u32 version, u32 header bytes |
| header | JSON, padded with spaces to 8 bytes |
| chunks | each starts on 8 bytes |
| chunk index | u64 file offset per chunk |
| footer | JSON |
| end | u64 offset of the footer, `PRPATHS1` |

The file is written as `<name>.partial` and renamed when complete.

**Header:** `resolution`, `pixelBounds` [x0 y0 x1 y1], `requestedSamplesPerPixel`, `maxDepth`,
`lambdaRange` [360 1100], `worldFromRender` (row-major 4x4; stored positions are in render space,
whose origin is at the camera), and tables at every nanometer of the range: `outputResponse`
(the film's RGB per unit radiance), `illuminant` (the working space's white at luminance 1: pbrt's
`"rgb L" [1 1 1]`), `photopic` (CIE Y; pbrt scales a light's spectrum by 1 / sum(L Y)).
Optional: `lights`, a list of `{"name": "/World/key", "link": 3}` (`null`: it lights everything),
from the integrator's `"string punkrayrecordlights"` and `"integer punkrayrecordlightlinks"` (-1:
everything), which the render delegate writes. Without it the cache doesn't know its lights' bits
(caches from before patch 163, and .pbrt files without those parameters).

**Footer:** `samplesPerPixel` (recorded), `paths`, `vertices`, `truncated` (paths cut at 65535
vertices), `subsurfaceDropped` (paths ended at pbrt's own `subsurface` material), `chunkCount`,
`chunkIndexOffset`, `linkMasks` (64-bit hex strings; index 0 = member of everything).

**Chunk:** u32 `PRCK`, u32 paths n, u32 vertices v, u32 0, f32 bounds[6] (min, max), then arrays:

| Array | Type | Count |
|---|---|---|
| position | u64 | v |
| w | half x 4 | v - n (every vertex but each path's last, in order) |
| wavelengths | u16 x 4 (0..65535 over `lambdaRange`) | n |
| invPdf | half x 4 (0: wavelength terminated by dispersion) | n |
| filterWeight | f32 | n |
| pixel | u16 x 2 | n |
| vertex count | u16 | n |
| link | u16 | v |
| type | u8 | v |

- **Position:** 21 bits per axis (x lowest) over the chunk's bounds. For type 5, a direction:
  octahedral, 32 bits each for x and y.
- **Type:** 0 camera, 1 surface, 2 medium scatter, 3 pass (throughput changes, not a scattering
  event), 4 end, 5 escape. Flag 16: the segment leaving the vertex is inside a subsurface walk's
  object; no light reaches it.
- One path per camera sample, also when the sample has no ray (a single end vertex). The order of
  chunks, and of paths between chunks, differs from run to run.

## Size

70 to 130 bytes per path (camera sample): 18 for the path and 19 per vertex. A 1080p frame
at 64 samples is 9 to 11 GB on typical scenes. Recording takes about as long as rendering. After
the first samples the recorder estimates the size and stops if the disk can't hold it.

## Limits

- Noise: lights are only found by scattered rays, so small lights are noisy in a gather. Nothing
  in the cache is tied to the scene's own lights.
- Delta lights (point, spot, distant without an angle) are never hit: gather them as small shapes.
- Shadow linking isn't in the cache: every surface blocks.
- Where light shapes overlap on screen, a render's shadow rays to the farther light pass the
  nearer one, while its scattered rays end there. A gather ends all paths there.
- Emissive geometry, fire and splats don't add light; render them once with a light group. On the
  wavefront and GPU, scenes with splats are refused.
- pbrt's `subsurface` material isn't supported (Punk Ray's own subsurface walk is): paths end where
  they enter it. `subsurfaceDropped` is -1 on the wavefront and GPU when the scene has one (not
  counted).
- Positions are exact to 1 part in 2 million of a chunk's bounds, which can be the whole scene: a
  10 km backdrop makes that 5 mm.
- No checkpoints or resume, no path guiding, no texture baking.
- Motion blur is recorded (each path at its own time), but the cache doesn't store the time: a
  gather's lights stand still.
