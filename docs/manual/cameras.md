# Cameras

[Manual](README.md) · [Camera settings](settings.md#camera-settings)

Perspective and orthographic cameras work with USD's own attributes. Punk Ray adds real lenses, sensors, white balance and film.
In Houdini these are on the camera's Punk Ray tab. Blender can't set them.

**Units.** USD measures focal length and film size in *tenths of a scene unit*. In a scene in metres, a 50 mm lens is 0.5 and
36 × 24 mm film is 0.36 × 0.24.

## Exposure

Exposure, ISO, shutter time, f-stop and responsivity follow USD's camera model. The defaults leave the picture unchanged.
With `enableExposureCompensation` off, the camera's exposure is ignored.

## Depth of field

Set the camera's f-stop and focus distance. With an f-stop of 0 everything is sharp. Depth of Field in the render settings
turns it off for all cameras. **Aperture Shape** gives the bokeh its shape: `circular`, `pentagon`, `star`, `square`, `gaussian` or an image.

## Real lenses

![A thin lens, a double-Gauss, and two aperture shapes](../../examples/lens/lens.png)

**Lens File** traces every ray through the glass of a real lens, with its vignetting, distortion and bokeh.

- The scene must be in metres.
- The lens decides the focal length; the camera's own is ignored, with a warning if they differ by more than 5%.
- Focus distance, f-stop and film size still come from the camera.
- Brightness is set to that of a pinhole in the middle of the picture, so exposure keeps its meaning.

`tools/lens/prescription2pbrt.py` makes lens files from a patent table or a Zemax `.zmx` file.
The [format](../BUILD_NOTES.md#real-lenses-gpuplan-l6) can hold dispersion, aspheric surfaces and moving focus groups.

## Sensors

**Sensor** (`pbrt:sensor`) decides how light becomes red, green and blue.

| Value | Camera |
|---|---|
| `cie1931` | the standard human eye (default) |
| `canon_eos_5d_mkiv`, `nikon_d850`, `sony_ilce_7m3`, ... | the measured response of 17 real cameras |
| `table` | your own curves: a CSV with `wavelength_nm,r,g,b` in Sensor Curves |
| `film` | a film stock, see below |
| `bands` | three bands you choose, for infrared and false colour |

**Raw Camera RGB** writes the numbers as the camera's raw file has them. See the
[example](../../examples/sensors/README.md).

## White balance

**White Balance** is the colour temperature that comes out neutral, as on a camera: 3200 for tungsten, 5600 for daylight. **Tint** above 0 adds
magenta, for greenish light. A grey card under that light is then grey. 0 is off.

It works with the standard camera, the named ones and tables; not with bands, film or raw RGB.

## Film

![The same shot, digital and on film](../../examples/film/film.png)

With the sensor on `film`, the render records what each layer of the film catches; it isn't a finished picture yet.

1. Choose a **Film Stock** and trim with **Film Exposure** (stops).
2. Judge the look in the viewport through the OCIO config `punkray-film.ocio`, made by `tools/filmsim/make_ocio.py`.
3. Develop the final frame with `tools/filmsim/filmsim.py`: it adds halation, softness and grain, then prints and projects it.

Use colour temperatures on the lights: film sees RGB lights wrongly. **Film UV Cut** stands for the lens and UV filter; without it saturated
reds turn magenta. Punk Ray comes with synthetic stocks only. See the [example](../../examples/film/README.md).

## Infrared

![A garden in visible light and infrared](../../examples/infrared/infrared.png)

Three things are needed:

1. **A camera that sees it:** sensor `bands`. The default bands give false colour; three equal ones at 850 nm give black and white.
2. **Light that has it:** a light with a colour temperature, or a `band` light. RGB lights won't do.
3. **Materials that reflect it:** `pbrt:irReflectance` on the shader or the object; leaves are about 0.6.

The visible picture doesn't change. See the [example](../../examples/infrared/README.md).

## Motion blur

The camera's shutter open and close set the length. See [Motion blur](geometry.md#motion-blur).
