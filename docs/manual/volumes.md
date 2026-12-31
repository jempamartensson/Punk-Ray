# Volumes

[Manual](README.md)

![A cloud and a fire](../../examples/volumes/volumes.png)

Volumes are OpenVDB files on disk. Houdini volumes in memory can't be read: write them out first, for example with a File Cache.

## Smoke and clouds

A volume without a material uses the field called `density`, or the first one there is, and three render settings:

| Setting | Default | Does |
|---|---|---|
| Volume Density Scale | 1 | how thick |
| Volume Albedo | 0.9 | how much light is passed on instead of swallowed: soot is low, a cloud nearly 1 |
| Volume Temperature Scale | 0 | makes a `temperature` field glow; kelvin per unit |

Display colour tints it. For anything else use Houdini's **Karma Pyro Shader**. It also names the fields to use. Options of it
that Punk Ray can't translate are listed in the log.

**White clouds need long paths.** Light bounces dozens of times in a cloud. With Max Depth at 5 it is grey; use 64 or more. **Max Volume Bounces**
must then be -1 (no limit) or as high.

## Fire

Turn on fire in the Karma Pyro Shader and choose its temperature field. The field must be in the same `.vdb` file as the density. The fire lights the
scene and its own smoke as a real lamp would.

## Fog, clouds, rainbows: how a volume scatters

The size of the particles decides where the light goes. Set it on the volume, in the **Volume** folder of the Render Geometry Settings LOP:

| Phase Function | For |
|---|---|
| `hg` (default) | anything; Anisotropy above 0 scatters forward, below 0 backward |
| `doublehg` | a forward and a backward lobe |
| `rayleigh` | particles far smaller than the wavelength: haze, blue smoke |
| `droplets` | fog and clouds of 5-50 micrometres: a quick fit, without the fogbow |
| `mie` | exact for spheres of any size, per wavelength: rainbows, fogbows, coronas, bubbles in water |

For `mie`, choose the particle, its median diameter and how much the sizes vary. Water of 700 micrometres gives a rainbow, 30 a white fogbow.
The bow is around the point opposite the sun, so keep the sun behind the camera.

- The first render with a new particle takes a few seconds longer: its table is computed, then kept in `~/.cache/punkray/phase`.
  `PUNKRAY_PHASE_CACHE` names another folder; 0 keeps none.
- `mie` scatters very sharply forward: in thick volumes with a small, bright light it gives stray bright pixels. Use more samples or `droplets`.
- `rayleigh` and `mie` also colour the volume as the particles do: small ones scatter blue most. Volume Albedo and the display colour
  then hold for green light (550 nm), so leave the display colour white.

## Volumes that overlap

Overlapping volumes add up: two half-thick smokes in one place look like one full one. A ray can be in 8 at once (fewer in
scenes with very many volumes); past that Punk Ray warns.

A volume that meets glass or liquid with a [dielectric priority](materials.md#liquid-in-a-glass) stays outside it, as smoke doesn't enter a
bottle. For bubbles or sediment *in* the water, turn on **Inside Dielectrics** on the volume.

## Keep in mind

- Keep the camera outside the volume's box: Punk Ray assumes it starts in clear air.
- Volumes don't blur with motion and can't be instanced.
- They aren't in the depth pass and can't be picked in the viewport.
- Path guiding (`volume` or `both`) helps where light reaches fog through a small opening.
- Light links don't apply to smoke: every light lights it.
- For its own pass, set the primvar `pbrt:aov` on the volume: see [Passes](passes.md#labels-of-your-own).
