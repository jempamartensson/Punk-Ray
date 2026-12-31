# Batch rendering

[Manual](README.md)

```bash
husk -R HdPunkRayRendererPlugin -s /Render/rendersettings -f 1 -n 100 -V 2 -o 'frame.$F4.exr' scene.usd
```

`-V 1` prints a summary per frame, `-V 2` progress as well, `-V 3` also statistics on rays, geometry and memory. The EXR's metadata records the
settings, samples, times and version that made it.

`PUNKRAY_DEVICE=gpu` (or `cpu`) before the command overrides the scene's device, which helps on a farm.

Punk Post procedurals can be worked out piece by piece while rendering, which saves memory. husk normally expands them before Punk Ray sees them;
`--disable-hydra-generative-procedurals` leaves them to Punk Ray.

## Stop after a time

**Time Limit** (seconds) and **CPU Hours Limit** stop a frame before the next pass would go over. The picture and passes are written with the samples
reached so far. Pixel Samples still applies: whichever comes first.

## Checkpoints: stop now, go on later

Give **Checkpoint** a path, with `$F4` for the frame number. Punk Ray saves its state there when it stops and every 5 minutes on the way. Render the same frame
again with a higher limit and it goes on from there, so a 30-minute preview becomes the start of the final. The result is exactly
that of one long render.

- A checkpoint from a changed scene, size or set of passes isn't used. Punk Ray starts over and says so.
- **A texture changed in place isn't noticed.** Delete the checkpoint, or save the texture under a new name.
- 1080p takes 120 to 300 MB, more with many passes.
- `sppm` and `mlt` ignore limits and checkpoints.

## Path caches: relight without rendering

**Record Paths To** saves the camera's paths instead of a picture, and any light rig can then be worked out from the file. About 100 bytes per
sample: 10 GB for 1080p at 64 samples. See [Path caches](../PATH_CACHE.md).

## Baking textures

Houdini's **Karma Bake LOP** works with Punk Ray: render its settings with `-R HdPunkRayRendererPlugin`. It bakes light, diffuse lighting, normals, positions,
occlusion and coverage into uv space, one image per UDIM tile. It can also bake a detailed mesh onto a simple one: tangent-space normals, displacement and
lighting, with or without a cage.

Not there yet: cavity, curvature, thickness, shader exports and the bake denoiser.

## The .pbrt file

**Export .pbrt Scene To** also writes the scene as pbrt text with its meshes, for `punkray` on the command line or for a bug report.
