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

There are two ways. Both need the temperature field in the same `.vdb` file as the density, and in both the fire lights the scene and its own
smoke.

**The Karma Pyro Shader.** Turn on fire in the shader and choose its temperature field. Colour and brightness are what you set.

**Real fire: glowing soot.** The yellow light of a flame is hot soot. Give Punk Ray the soot and its temperature, and colour and brightness follow:

1. Set **Density Is** to `soot`. The density field, times **Amount Scale**, is then the share of space that is soot: about 0.000001 (one part in
   a million) in a candle flame. More soot is brighter, up to the glow of a solid at that heat.
2. Make the temperature kelvin with **Temperature Scale** and **Temperature Offset**. Many simulations run from 0 to 1 or 2: about 1800 kelvin for
   the hottest part is a good start for a yellow flame. Below 650 kelvin soot is black smoke; if nothing is hotter, Punk Ray says so.
3. Set **Metres per Unit**: 0.01 for a scene in centimetres.
4. Mind the brightness. **Fire Brightness** 1 is real: about 10,000 cd/m2 for a candle, more for hotter fire. Use it with real exposure settings on
   the camera and lights with [Real Brightness](lights.md), or lower it in a scene whose lights have a brightness of 1.

- Values over 65504 don't fit in half-float picture files: lower Fire Brightness or the exposure, or write 32-bit files.
- A smoke shader on the volume, Volume Density and the display colour are not used then. Smoke that should be grey needs a volume of its own.
- The blue foot of a flame is glowing gas, not soot. It is not there.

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
| `soot` | the share of space that is soot, for fire: see [Fire](#fire) |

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

## Straight from a simulation

Punk Ray knows these field names. A volume with one of them needs no settings:

| Field | What it is | Goes with |
|---|---|---|
| `bubble_fraction` | share of the water that is air, 0 to 1 | `bubble_radius` |
| `spray_fraction` | share of the air that is water | `droplet_radius` |
| `foam_fraction` | share of space that is foam | `foam_bubble_radius` |
| `soot_fraction` | share of space that is soot: fire | `temperature`, in kelvin |

The radius is in metres, and optional: without it bubbles and foam are 1 millimetre across and drops 0.2. Settings on the object still win, and
**Density Is** `none` turns this off. Each kind needs a volume of its own. For fire, and for a scene that isn't in metres, still set
**Metres per Unit**.

In Houdini, the SOP **Punk Ray Simulation Fields** makes them:

1. Connect the particles of a Whitewater Solver to the first input, the volumes of a pyro simulation to the second, or only one of them.
2. Set **Voxel Size** to about the whitewater scale. The amounts of air and water don't depend on it.
3. Set how much there is. A whitewater simulation doesn't know this, its `pscale` is only the distance between particles, so the tool asks:
   **Air Where Packed** is the share of air where the particles are as close as they get. Judge it by eye.
4. For fire, set **Kelvin per Unit** and **Soot at Density 1**.
5. **Velocities** brings `vel` along for [motion blur](#motion-blur): from the particles' `v`, and from the simulation's `vel`.
6. Bring it into Solaris with a SOP Import: each kind becomes a volume of its own, and the viewport shows it.

**Volumes straight from SOPs** work in the viewport, VDBs and Houdini's own volumes alike, without a file on disk. An edit in SOPs arrives by
itself. husk runs on its own and can't see Houdini's memory: save the scene with a USD ROP, which writes the volumes next to it.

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

## MaterialX volume nodes

Houdini's MtlX Volume (`mtlxvolume`) describes what a volume absorbs, scatters and gives off. Assign it to a volume, or
to a closed mesh, which it then fills evenly with no surface of its own. Karma renders nothing with these nodes, so there is
no Karma picture to compare with; Punk Ray follows MaterialX's definition.

- **MtlX Anisotropic VDF** and **MtlX Absorption VDF** (input `vdf`): absorption and scattering per scene unit.
  Anisotropy bends the scattered light forwards (up to 1) or backwards (down to -1). Two anisotropies added or mixed are
  kept as two lobes.
- **MtlX Uniform EDF** (input `edf`): light given off per scene unit. A glowing gas 2 units deep with colour .4 has a
  brightness of .8. It needs no absorption: a clear gas may glow.
- **Add, Mix, Multiply** combine them.

**Reading the volume's fields.** MtlX Geometry Property Value reads one by name, such as `density` or `temperature`.
Multiply it by a colour and connect it to absorption, scattering or glow. What reads no field follows `density`, so a plain
Anisotropic VDF works on smoke as it is. The glow may follow another field than the smoke, in the same VDB file.

**What doesn't work** is named in a warning: curves, ramps, noise and products of two fields; a constant added to a field;
absorption and scattering from different fields; colour fields; more than two anisotropies (averaged); other EDFs. For fire by
temperature, use glowing soot or the Karma Pyro Shader.

## Motion blur

Turn on motion blur in the render settings, as for everything else. A volume then blurs in two ways, which add up:

- **With its velocities.** Give the volume a field named `vel` (or `velocity`, `v`), in scene units per second, in the same `.vdb` file as the
  density. One vector field or three (`vel.x`, `vel.y`, `vel.z`) both work. Density, temperature and particle size all move with it. A volume only
  sees its own fields: with several volumes, each needs a `vel` of its own.
- **With its own transform**, when the volume prim itself is animated. It blurs along the path, turning included.

**Volume Velocity Scale** (Motion Blur) makes the first kind stronger or weaker; 0 turns it off. Karma's **Volume Velocity Blur Scale** is read too.
**Motion Blur** on the prim turns both off for that volume.

Each ray sees the smoke as it was at that ray's moment: shadows, the light fire gives and the smoke's own glow are all blurred the right way, in
every rendering mode. Every voxel moves in a straight line at its own speed while the shutter is open, and its density stays the same. In a tight,
fast swirl with a long shutter a real path would bend, and this doesn't.

It costs memory for the velocities and some time. Only the velocities where there is smoke or heat are used.

## Volumes that overlap

Overlapping volumes add up: two half-thick smokes in one place look like one full one. A ray can be in 8 at once (fewer in
scenes with very many volumes); past that Punk Ray warns.

A volume that meets glass or liquid with a [dielectric priority](materials.md#liquid-in-a-glass) stays outside it, as smoke doesn't enter a
bottle. For bubbles or sediment *in* the water, turn on **Inside Dielectrics** on the volume.

## Keep in mind

- Keep the camera outside the volume's box: Punk Ray assumes it starts in clear air. With motion blur the box holds the whole move.
- Volumes can't be instanced.
- They aren't in the depth pass and can't be picked in the viewport.
- Path guiding (`volume` or `both`) helps where light reaches fog through a small opening.
- Light links don't apply to smoke: every light lights it.
- For its own pass, set the primvar `pbrt:aov` on the volume: see [Passes](passes.md#labels-of-your-own).
