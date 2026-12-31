# Passes

[Manual](README.md)

Add passes with Render Var LOPs. The **Source Name** decides what a pass holds. Use source type `raw` for the names on this page, and
`lpe` for light path expressions (those starting with `C`). Passes need husk or Houdini; Blender only gets the picture. Light passes come
from `volpath` and the GPU.

## Data

First thing the camera sees; never denoised.

| Source name | Holds |
|---|---|
| `P`, `N`, `Ng` | position, shading normal, geometric normal, in world space |
| `albedo` | surface colour without light |
| `uv` | texture coordinates |
| `depth` | distance along the camera's axis |
| `Af` | coverage |
| `primId`, `instanceId` | which object, which instance |
| `punkray:occlusion` | ambient occlusion |

## Light, split by the first bounce

| Raw name | Expression | Light that first |
|---|---|---|
| `punkray:diffuse` | `C<RD>.*L` | reflects diffusely |
| `punkray:specular` | `C<R[GS]>.*L` | reflects in a highlight or mirror |
| `punkray:diffuseTransmission` | `C<TD>.*L` | goes through leaves, paper, skin |
| `punkray:transmission` | `C<T[GS]>.*L` | goes through glass |
| `punkray:volume` | `CV.*L` | scatters in smoke |
| `punkray:emission` | `CO` | is a lamp or glowing surface seen directly |
| `punkray:background` | | is the sky seen directly |

**These seven add up to the picture.** All but the last two also come as `...Direct` and `...Indirect` (`C<RD>L` and `C<RD>.+L`).

Two parts are also there together: `punkray:directEmission` (`C[LO]`) is emission and background, `punkray:anyDiffuse`
(`CD.*L`) and `punkray:anySpecular` (`C[GS].*L`) are reflection and transmission. `punkray:specular` splits into `punkray:coat`,
`punkray:sheen` and `punkray:baseSpecular`. Don't add a whole and its parts.

**To check the sum:** `punkray:rawBeauty` is the picture before denoising, and `punkray:residual` what the passes leave of it. It should be black.

## Light groups

Name the groups [on the lights](lights.md#light-groups), then ask for:

| Source name | Holds |
|---|---|
| `C.*<L.'key'>` or `punkray:lightgroup:key` | all light from the group `key` |
| `C<RD>.*<L.'key'>` | its part of another pass |
| `punkray:lightgroupOther` | lights without a group |

The groups add up to the picture. Scaling one in comp is exactly the same as changing that light's intensity. Tinting it is close, but not the
same as a coloured light, because the render is spectral.

## Light path expressions

Any other expression works too, up to 16 in a render. Read it from the camera towards the light:

| Symbol | Means |
|---|---|
| `C` | the camera, always first |
| `<RD>` `<RG>` `<RS>` | reflected: diffuse, glossy, mirror |
| `<TD>` `<TG>` `<TS>` | the same, transmitted |
| `V` | scattered in a volume |
| `L`, `O`, `B` | the end: lights and sky, glowing surfaces, the sky alone |
| `.` `[..]` `[^..]` `(a\|b)` | anything, one of, none of, either |
| `*` `+` `?` `{n,m}` | any number, at least one, maybe one, n to m |

| Example | Gives |
|---|---|
| `CDS+L` | caustics |
| `C<TS>+<RD>.*L` | diffuse surfaces seen through glass |
| `C<R.'coat'>.*L` | reflections in the coat |
| `unoccluded;C<RD>L` | direct diffuse light without shadows |

A wrong expression is reported with the character where it goes wrong. As in Karma, `G` on its own in the short forms in the table above
(`C<RG>.*L`) takes mirrors too; in all other expressions `G` and `S` are apart.

### Labels of your own

Built-in labels are `coat`, `sheen`, `base` and `sss` (as in `<T.'sss'>`). Up to four of your own can be used in a render:

- on a MaterialX BSDF node, `string inputs:pbrt:aov = "varnish"` gives `<R.'varnish'>`;
- on a volume, the primvar `pbrt:aov = "smoke"` gives `<V.'smoke'>` for what it scatters and `<O.'smoke'>` for its glow.

## Behind glass

A normal data pass shows the window, not the room behind it. These show what is behind, bent and blurred by the glass:

- `punkray:through:<pass>`, with `P`, `N`, `Ng`, `albedo`, `uv` or `depth`;
- `punkray:throughWeighted:<pass>`: the same, dimmed and tinted by the glass. Use this one at edges against an empty background.

**Passes Through Mirrors** follows reflections in mirrors too. `inputs:pbrt:transmitAovs = 0` on a surface shader makes that glass count as solid.
Splats aren't in these passes.

## Finding problems

| Source name | Holds |
|---|---|
| `punkray:limitLoss` | light removed by the bounce limits per type; costs as much as a render without them |
| `punkray:sampleCount` | samples per pixel, with adaptive sampling |
| `punkray:variance` | how noisy a pixel still is |
| `punkray:pathDepth` | average number of bounces |
| `punkray:time` | seconds per pixel, CPU only |
| `punkray:nan` | share of samples that failed |

## Alpha

Without a dome light, or with one the camera can't see, the background is transparent and the picture's alpha is the coverage. With a visible dome
alpha is 1; use `Af` for the coverage then.
