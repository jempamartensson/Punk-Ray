<!-- Written by tools/make_settings_docs.py from tools/make_houdini_ds.py: change the help there. -->
# Settings reference

[Manual](README.md) · every setting on Punk Ray's tabs, with its default.

## Render settings

Attributes on the RenderSettings prim. Houdini: the **Punk Ray** tab of the Render Settings LOP, and the viewport's display options. Blender has [some of them](getting-started.md#blender).

### Render settings: Sampling

**Pixel Samples** · `pbrt:pixelSamples`  
*default 256; slider 1 to 4096*  
Samples per pixel; the render stops there (the viewport refines progressively).

**Adaptive Sampling** · `pbrt:adaptiveSampling`  
*default off*  
Spend the samples where the noise is: Pixel Samples becomes the average, and a pixel gets between the minimum and 4 times the average (a power of two; no such limit with a checkpoint). volpath and the GPU, not with path guiding, path recordings or bakes.

**Adaptive Minimum Samples** · `pbrt:adaptiveMinSamples`  
*default 32; slider 8 to 512*  
Samples every pixel gets before the noise decides. Raise it when small bright details are missed.

**Time Limit (s)** · `pbrt:timeLimit`  
*default 0; slider 0 to 86400*  
Batch renders (husk) stop when the next pass would go past this many seconds, counted over every session of the frame when it resumes from a checkpoint; the image has the samples reached. 0 = no limit.

**CPU Hours Limit** · `pbrt:cpuHoursLimit`  
*default 0; slider 0 to 1000*  
As Time Limit, for pbrt's process CPU time (all threads, every session). GPU renders use little CPU time: give them a time or sample limit. 0 = no limit.

**Checkpoint** · `pbrt:checkpoint`  
*default empty*  
Batch renders (husk) save their state here ($F, $F4: the frame) when they stop, and every Checkpoint Interval while rendering. A later render of the same frame with higher limits continues from it instead of starting over (Resume). A checkpoint from a changed scene or image size is not used: the render starts over and warns. Empty: none.

**Resume** · `pbrt:resume`  
*default on*  
Continue from the checkpoint when it exists and matches the scene.

**Checkpoint Interval (s)** · `pbrt:checkpointInterval`  
*default 300; slider 0 to 3600*  
Seconds between checkpoints while rendering, so a killed job loses at most this much (0 = only at the end).

**Record Paths To** · `pbrt:recordPaths`  
*default empty*  
Batch renders (husk) write their camera paths here ($F, $F4: the frame) instead of computing an image: a .prpaths cache that any light rig can be gathered from afterwards (docs/PATH_CACHE.md). The image is black; first-hit AOVs (depth, normals, albedo) are written. About 100 bytes per sample: 10 GB for 1080p at 64 samples. Empty: a normal render.

**Sampler** · `pbrt:sampler`  
*default `zsobol`; one of `zsobol`, `sobol`, `paddedsobol`, `halton`, `pmj02bn`, `stratified`, `independent`*  
pbrt's sampler.

### Render settings: Device

**Device** · `pbrt:device`  
*default `cpu`; one of `cpu`, `gpu`*  
gpu renders with punkray-hip on an AMD GPU (wavefront integrator; Integrator does not apply). Without punkray-hip or a GPU it falls back to the CPU with a warning.

**GPU Device** · `pbrt:gpuDevice`  
*default -1; slider -1 to 16*  
Which GPU (index as punkray-hip lists it); -1 picks automatically.

### Render settings: Integrator

**Max Depth** · `pbrt:maxDepth`  
*default 5; slider 1 to 64*  
Maximum path length (1 = direct lighting only).

**Max Diffuse Bounces** · `pbrt:maxDiffuse`  
*default -1; slider -1 to 16*  
Diffuse bounces a path may make, counted as Karma does: after the last one it still picks up light directly, so 0 = direct lighting only. Fractions mix: 1.5 = half the paths 1, half 2. -1 = no limit of its own (Max Depth still holds). volpath and the GPU.

