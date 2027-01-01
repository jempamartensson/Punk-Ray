# Lights

[Manual](README.md) · [Light settings](settings.md#light-settings)

Distant, sphere, rect, disk, cylinder and dome lights work, and so do emissive materials on meshes, points and instances.
Brightness follows USD's definition, checked against USD's reference renderer.

## Brightness

- Exposure is in stops: +1 doubles the light.
- **Normalize** keeps the total light the same when you resize a lamp. Without it, a larger lamp gives more light.
- A **distant light's** size is its angle: 0.53 degrees is the sun. A larger angle gives softer shadows.

Lamps don't block light or cast shadows, and the camera doesn't see them unless you make them visible to primary rays.
A dome light hidden from the camera still lights the scene; the background is then transparent.

## Colour

A light with a **colour temperature** gives off the real spectrum of something glowing that hot, times its colour. Any other
light has an RGB colour turned into a smooth spectrum.

With the ordinary camera you hardly notice. With [film or a real sensor](cameras.md#sensors) it matters: those see a real tungsten
lamp differently from an orange RGB one, so use colour temperatures there.

Daylight isn't quite neutral: ACEScg's white is about 6000 K, so a 6500 K light is slightly blue. Karma hides that by adapting the
colour. To get neutral, use the camera's [white balance](cameras.md#white-balance).

**Spectrum** (`pbrt:spectrum`) chooses by hand:

| Value | Light |
|---|---|
| `auto` | `blackbody` with a colour temperature, else `rgb` |
| `rgb` | the colour, also for a colour temperature |
| `blackbody` | a real glowing body |
| `band` | a narrow band around Wavelength (nm), as wide as Bandwidth: lasers, LEDs, infrared lamps |

**Real Brightness** also gives such a light the brightness of a black body that hot: 117 thousand cd/m² at
1800 K, 51 million at 3200 K. (A candle flame is that hot but mostly see-through: about 10 thousand. See [Fire](volumes.md#fire).) Use it with the camera's ISO, shutter and f-stop, or the picture is far too bright.

## Shaping

Cone angle and softness, focus and IES profiles work on sphere, rect and disk lights. Narrow cones are noisier than wide ones.

## Light and shadow linking

USD's light-link and shadow-link collections, which Houdini's Light Linker writes, choose what a light lights and what casts its
shadows. See the [example](../../examples/linking/README.md).

- `volpath` and the GPU follow links; pbrt's other integrators don't.
- Smoke is lit by every light, whatever the links say.
- At most 64 different collections.

## Light groups

Give lights a **Light Group** name (or use Karma's LPE Tag) and each group gets its own picture, to rebalance in comp without
rendering again. Emissive objects get one through the Render Geometry Settings LOP. How to ask for them is in
[Passes](passes.md#light-groups).

## Fire

Fire in a pyro volume lights the scene as a lamp does (**Fire Lights**, on by default). Off, it is only found by chance, which
is noisier. See [Volumes](volumes.md#fire).
