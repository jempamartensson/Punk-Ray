# Materials

[Manual](README.md) · [Settings reference](settings.md)

## Which shaders work

| Shader | Notes |
|---|---|
| OpenPBR Surface | the best choice for new materials |
| MaterialX Standard Surface | |
| glTF PBR, LAMA shaders | |
| MaterialX BSDF nodes | any graph of them: layer, mix, add |
| Chiang hair BSDF | for [curves](geometry.md#curves) |
| USD Preview Surface | |
| Karma Pyro Shader | for [volumes](volumes.md) |

They can sit in a Karma Material Builder or a MaterialX subnet. Meshes without a material are diffuse in their display colour.

A Karma Material Builder also writes a USD Preview Surface; **Material Preview** (`pbrt:materialPreview`) renders
that one, to compare.

## Layers

A material is a stack: fuzz over a coat over metal or paint. **Material Layers** (`pbrt:layering`) decides how light gets through it:

- `exact` (default) follows the light through every layer. A coat darkens and saturates what is under it, as varnish does on wood.
- `standard` is a fast built-in material. It was the default until 2026-12-30, so older scenes look as they did with it. Coats,
  fuzz and sheen look different from `exact`.
- `albedo` only dims each layer by the ones above. A preview: it can be much too bright.

One material can choose for itself: add `inputs:pbrt:layering` to its surface shader. When a material can't be rendered as
layers, the standard one is used and the log says why.

**Energy-Conserving Rough Surfaces** keeps rough glass and metal from getting too dark. Leave it on; it can be turned off (with
`standard` layers) for shows that started before it existed.

## Textures

`exr`, `png`, `hdr`, `pfm`, `jpg` and `tga` everywhere. In Houdini also `tx`, `tif`, `rat` and `op:` paths to COP nodes, which
update while you edit the COP. UDIM sets work as `<UDIM>`, `<UVTILE>` or `%(UDIM)d`; a missing tile shows the node's fallback.

Set the colour space on the image node: colour for base colour, raw for roughness, normals and height.

## Node graphs

Colour, roughness, emission, opacity and the other inputs can be driven by MaterialX and Karma nodes: noise, ramps, math,
primvars, hex tiling, room maps, ambient occlusion, curvature, rounded edges and so on. Of the 782 pattern nodes Karma
offers, 778 work, on the CPU and the GPU.

Known limits:

- Images inside a graph are read without filtering: noisier far away, the same on average.
- An image's alpha can't be read in a graph.
- Not there yet: `blackbody`, Bezier, B-spline and Hermite ramp keys, OCIO transforms other than linear Rec.709 to
  scene-linear, `kma_light_projection`, `kma_physicallens`.
- The 2D Voronoi noise and Karma Hex Tiling give the same kind of pattern as in Karma, but other cells.

### Data from files

- Karma's **Point Read** reads the nearest points of a `.bgeo` or `.pc` file (Houdini only).
- **Punk Ray VDB Sample** reads a `.vdb`: a grid, for colour from a fluid's temperature, or VDB points. Karma can't render this
  node. See the [example](../../examples/vdbsample/README.md).

## Normal and bump maps

Normal maps, bump maps and graphs into normals all work. Bump heights are in scene units along the normal, as in Karma.

**Filter Normal Map** (`inputs:pbrt:filterNormals`, in the shader's Punk Ray folder) turns bumps smaller than a pixel into roughness.
Skin or hammered metal far away stops sparkling. Off by default, because it isn't for everything: flat parts with edges, such as
tiles, get blurred reflections at a distance. It works on normal map images only.

For bumps large enough to see in the outline, use [displacement](geometry.md#displacement).

## Glass and liquids

![Clear, frosted and coloured glass, opal and a soap bubble](../../examples/transmission/transmission.png)

- Raise **Max Depth** to 32 or more, or glass goes dark.
- Model glass as closed objects, with a real thickness.
- Colour thick glass with the transmission colour *and* depth: it then gets darker where it is thicker.
- Dispersion is real: set OpenPBR's `transmission_dispersion_abbe_number` and `transmission_dispersion_scale`.
- Turn on thin walled for bubbles, windows without thickness, leaves and paper.

### Water

Give a refracting material (transmission 1, not thin walled) **Water** in the shader's Punk Ray folder (`inputs:pbrt:water`). It becomes
real water: measured refraction and absorption for every wavelength. Its colour comes from depth: a glass is clear, a pool turquoise, deep sea
blue. The shader's own colour, IOR and depth settings are not used; roughness and bumps are.

| Water | |
|---|---|
| `pure` | no particles: drinking water, a clean pool |
| `I`, `IA`, `IB`, `II`, `III` | Jerlov's ocean types, clearest to greenest |
| `1C`, `3C`, `5C`, `7C`, `9C` | coast, clear to murky |

Add to any of them:

| Setting | Input | Typical |
|---|---|---|
| Chlorophyll (mg/m3) | `pbrt:waterChlorophyll` | ocean 0.05, coast 1-5, algal bloom 10 and more; greener |
| Dissolved Matter (1/m) | `pbrt:waterDissolved` | coast 0.1-1, brown lakes 5 and more; yellow to brown |
| Sediment (g/m3) | `pbrt:waterSediment` | coast 1-10, muddy river 100 and more; milky |
| Metres per Unit | `pbrt:waterMetersPerUnit` | 1; 0.01 for a scene in centimetres |

- The mesh must be closed, with a bottom and sides: the water is what is inside.
- Murky water scatters light many times: raise Max Depth (30 and more), or it turns too dark.
- Water in a glass: see below.

### Foam

Foam that lies on a surface is a setting of the material, in the **Punk Ray** folder. It works on water, and on any other MaterialX
surface such as wet sand or rock.

| Setting | What it is |
|---|---|
| **Foam** (`pbrt:foamAmount`) | The share of the surface that foam covers, 0 to 1 |
| **Foam Attribute** (`pbrt:foamAttribute`) | A point attribute from 0 to 1, say from a simulation, that multiplies Foam |
| **Foam Thickness (mm)** (`pbrt:foamThickness`) | Thin foam lets the surface show through |
| **Bubble Size (mm)** (`pbrt:foamBubbleSize`) | Smaller bubbles are whiter |
| **Foam Liquid** (`pbrt:foamLiquid`) | How wet it is: fresh 0.1 to 0.3, drained 0.01 to 0.05 |

Partly covered means patches too small to see. To see the patches themselves, give the attribute sharp edges.

- The foam has no thickness of its own in the scene: no edges, and no shadow on the water beside it. For piles of foam, use a
  [volume](volumes.md#piles-of-foam).
- Light comes out where it went in. That holds while the foam is thinner than about a pixel. Very thick layers (100 mm) are also slow.
- Water with foam on it has one roughness; a roughness map is ignored there, and Punk Ray says so.
- Materials with foam always use exact [layers](#layers).

### Liquid in a glass

Where a liquid meets its glass, don't try to make the surfaces match. Let the liquid overlap the glass wall a little and give each
object a **Dielectric Priority**: 0 is the highest, and the object with the highest priority owns the overlap.

| Object | Priority |
|---|---|
| glass | 0 |
| ice | 1 |
| whisky | 2 |

It is on the Render Geometry Settings LOP, on Karma's tab or Punk Ray's. As soon as one object has a priority, every glass-like
object without one counts as 0. See the [example](../../examples/nested/README.md).

## Skin and other translucent materials

Use OpenPBR's or Standard Surface's subsurface inputs. The radius is in scene units: at the wrong scale, skin looks like wax or
like paint. Max SSS Bounces limits it separately. See the [example](../../examples/skin/README.md).

Subsurface on a thin-walled material lets light through, as leaves and paper do.

## Measured colours

`inputs:pbrt:reflectanceSpectrum` on the surface shader names a CSV file with `wavelength_nm,reflectance` rows. It replaces the base
colour with that spectrum, so the material changes with the light as the real one does. For single objects use the primvar of
that name (`pbrt_reflectanceSpectrum` from SOPs).

`inputs:pbrt:irReflectance` sets how much a material reflects beyond the visible, for [infrared](cameras.md#infrared).
Material nodes from before the plugin was installed get these inputs by running
`import punkray_houdini; punkray_houdini.add_material_parms(hou.selectedNodes())` in Houdini's Python shell.