**Max Reflections** · `pbrt:maxReflection`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for glossy and mirror reflections. -1 = no limit.

**Max Refractions** · `pbrt:maxRefraction`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for refractions: one glass object takes two. -1 = no limit.

**Max Volume Bounces** · `pbrt:maxVolume`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for scattering in smoke and fog. -1 = no limit.

**Max SSS Bounces** · `pbrt:maxSSS`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for subsurface scattering and light through translucent sheets (leaves, paper). -1 = no limit.

**Use Karma's Limits** · `pbrt:useKarmaLimits`  
*default off*  
Take the limits from the scene's Karma settings (karma:object:diffuselimit and so on; Karma's defaults where unset: diffuse 1, reflection 4, refraction 4, volume 0, SSS 1), to match a Karma render. A limit set above wins, and Max Depth grows to fit while it is at its default, 5. Limits on single objects are followed too.

**Integrator** · `pbrt:integrator`  
*default `volpath`; one of `volpath`, `path`, `bdpt`, `mlt`, `sppm`, `simplepath`, `simplevolpath`, `lightpath`, `ambientocclusion`, `randomwalk`*  
pbrt's integrator. volpath handles media, light linking and all hdPunkRay features.

**Regularize BSDFs** · `pbrt:regularize`  
*default off*  
Roughen near-specular BSDFs after the first diffuse bounce (fewer caustic fireflies, biased).

**Accelerator** · `pbrt:accelerator`  
*default `embree`; one of `embree`, `bvh`*  
How the CPU finds what rays hit: Intel Embree (the default; faster on large scenes) or pbrt's BVH (the same hits within rounding). The GPU always uses HIPRT.

**Round Curves (Embree)** · `pbrt:roundCurves`  
*default off*  
With the embree accelerator: curves are round tubes (their real shape) instead of pbrt's ribbons that face each ray. Shading is unchanged; shadows and occlusion between strands follow the tubes. Slower to trace.

**Path Guiding** · `pbrt:guiding`  
*default `off`; one of `off`, `surface`, `volume`, `both`*  
Learn where light comes from while rendering (Open PGL) and send rays there: less noise where light arrives through small openings or into fog. CPU volpath only; costs ~1.5x per sample, so it only pays where light is hard to find.

**Guiding Training Samples** · `pbrt:guidingTrainingSamples`  
*default 128; slider 0 to 1024*  
Samples per pixel that train the guiding field (they stay in the image).

**Guiding Probability** · `pbrt:guidingProbability`  
*default 0.5; slider 0 to 1*  
How much the guiding field weighs against the BSDF/phase function when choosing a direction.

**Splat Intensity** · `pbrt:splatIntensity`  
*default 1; slider 0 to 10*  
Multiplies the radiance of Gaussian splat captures (UsdVol ParticleField3DGaussianSplat), for matching their exposure to the CG.

**Denoise** · `pbrt:denoise`  
*default off*  
Denoise the finished image with OpenImageDenoise (albedo and normal from the first hit). The viewport shows the noisy image while it refines and the denoised one when done.

### Render settings: Camera

**Depth of Field** · `pbrt:depthOfField`  
*default on*  
Thin-lens depth of field from the camera's fStop and focusDistance.

### Render settings: Motion Blur

**Motion Blur** · `pbrt:motionBlur`  
*default on*  
Transform and deformation blur over the camera's shutter.

**Transform Motion Samples** · `pbrt:xformSamples`  
*default 2; slider 2 to 16*  
Transform keys over the shutter (more than 2 follow curved motion).

**Deformation Motion Samples** · `pbrt:geoSamples`  
*default 2; slider 2 to 16*  
Point-position keys over the shutter for deforming meshes.

### Render settings: Geometry

**Subdivision Level** · `pbrt:subdivLevel`  
*default 2; slider 0 to 6*  
Refinement level for catmullClark/loop meshes (0 = the cage).

