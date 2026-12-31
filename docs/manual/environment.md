# Environment variables

[Manual](README.md) · set these before starting Houdini, Blender or husk. None is needed for normal work.

## Devices

| Variable | Does |
|---|---|
| `PUNKRAY_DEVICE` | `cpu` or `gpu`, whatever the scene says |
| `PUNKRAY_GPU_BACKEND` | `cuda` or `hip`: use only this kind of GPU |
| `PUNKRAY_OIDN_DEVICE` | where the denoiser runs: `cpu`, `hip` or `default` |
| `PUNKRAY_BVH_QUALITY` | AMD: `fast`, `balanced` (default) or `quality` |

## Caches

Safe to delete while nothing is rendering; they are made again when needed.

| Variable | Holds | Default | Limit |
|---|---|---|---|
| `PUNKRAY_PRODUCT_CACHE` | cut meshes, acceleration structures, dome images | `~/.cache/punkray/products` | 20 GB, `PUNKRAY_PRODUCT_CACHE_GB` |
| `PUNKRAY_TILED_TEXTURES` | textures as tiles, for the CPU | `~/.cache/punkray/tiles` | 20 GB, `PUNKRAY_TILED_TEXTURES_MB` |
| `PUNKRAY_CONVERTED_IMAGES` | converted domes and `.tx`, `.tif`, `.rat` textures | `~/.cache/punkray/converted` | **none**: an 8k sky is 220 MB |
| `PUNKRAY_PHASE_CACHE` | how particles scatter light (`mie` volumes); `0` keeps none | `~/.cache/punkray/phase` | |
| `PUNKRAY_HIPRT_CACHE` | compiled AMD GPU programs | `~/.cache/punkray/hiprt` | |

`0` turns the first two off. `PUNKRAY_TEXTURE_CACHE_MB` limits the textures kept in memory between edits (default a quarter of the RAM).

`PUNKRAY_TMPDIR` is the folder for temporary files, by default the system's. They are removed at the end.

## Finding problems

| Variable | Does |
|---|---|
| `PUNKRAY_KEEP_TMP=1` | keeps the temporary files, with `pbrt.log` |
| `PUNKRAY_DEBUG=1` | prints the passes asked for and each mesh's primvars |
| `PUNKRAY_TIMING=1` | prints where each render's time goes |
| `PUNKRAY_PERSISTENT=0` | starts the renderer anew for every picture: slower, but a crash can't come from what was kept |
| `PUNKRAY_WORLD_IN_PLACE=0` | the same, but only when the scene changes, not the camera |
| `PUNKRAY_SCENE_API=0` | passes scenes as `.pbrt` files |
| `PUNKRAY_HIPRT=0` | AMD: finds hits without HIPRT |
| `PUNKRAY_REVERSED_DEPTH` | `0` or `1`, when the viewport's grid and handles vanish |

## For developers and render servers

`PUNKRAY_EXECUTABLE` (path of the renderer), `PUNKRAY_IN_PROCESS=1` (render inside the host process; ignored in Houdini's interface),
`PUNKRAY_WARM_SPARE=0` (GPU: no second renderer kept ready, saves memory), `PUNKRAY_HIPRT_COMPACT=0`, `PUNKRAY_HIPRT_SLICES`,
`PUNKRAY_BLENDER_PLUGIN_DIR`. Explained in the [build notes](../BUILD_NOTES.md).

The old names starting with `HDPBRT_` still work, with a warning.
