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

## Spray, mist and bubbles from a simulation

A smoke density says how thick a volume looks. A simulation knows something better: how much water or air is there, and how big the
drops or bubbles are. Set **Density Is** (`primvars:pbrt:particleAmount`) and Punk Ray works out the rest from the particles:

| Density Is | The density field holds |
|---|---|
| `none` (default) | how thick the smoke is |
| `volumefraction` | the share of space the particles fill: 0.001 is a litre in a cubic metre |
| `number` | how many there are per cubic centimetre |
| `foam` | the share of space that is foam: see [below](#piles-of-foam) |

1. Set **Phase Function** to `mie` and **Particle** to `water` (drops in air) or `bubble` (air in water).
2. Set **Particle Diameter**, or name a field with the radius in **Radius Field** (`pbrt:particleSizeField`): in scene units, like
   `pscale`, and in the same VDB file as the density. Where it is 0, Particle Diameter holds.
3. Set **Metres per Unit**: 0.01 for a scene in centimetres.

Typical amounts, as a share of space: cloud 3e-7, sea spray 1e-6 to 1e-4, bubbles under a breaking wave 1e-4 to 1e-2. Small particles do
far more than large ones: the same water in drops half the size scatters twice as much.

- Volume Density, Volume Albedo, the display colour and a smoke shader on the volume are not used then. **Amount Scale** multiplies the
  amount, for a field in other units.
- Bubbles are also inside liquids with a [dielectric priority](materials.md#liquid-in-a-glass), without turning on Inside Dielectrics. Keep the
  field inside the water.
- Houdini's Convert VDB drops values below about 0.00001. Store thin amounts larger (say times 100000) and put the inverse in Amount Scale.
- Light meets each particle alone. Where bubbles touch, use `foam`. In between, from a few percent of
  space up to there, neither is exact.
- With a Radius Field, sizes from 0.05 to 2000 micrometres across have their own scattering pattern; larger ones use that of 2000.
- The first render computes a table for each size it meets, once: with a Radius Field that can take a few minutes.

## Piles of foam

Foam is bubbles that touch, with a little water between them. For foam that is deep or has a shape of its own, use a volume:

1. Set **Density Is** to `foam`. The density field is 1 in the foam and 0 outside, with values in between at a soft edge.
2. Set **Particle Diameter** to the size of the bubbles in micrometres (1000 is a millimetre, and what you get if it isn't set), or use a
   **Radius Field**.
3. Set **Foam Liquid** to how wet it is: 0.1 to 0.3 for fresh foam, 0.01 to 0.05 for foam that has drained.
4. Set **Metres per Unit**, and raise **Max Depth** to 100 or more: light bounces around in foam many times.

Smaller bubbles and wetter foam are whiter. Foam is white in visible light and darkens in the near infrared, where its water absorbs.

For a thin layer on water or sand, use [foam on a surface](materials.md#foam) instead: it is faster and needs no field. Use the volume
where the foam is thicker than about a pixel, or where you see it from the side.

How well this is known: how far light gets in foam was measured for 0.8 to 30% liquid, its absorption for 4 to 20%. Single bubbles don't
show, and foam only a bubble or two thick is a rough estimate.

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