**Displacement** · `pbrt:displacement`  
*default on*  
True displacement of meshes by their material's displacement (height maps with uvs).

**Dicing Rate (pixels)** · `pbrt:dicingRate`  
*default 2; slider 0.25 to 16*  
Edge length of displaced triangles on screen, in pixels (smaller = finer, slower). Geometry outside the view is diced 4x more coarsely.

**Dicing Max Triangles** · `pbrt:dicingMaxTriangles`  
*default 20000000; slider 100000 to 1e+08*  
Triangle budget per displaced mesh: past it the mesh is diced more coarsely.

**Dicing Camera Tolerance** · `pbrt:dicingCameraTolerance`  
*default 0.25; slider 0 to 1*  
How far the camera may move before displaced meshes are diced again (interactive renders): a mesh keeps its dicing while its nearest point's pixel size changes by less than this fraction and the view stays within the diced margin. 0 = dice again at every camera change.

**Dicing Camera** · `pbrt:dicingCamera`  
*default empty*  
Camera prim whose view dices displaced meshes (as Karma's Dicing Camera, which is also read when this is empty). Empty: the render camera. Tumbling the viewport then never dices again.

**Freeze Dicing** · `pbrt:freezeDicing`  
*default off*  
Displaced meshes keep the dicing they have while the camera moves (interactive renders). Geometry diced while off screen stays coarse until this is turned off.

### Render settings: Volumes

**Volume Density Scale** · `pbrt:volumeDensity`  
*default 1; slider 0 to 10*  
Density scale for volumes without a pyro shader.

**Volume Albedo** · `pbrt:volumeAlbedo`  
*default 0.9; slider 0 to 1*  
Single-scattering albedo for volumes without a pyro shader.

**Volume Temperature Scale** · `pbrt:volumeTemperatureScale`  
*default 0; slider 0 to 5000*  
Kelvin per unit of a temperature field (0 = no emission) for volumes without a pyro shader.

**Fire Lights** · `pbrt:fireLights`  
*default on*  
Pyro fire also lights surfaces and smoke by direct sampling (fire as a light). Off: fire is found only by rays passing through it, which is noisier on surfaces it lights.

### Render settings: Materials

**Passes Through Mirrors** · `pbrt:throughMirrors`  
*default off*  
The render vars punkray:through:&lt;pass> show what is behind glass. On: also what mirrors reflect.

**Material Preview** · `pbrt:materialPreview`  
*default off*  
Render materials' UsdPreviewSurface (e.g. the preview a Karma Material Builder writes) instead of their MaterialX / Karma graph, to compare.

**Energy-Conserving Rough Surfaces** · `pbrt:energyConservation`  
*default on*  
Rough glass and metal keep the light that bounces more than once inside the rough surface. Off: they lose it and render darker, the look before this setting existed; for shows in progress. Material Layers exact and albedo always keep it: off needs standard.

**Material Layers** · `pbrt:layering`  
*default `exact`; one of `standard`, `exact`, `albedo`*  
How light gets through the layers of MaterialX materials (coat, fuzz, paint, metal). standard: the fast built-in material. exact: light is followed through every layer, for all mixes and BSDF graphs; slower. albedo: each layer is only dimmed by those above it, a fast preview that can be much too bright. A material can choose for itself with an input pbrt:layering.

### Render settings: System

**Threads** · `pbrt:threads`  
*default 0; slider 0 to 256*  
Render threads (0 = all but two cores).

**Export .pbrt Scene To** · `pbrt:exportPath`  
*default empty*  
Also write the pbrt scene (with its PLY meshes) here.

## Camera settings

Attributes on the camera prim. Houdini: the Punk Ray tab of the Camera LOP. Explained in [Cameras](cameras.md).

### Camera settings: Sensor

**Sensor** · `pbrt:sensor`  
*default `cie1931`; one of `cie1931`, `bands`, `film`, `table`, `canon_eos_100d`, `canon_eos_1dx_mkii`, `canon_eos_200d`, `canon_eos_200d_mkii`, `canon_eos_5d`, `canon_eos_5d_mkii`, `canon_eos_5d_mkiii`, `canon_eos_5d_mkiv`, `canon_eos_5ds`, `canon_eos_m`, `hasselblad_l1d_20c`, `nikon_d810`, `nikon_d850`, `sony_ilce_6400`, `sony_ilce_7m3`, `sony_ilce_7rm3`, `sony_ilce_9`*  
cie1931: a color camera (the image in the working color space). bands: the image's R, G and B are three Gaussian spectral responses in nm (360-1100), written raw: infrared false color (default bands), monochrome infrared (three equal bands), ... film: a film stock's layer exposures (pbrt:filmStock). table: measured camera curves from a CSV (pbrt:sensorFile). canon_eos_5d_mkii etc.: pbrt's published camera curves.

**Red Band (center, FWHM nm)** · `pbrt:sensorRed`  
*default 850, 100; slider 360 to 1100; with `pbrt:sensor` = `bands`*  
Spectral response written to the red channel.

**Green Band (center, FWHM nm)** · `pbrt:sensorGreen`  
*default 650, 80; slider 360 to 1100; with `pbrt:sensor` = `bands`*  
Spectral response written to the green channel.

**Blue Band (center, FWHM nm)** · `pbrt:sensorBlue`  
*default 550, 80; slider 360 to 1100; with `pbrt:sensor` = `bands`*  
Spectral response written to the blue channel.

**Sensor Curves (CSV)** · `pbrt:sensorFile`  
*default empty; with `pbrt:sensor` = `table`*  
pbrt:sensor table: wavelength_nm,r,g,b (e.g. the spectral rig's curves.csv); a line "# exposure_k: &lt;DN per unit>" makes the image predict raw digital numbers.

**Raw Camera RGB** · `pbrt:rawSensor`  
*default off*  
Named and table sensors: write camera-native RGB (no fit to the working space), as the camera's raw file holds it. Table sensors are raw unless this is set off.

**White Balance (K)** · `pbrt:whiteBalance`  
*default 0; slider 0 to 12000*  
The colour temperature of the light that comes out neutral, as on a camera: 3200 for tungsten, 5600 for daylight. 0: off (the published cameras are then at 6500). From 4000 K daylight, below that a blackbody. Not for bands, film and raw camera RGB.

**Tint** · `pbrt:tint`  
*default 0; slider -150 to 150*  
Green/magenta part of the white balance, on the scale of raw converters: above 0 more magenta (for greenish light), below 0 greener. Needs White Balance.

**Film Stock** · `pbrt:filmStock`  
*default `punkray_synthetic_negative`; with `pbrt:sensor` = `film`*  
pbrt:sensor film: a stock in data/film (name) or a .json path. The image is the raw layer exposures (0.18 = mid grey): view it through punkray-film.ocio (tools/filmsim/make_ocio.py) and finish it with tools/filmsim/filmsim.py.

**Film Exposure (stops)** · `pbrt:filmExposure`  
*default 0; slider -6 to 6; with `pbrt:sensor` = `film`*  
Exposure trim of the film sensor, in stops.

**Film UV Cut (nm)** · `pbrt:filmUvCut`  
*default 410; slider 0 to 450; with `pbrt:sensor` = `film`*  
The lens and UV filter in front of the film: violet and ultraviolet below this wavelength don't reach it. The eye hardly sees that light but film does, and saturated reds turn magenta with it. 0: no filter.

### Camera settings: Lens

**Lens File** · `pbrt:lensFile`  
*default empty*  
A pbrt lens file (tools/lens/prescription2pbrt.py writes them): renders through the real lens (pbrt realistic camera) with the camera's f-stop and focus distance; the lens sets the focal length (USD's is ignored), the film size is the camera's aperture. The scene must be in meters; as USD specifies, focal length and apertures are in tenths of a scene unit (50 mm = 0.5).

**Aperture Shape** · `pbrt:apertureShape`  
*default `circular`*  
Bokeh shape: circular, pentagon, star, square, gaussian, or an image file.

## Light settings

Attributes on the light prim. Houdini: the Punk Ray tab of light LOPs. Explained in [Lights](lights.md).

### Light settings: Spectrum

**Spectrum** · `pbrt:spectrum`  
*default `auto`; one of `auto`, `rgb`, `blackbody`, `band`*  
auto: blackbody when the light uses a color temperature, else rgb. rgb: the light's color (UsdLux; a color temperature as an RGB on the Planckian locus). blackbody: a spectral black body at the color temperature (infrared included), as bright as a white light, times the color as a filter: a real tungsten or daylight spectrum, which the film and camera sensors see differently from an RGB light. band: a Gaussian at Wavelength with FWHM Bandwidth (nm, 360-1100), carrying the radiant power of a white light of the same intensity, so it can be invisible infrared; ignores color. Textured lights stay RGB.

**Real Brightness** · `pbrt:realBrightness`  
*default off*  
A light with a color temperature is as bright as a real glowing body that hot, in cd/m2 (1800 K: 117 thousand, 3200 K: 51.3 million), times intensity, exposure and color. Normalize Power is ignored: a hot surface is equally bright at any size. Use it with the camera's ISO, shutter and f-stop, or the picture is far too bright. Off: brightness 1, as USD.

**Wavelength (nm)** · `pbrt:wavelength`  
*default 850; slider 360 to 1100; with `pbrt:spectrum` = `band`*  
Peak wavelength of a band light.

**Bandwidth (nm)** · `pbrt:bandwidth`  
*default 40; slider 1 to 400; with `pbrt:spectrum` = `band`*  
Full width at half maximum of a band light.

### Light settings: Motion Blur

**Motion Blur** · `pbrt:motionBlur`  
*default on*  
Motion blur of this light, whatever the render setting says: off, it stands still at the frame; on, it blurs also when Motion Blur is off in the render settings.

**Transform Motion Samples** · `pbrt:xformSamples`  
*default 2; slider 1 to 16*  
Transform keys over the shutter for this light (more than 2 follow curved motion); 1: it stands still.

### Light settings: AOVs

**Light Group** · `pbrt:lightGroup`  
*default empty*  
The light group for light-group AOVs: a render var "C.*&lt;L.'&lt;group>'>" (or raw punkray:lightgroup:&lt;group>) holds this group's light, and lights without a group fill punkray:lightgroupOther; together they sum to the beauty. Karma's LPE Tag (karma:light:lpetag) is read when this is empty.

## Object settings

Constant primvars on geometry, for single objects. Houdini: the Punk Ray tab of the Render Geometry Settings LOP, or a SOP attribute with an underscore (`pbrt_dicingRate` for `primvars:pbrt:dicingRate`). An object without the primvar follows the render setting; the default below is where the tab starts when you switch the setting on.

### Object settings: Infrared

**Infrared Reflectance** · `primvars:pbrt:irReflectance`  
*default 0.6; slider 0 to 1*  
Diffuse reflectance above the red edge for these objects, for infrared renders (pbrt:sensor bands on the camera); overrides the material's. Real leaves reflect about 0.5-0.6 there. The visible image is unchanged.

### Object settings: Displacement

**Dicing Rate (pixels)** · `primvars:pbrt:dicingRate`  
*default 2; slider 0.25 to 16*  
Edge length of these objects' displaced triangles on screen, in pixels; overrides the render setting (smaller = finer, slower). A constant karma:object:dicingquality divides it.

**Dicing Max Triangles** · `primvars:pbrt:dicingMaxTriangles`  
*default 20000000; slider 100000 to 1e+08*  
Triangle budget for each of these displaced meshes; overrides the render setting.

### Object settings: Shading

**Dielectric Priority** · `primvars:pbrt:dielectricPriority`  
*default 0; slider 0 to 16*  
Nested glass and liquids: where closed dielectric objects overlap, the one with the highest priority (0 = highest) owns the overlap. Karma's Dielectric Priority (Karma tab) is read first.

### Object settings: Volume

**Inside Dielectrics** · `primvars:pbrt:insideDielectrics`  
*default off*  
For volumes: also there inside glass and liquids with a dielectric priority (bubbles or sediment in water). Off, the inside of such an object has only its own medium, as smoke doesn't enter glass. Overlapping volumes always add up.

**Phase Function** · `primvars:pbrt:phaseFunction`  
*default `hg`; one of `hg`, `doublehg`, `rayleigh`, `droplets`, `mie`*  
Where a volume scatters light. hg: one lobe (Anisotropy). doublehg: two. rayleigh: particles far smaller than the wavelength (haze, blue smoke). droplets: a quick fit for fog and clouds, 5-50 micrometres. mie: exact for spheres of any size, per wavelength (rainbows, coronas, bubbles).

**Anisotropy** · `primvars:pbrt:anisotropy`  
*default 0; slider -1 to 1*  
hg and doublehg: above 0 scatters forward, below 0 backward.

**Second Anisotropy** · `primvars:pbrt:anisotropy2`  
*default -0.3; slider -1 to 1*  
doublehg: the second lobe.

**Second Weight** · `primvars:pbrt:anisotropy2Weight`  
*default 0.5; slider 0 to 1*  
doublehg: the share of the light that the second lobe scatters.

**Particle** · `primvars:pbrt:particle`  
*default `water`; one of `water`, `bubble`, `custom`*  
mie: water droplets in air, air bubbles in water, or a sphere of the index below.

**Particle Diameter (micrometres)** · `primvars:pbrt:particleDiameter`  
*default 20; slider 1 to 1000*  
droplets and mie: the median size. Fog 5-20, clouds 10-30, drizzle 200, rain 500-2000.

**Particle Size Spread** · `primvars:pbrt:particleSpread`  
*default 0.1; slider 0 to 0.5*  
mie: how much the sizes vary, as a share of the diameter.

**Particle Index** · `primvars:pbrt:particleIndex`  
*default 1.5; slider 1 to 3*  
mie, custom: refractive index against what is around the particles.

**Particle Absorption** · `primvars:pbrt:particleAbsorption`  
*default 0; slider 0 to 1*  
mie, custom: the imaginary part of the index (soot about 0.6).

**Density Is** · `primvars:pbrt:particleAmount`  
*default `none`; one of `none`, `volumefraction`, `number`, `foam`, `soot`*  
For spray, mist, bubbles and foam from a simulation. volumefraction: the density field is the share of space the particles fill. number: how many there are per cubic centimetre. How much the volume scatters and absorbs then follows from the particles (Volume Density, Volume Albedo, the display colour and a smoke shader are not used), and Phase Function should be mie. foam: the density field is the share of space that is foam, bubbles that touch, Particle Diameter across (1000 if not set); Foam Liquid is how wet it is. soot: the density field is the share of space that is soot, which glows at the heat of the temperature field. none: the density is the smoke's thickness.

**Foam Liquid** · `primvars:pbrt:foamLiquid`  
*default 0.05; slider 0 to 0.3*  
Density Is foam: the share of the foam that is liquid. Fresh sea foam 0.1-0.3, drained foam 0.01-0.05. Wetter foam of the same bubbles is whiter.

**Fire Brightness** · `primvars:pbrt:fireBrightness`  
*default 1; slider 0 to 1*  
Density Is soot: 1 is the real brightness in cd/m2 (a candle is about 10000), for a camera with real exposure settings. Lower it for a scene lit by lights of brightness 1.

**Temperature Scale** · `primvars:pbrt:fireTemperatureScale`  
*default 1; slider 0 to 3000*  
Density Is soot: kelvin for each unit of the temperature field, after the offset is taken off. 1 for a field in kelvin; about 2000 for a simulation where 1 is the hottest.

**Temperature Offset** · `primvars:pbrt:fireTemperatureOffset`  
*default 0; slider -300 to 300*  
Density Is soot: taken off the temperature field first; -273.15 for a field in Celsius.

**Amount Scale** · `primvars:pbrt:particleAmountScale`  
*default 1; slider 0 to 10*  
Multiplies the amount, for a field that is not in those units.

**Radius Field** · `primvars:pbrt:particleSizeField`  
*default empty*  
With an amount: the volume's field that holds the particles' radius in scene units (pscale), in the same VDB file. Where it is 0, and without it, Particle Diameter holds.

**Metres per Unit** · `primvars:pbrt:particleMetersPerUnit`  
*default 1; slider 0 to 1*  
With an amount: how long a scene unit is, 0.01 for centimetres.

### Object settings: AOVs

**Light Group** · `primvars:pbrt:lightGroup`  
*default empty*  
The light group of these objects' emission (emissive materials), for light-group AOVs (see the light's pbrt tab).

