# Dive bar toilet: a whole room of node-graph materials

A Cornell box turned into a dive bar toilet: tiled walls with stickers and graffiti, a concrete
floor with a puddle, porcelain, metal, glass, wax and leaves, lit by a ceiling panel, a candle, a
UV tube and a red bulkhead lamp.

![Dive bar toilet](dive_bar.png)

Unlike the other examples this one is a Houdini scene: open `dive_bar.hiplc` (Houdini 22, Indie)
and look in `/stage`. Its geometry (`geo/`) and textures (`textures/`) are found next to it.
`render.sh` renders it with husk (`RES=512 SPP=32 ./render.sh` for a quick look).

## What it shows

All 46 materials are OpenPBR surfaces in MaterialX graphs, nearly all in world space without uvs.

| Where | What it uses |
|---|---|
| Tiles | stickers, graffiti and drips projected in world space; each tile's own colour and glaze ripple from primvars (`tile_noise_offset`, `tile_bump_scale`); grime from `ambientocclusion` and height |
| Floor | concrete from noise alone: patches, grain, pale scuffs, hairline cracks (where a noise crosses 0.5), air holes (Worley cells); the puddle is a mask on coat, roughness and bump |
| Tiles, bins, planter, dispenser, lamp and sign frames | `kma_roundededge` under the bump map, so hard polygon edges catch the light |
| Right bin, UV lamp housing, sign frame | wear on the edges: `kma_curvature` (its `convex` output) broken up by noise, mixed into colour and roughness |
| Monstera leaves | cut out by opacity, thin-walled with subsurface light through them, dust where the normal points up |
| Drink | glass, ice and drink overlap: nested dielectric priorities 0, 1 and 2 |
| Lamps | emission that is hotter where the surface faces the camera (`viewdirection`) |

## Notes

- **Edge wear needs reach.** `kma_curvature` counts how much of the surface comes back within
  `maxdistance`, so a blunt corner gives a small value: on the bin 5 cm and a range of 0.05 to
  0.22. On a thin part (the bin's swing lid) a reach longer than the part is thick finds the other
  side and wears all of it; the lid uses 1.5 cm.
- **Colours** are ACEScg numbers, Punk Ray's working space.
- **Origin.** Modelled and textured for this scene. The stickers and graffiti were cut from
  AI-generated sheets; the other textures were made by scripts.
