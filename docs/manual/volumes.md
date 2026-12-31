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