### Object settings: Motion Blur

**Motion Blur** · `primvars:pbrt:motionBlur`  
*default on*  
Motion blur of these objects, whatever the render setting says: off, they stand still at the frame; on, they blur also when Motion Blur is off in the render settings. Without it Karma's Enable Motion Blur (Karma tab) is read.

**Transform Motion Samples** · `primvars:pbrt:xformSamples`  
*default 2; slider 1 to 16*  
Transform keys over the shutter for these objects (more than 2 follow curved motion, 1 = no transform blur); overrides the render setting. Without it Karma's Transform Time Samples is read.

**Deformation Motion Samples** · `primvars:pbrt:geoSamples`  
*default 2; slider 1 to 16*  
Point-position keys over the shutter for these objects (1 = no deformation blur); overrides the render setting. Without it Karma's Geometry Time Samples is read.

**Volume Velocity Scale** · `primvars:pbrt:velocityBlurScale`  
*default 1; slider 0 to 4*  
How far a volume moves with its velocity field (vel) while the shutter is open: 1 is its real speed, 0 turns this blur off. Without it Karma's Volume Velocity Blur Scale is read.

### Object settings: Limits

**Max Diffuse Bounces** · `primvars:pbrt:maxDiffuse`  
*default -1; slider -1 to 16*  
Diffuse bounces for paths that start on these objects; overrides the render setting (-1 = the render setting). As in Karma, the first object the camera sees, be it a mirror, glass or smoke, sets the limits for the whole path; light the object passes on to others isn't limited. With Use Karma's Limits on, Karma's limits (Karma tab) are read where these are unset.

**Max Reflections** · `primvars:pbrt:maxReflection`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for glossy and mirror reflections.

**Max Refractions** · `primvars:pbrt:maxRefraction`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for refractions (one glass object takes two).

**Max Volume Bounces** · `primvars:pbrt:maxVolume`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for scattering in smoke and fog behind the object.

**Max SSS Bounces** · `primvars:pbrt:maxSSS`  
*default -1; slider -1 to 16*  
As Max Diffuse Bounces, for subsurface scattering and light through translucent sheets.

### Object settings: Curves

**Curves as Tubes** · `primvars:pbrt:curveTessellate`  
*default off*  
Render these curves as real tube meshes (round, or flat strips for curves with normals): true thickness and self-shadowing up close. Curves whose material has displacement always become tubes.

**Tube Sides** · `primvars:pbrt:curveSides`  
*default 8; slider 3 to 64*  
Sides around each tube.

**Tube Steps** · `primvars:pbrt:curveSteps`  
*default 8; slider 1 to 64*  
Rings per curve segment along each tube.
