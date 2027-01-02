# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
# hython tools/make_houdini_ds.py
# Writes houdini/soho/parameters/HdPunkRayRendererPlugin_{Viewport,Global}.ds from
# SETTINGS below (keep it in step with HdPunkRayRenderDelegate::_Init). Houdini
# finds the files by the Hydra plugin's name on HOUDINI_PATH:
#   _Viewport.ds: the viewport's display options (renderer settings, sent to
#                 the delegate with SetRenderSetting under the decoded name);
#   _Global.ds:   the Render Settings LOP and Edit Properties: each setting is
#                 a "pbrt:..." attribute on the RenderSettings prim, which
#                 Houdini (viewport and husk) hands to the delegate;
#   _Light.ds, _Camera.ds: a pbrt tab on light and camera LOPs ("pbrt:..."
#                 attributes on those prims, read by HdPunkRayLight / HdPunkRayCamera);
#   _Geometry.ds: a pbrt tab on the Render Geometry Settings LOP (primvars).
# Houdini has no such file for materials: see scripts/python/punkray_houdini.py.
# Parm names are the setting names encoded with hou.text.encodeParm.
import os
import hou

here = os.path.dirname(os.path.abspath(__file__))
outdir = os.path.join(here, '..', 'houdini', 'soho', 'parameters')

# name, label, type (int/float/bool/string/menu), default, range or menu, category, help
SETTINGS = [
    ('pbrt:pixelSamples', 'Pixel Samples', 'int', 256, (1, 4096), 'Sampling',
     'Samples per pixel; the render stops there (the viewport refines progressively).'),
    ('pbrt:adaptiveSampling', 'Adaptive Sampling', 'bool', False, None, 'Sampling',
     'Spend the samples where the noise is: Pixel Samples becomes the average, and a pixel gets '
     'between the minimum and 4 times the average (a power of two; no such limit with a '
     'checkpoint). volpath and the GPU, not with path guiding, path recordings or bakes.'),
    ('pbrt:adaptiveMinSamples', 'Adaptive Minimum Samples', 'int', 32, (8, 512), 'Sampling',
     'Samples every pixel gets before the noise decides. Raise it when small bright details are '
     'missed.'),
    ('pbrt:timeLimit', 'Time Limit (s)', 'float', 0.0, (0, 86400), 'Sampling',
     'Batch renders (husk) stop when the next pass would go past this many seconds, counted over '
     'every session of the frame when it resumes from a checkpoint; the image has the samples '
     'reached. 0 = no limit.'),
    ('pbrt:cpuHoursLimit', 'CPU Hours Limit', 'float', 0.0, (0, 1000), 'Sampling',
     "As Time Limit, for pbrt's process CPU time (all threads, every session). GPU renders use "
     'little CPU time: give them a time or sample limit. 0 = no limit.'),
    ('pbrt:checkpoint', 'Checkpoint', 'file', '', None, 'Sampling',
     'Batch renders (husk) save their state here ($F, $F4: the frame) when they stop, and every '
     'Checkpoint Interval while rendering. A later render of the same frame with higher limits '
     'continues from it instead of starting over (Resume). A checkpoint from a changed scene or '
     'image size is not used: the render starts over and warns. Empty: none.'),
    ('pbrt:resume', 'Resume', 'bool', True, None, 'Sampling',
     'Continue from the checkpoint when it exists and matches the scene.'),
    ('pbrt:checkpointInterval', 'Checkpoint Interval (s)', 'float', 300.0, (0, 3600), 'Sampling',
     'Seconds between checkpoints while rendering, so a killed job loses at most this much '
     '(0 = only at the end).'),
    ('pbrt:recordPaths', 'Record Paths To', 'file', '', None, 'Sampling',
     'Batch renders (husk) write their camera paths here ($F, $F4: the frame) instead of '
     'computing an image: a .prpaths cache that any light rig can be gathered from afterwards '
     '(docs/PATH_CACHE.md). The image is black; first-hit AOVs (depth, normals, albedo) are '
     'written. About 100 bytes per sample: 10 GB for 1080p at 64 samples. Empty: a normal '
     'render.'),
    ('pbrt:sampler', 'Sampler', 'menu', 'zsobol',
     ['zsobol', 'sobol', 'paddedsobol', 'halton', 'pmj02bn', 'stratified', 'independent'],
     'Sampling', "pbrt's sampler."),
    ('pbrt:device', 'Device', 'menu', 'cpu', ['cpu', 'gpu'], 'Device',
     'gpu renders with punkray-hip on an AMD GPU (wavefront integrator; Integrator does not apply). '
     'Without punkray-hip or a GPU it falls back to the CPU with a warning.'),
    ('pbrt:gpuDevice', 'GPU Device', 'int', -1, (-1, 16), 'Device',
     'Which GPU (index as punkray-hip lists it); -1 picks automatically.'),
    ('pbrt:maxDepth', 'Max Depth', 'int', 5, (1, 64), 'Integrator',
     'Maximum path length (1 = direct lighting only).'),
    ('pbrt:maxDiffuse', 'Max Diffuse Bounces', 'float', -1.0, (-1, 16), 'Integrator',
     'Diffuse bounces a path may make, counted as Karma does: after the last one it still picks up '
     'light directly, so 0 = direct lighting only. Fractions mix: 1.5 = half the paths 1, half 2. '
     '-1 = no limit of its own (Max Depth still holds). volpath and the GPU.'),
    ('pbrt:maxReflection', 'Max Reflections', 'float', -1.0, (-1, 16), 'Integrator',
     'As Max Diffuse Bounces, for glossy and mirror reflections. -1 = no limit.'),
    ('pbrt:maxRefraction', 'Max Refractions', 'float', -1.0, (-1, 16), 'Integrator',
     'As Max Diffuse Bounces, for refractions: one glass object takes two. -1 = no limit.'),
    ('pbrt:maxVolume', 'Max Volume Bounces', 'float', -1.0, (-1, 16), 'Integrator',
     'As Max Diffuse Bounces, for scattering in smoke and fog. -1 = no limit.'),
    ('pbrt:maxSSS', 'Max SSS Bounces', 'float', -1.0, (-1, 16), 'Integrator',
     'As Max Diffuse Bounces, for subsurface scattering and light through translucent sheets '
     '(leaves, paper). -1 = no limit.'),
    ('pbrt:useKarmaLimits', "Use Karma's Limits", 'bool', False, None, 'Integrator',
     "Take the limits from the scene's Karma settings (karma:object:diffuselimit and so on; Karma's "
     'defaults where unset: diffuse 1, reflection 4, refraction 4, volume 0, SSS 1), to match a '
     'Karma render. A limit set above wins, and Max Depth grows to fit while it is at its default, 5. Limits on '
     'single objects are followed too.'),
    ('pbrt:integrator', 'Integrator', 'menu', 'volpath',
     ['volpath', 'path', 'bdpt', 'mlt', 'sppm', 'simplepath', 'simplevolpath', 'lightpath',
      'ambientocclusion', 'randomwalk'],
     'Integrator', "pbrt's integrator. volpath handles media, light linking and all hdPunkRay features."),
    ('pbrt:regularize', 'Regularize BSDFs', 'bool', False, None, 'Integrator',
     'Roughen near-specular BSDFs after the first diffuse bounce (fewer caustic fireflies, biased).'),
    ('pbrt:accelerator', 'Accelerator', 'menu', 'embree', ['embree', 'bvh'], 'Integrator',
     "How the CPU finds what rays hit: Intel Embree (the default; faster on large scenes) or "
     "pbrt's BVH (the same hits within rounding). The GPU always uses HIPRT."),
    ('pbrt:roundCurves', 'Round Curves (Embree)', 'bool', False, None, 'Integrator',
     'With the embree accelerator: curves are round tubes (their real shape) instead of pbrt\'s '
     'ribbons that face each ray. Shading is unchanged; shadows and occlusion between strands '
     'follow the tubes. Slower to trace.'),
    ('pbrt:guiding', 'Path Guiding', 'menu', 'off', ['off', 'surface', 'volume', 'both'],
     'Integrator', 'Learn where light comes from while rendering (Open PGL) and send rays there: '
     'less noise where light arrives through small openings or into fog. CPU volpath only; '
     'costs ~1.5x per sample, so it only pays where light is hard to find.'),
    ('pbrt:guidingTrainingSamples', 'Guiding Training Samples', 'int', 128, (0, 1024),
     'Integrator', 'Samples per pixel that train the guiding field (they stay in the image).'),
    ('pbrt:guidingProbability', 'Guiding Probability', 'float', 0.5, (0.0, 1.0), 'Integrator',
     "How much the guiding field weighs against the BSDF/phase function when choosing a "
     "direction."),
    ('pbrt:splatIntensity', 'Splat Intensity', 'float', 1.0, (0.0, 10.0), 'Integrator',
     'Multiplies the radiance of Gaussian splat captures (UsdVol ParticleField3DGaussianSplat), '
     'for matching their exposure to the CG.'),
    ('pbrt:denoise', 'Denoise', 'bool', False, None, 'Integrator',
     'Denoise the finished image with OpenImageDenoise (albedo and normal from the first hit). '
     'The viewport shows the noisy image while it refines and the denoised one when done.'),
    ('pbrt:depthOfField', 'Depth of Field', 'bool', True, None, 'Camera',
     "Thin-lens depth of field from the camera's fStop and focusDistance."),
    ('pbrt:motionBlur', 'Motion Blur', 'bool', True, None, 'Motion Blur',
     "Transform and deformation blur over the camera's shutter."),
    ('pbrt:xformSamples', 'Transform Motion Samples', 'int', 2, (2, 16), 'Motion Blur',
     'Transform keys over the shutter (more than 2 follow curved motion).'),
    ('pbrt:geoSamples', 'Deformation Motion Samples', 'int', 2, (2, 16), 'Motion Blur',
     'Point-position keys over the shutter for deforming meshes.'),
    ('pbrt:subdivLevel', 'Subdivision Level', 'int', 2, (0, 6), 'Geometry',
     'Refinement level for catmullClark/loop meshes (0 = the cage).'),
    ('pbrt:displacement', 'Displacement', 'bool', True, None, 'Geometry',
     "True displacement of meshes by their material's displacement (height maps with uvs)."),
    ('pbrt:dicingRate', 'Dicing Rate (pixels)', 'float', 2.0, (0.25, 16), 'Geometry',
     'Edge length of displaced triangles on screen, in pixels (smaller = finer, slower). Geometry '
     'outside the view is diced 4x more coarsely.'),
    ('pbrt:dicingMaxTriangles', 'Dicing Max Triangles', 'int', 20000000, (100000, 100000000),
     'Geometry', 'Triangle budget per displaced mesh: past it the mesh is diced more coarsely.'),
    ('pbrt:dicingCameraTolerance', 'Dicing Camera Tolerance', 'float', 0.25, (0, 1), 'Geometry',
     'How far the camera may move before displaced meshes are diced again (interactive '
     "renders): a mesh keeps its dicing while its nearest point's pixel size changes by less "
     'than this fraction and the view stays within the diced margin. 0 = dice again at every '
     'camera change.'),
    ('pbrt:dicingCamera', 'Dicing Camera', 'string', '', None, 'Geometry',
     'Camera prim whose view dices displaced meshes (as Karma\'s Dicing Camera, which is also '
     'read when this is empty). Empty: the render camera. Tumbling the viewport then never '
     'dices again.'),
    ('pbrt:freezeDicing', 'Freeze Dicing', 'bool', False, None, 'Geometry',
     'Displaced meshes keep the dicing they have while the camera moves (interactive renders). '
     'Geometry diced while off screen stays coarse until this is turned off.'),
    ('pbrt:volumeDensity', 'Volume Density Scale', 'float', 1.0, (0, 10), 'Volumes',
     'Density scale for volumes without a pyro shader.'),
    ('pbrt:volumeAlbedo', 'Volume Albedo', 'float', 0.9, (0, 1), 'Volumes',
     'Single-scattering albedo for volumes without a pyro shader.'),
    ('pbrt:volumeTemperatureScale', 'Volume Temperature Scale', 'float', 0.0, (0, 5000), 'Volumes',
     'Kelvin per unit of a temperature field (0 = no emission) for volumes without a pyro shader.'),
    ('pbrt:fireLights', 'Fire Lights', 'bool', True, None, 'Volumes',
     'Pyro fire also lights surfaces and smoke by direct sampling (fire as a light). Off: fire '
     'is found only by rays passing through it, which is noisier on surfaces it lights.'),
    ('pbrt:throughMirrors', 'Passes Through Mirrors', 'bool', False, None, 'Materials',
     'The render vars punkray:through:<pass> show what is behind glass. On: also what mirrors reflect.'),
    ('pbrt:materialPreview', 'Material Preview', 'bool', False, None, 'Materials',
     "Render materials' UsdPreviewSurface (e.g. the preview a Karma Material Builder writes) "
     'instead of their MaterialX / Karma graph, to compare.'),
    ('pbrt:energyConservation', 'Energy-Conserving Rough Surfaces', 'bool', True, None, 'Materials',
     'Rough glass and metal keep the light that bounces more than once inside the rough '
     'surface. Off: they lose it and render darker, the look before this setting existed; for '
     'shows in progress. Material Layers exact and albedo always keep it: off needs standard.'),
    ('pbrt:layering', 'Material Layers', 'menu', 'exact', ['standard', 'exact', 'albedo'], 'Materials',
     'How light gets through the layers of MaterialX materials (coat, fuzz, paint, metal). standard: '
     'the fast built-in material. exact: light is followed through every layer, for all mixes and '
     'BSDF graphs; slower. albedo: each layer is only dimmed by those above it, a fast preview that '
     'can be much too bright. A material can choose for itself with an input pbrt:layering.'),
    ('pbrt:threads', 'Threads', 'int', 0, (0, 256), 'System',
     'Render threads (0 = all but two cores).'),
    ('pbrt:exportPath', 'Export .pbrt Scene To', 'file', '', None, 'System',
     'Also write the pbrt scene (with its PLY meshes) here.'),
]

# Per-prim properties (same tuple layout; an optional 8th item: the setting this
# one shows with, as (name, value)).
LIGHT_SETTINGS = [
    ('pbrt:spectrum', 'Spectrum', 'menu', 'auto', ['auto', 'rgb', 'blackbody', 'band'], 'Spectrum',
     'auto: blackbody when the light uses a color temperature, else rgb. rgb: the light\'s color '
     '(UsdLux; a color temperature as an RGB on the Planckian locus). blackbody: a spectral black '
     'body at the color temperature (infrared included), as bright as a white light, times the '
     'color as a filter: a real tungsten or daylight spectrum, which the film and camera sensors '
     'see differently from an RGB light. band: a Gaussian at Wavelength with FWHM Bandwidth (nm, '
     '360-1100), carrying the radiant power of a white light of the same intensity, so it can be '
     'invisible infrared; ignores color. Textured lights stay RGB.'),
    ('pbrt:realBrightness', 'Real Brightness', 'bool', False, None, 'Spectrum',
     'A light with a color temperature is as bright as a real glowing body that hot, in cd/m2 '
     '(1800 K: 117 thousand, 3200 K: 51.3 million), times intensity, exposure and color. Normalize '
     'Power is ignored: a hot surface is equally bright at any size. Use it with the camera\'s '
     'ISO, shutter and f-stop, or the picture is far too bright. Off: brightness 1, as USD.'),
    ('pbrt:wavelength', 'Wavelength (nm)', 'float', 850.0, (360, 1100), 'Spectrum',
     'Peak wavelength of a band light.', ('pbrt:spectrum', 'band')),
    ('pbrt:bandwidth', 'Bandwidth (nm)', 'float', 40.0, (1, 400), 'Spectrum',
     'Full width at half maximum of a band light.', ('pbrt:spectrum', 'band')),
    ('pbrt:motionBlur', 'Motion Blur', 'bool', True, None, 'Motion Blur',
     'Motion blur of this light, whatever the render setting says: off, it stands still at the '
     'frame; on, it blurs also when Motion Blur is off in the render settings.'),
    ('pbrt:xformSamples', 'Transform Motion Samples', 'int', 2, (1, 16), 'Motion Blur',
     "Transform keys over the shutter for this light (more than 2 follow curved motion); 1: it "
     'stands still.'),
    ('pbrt:lightGroup', 'Light Group', 'string', '', None, 'AOVs',
     'The light group for light-group AOVs: a render var "C.*<L.\'<group>\'>" (or raw '
     'punkray:lightgroup:<group>) holds this group\'s light, and lights without a group fill '
     'punkray:lightgroupOther; together they sum to the beauty. Karma\'s LPE Tag '
     '(karma:light:lpetag) is read when this is empty.'),
]
CAMERA_SETTINGS = [
    ('pbrt:sensor', 'Sensor', 'menu', 'cie1931', ['cie1931', 'bands', 'film', 'table'] + ['canon_eos_100d', 'canon_eos_1dx_mkii', 'canon_eos_200d', 'canon_eos_200d_mkii', 'canon_eos_5d', 'canon_eos_5d_mkii', 'canon_eos_5d_mkiii', 'canon_eos_5d_mkiv', 'canon_eos_5ds', 'canon_eos_m', 'hasselblad_l1d_20c', 'nikon_d810', 'nikon_d850', 'sony_ilce_6400', 'sony_ilce_7m3', 'sony_ilce_7rm3', 'sony_ilce_9'], 'Sensor',
     'cie1931: a color camera (the image in the working color space). bands: the image\'s R, G '
     'and B are three Gaussian spectral responses in nm (360-1100), written raw: infrared false '
     'color (default bands), monochrome infrared (three equal bands), ... film: a film stock\'s '
     'layer exposures (pbrt:filmStock). table: measured camera curves from a CSV '
     '(pbrt:sensorFile). canon_eos_5d_mkii etc.: pbrt\'s published camera curves.'),
    ('pbrt:sensorRed', 'Red Band (center, FWHM nm)', 'float2', (850.0, 100.0), (360, 1100), 'Sensor',
     'Spectral response written to the red channel.', ('pbrt:sensor', 'bands')),
    ('pbrt:sensorGreen', 'Green Band (center, FWHM nm)', 'float2', (650.0, 80.0), (360, 1100),
     'Sensor', 'Spectral response written to the green channel.', ('pbrt:sensor', 'bands')),
    ('pbrt:sensorBlue', 'Blue Band (center, FWHM nm)', 'float2', (550.0, 80.0), (360, 1100),
     'Sensor', 'Spectral response written to the blue channel.', ('pbrt:sensor', 'bands')),
    ('pbrt:sensorFile', 'Sensor Curves (CSV)', 'file', '', None, 'Sensor',
     'pbrt:sensor table: wavelength_nm,r,g,b (e.g. the spectral rig\'s curves.csv); a line '
     '"# exposure_k: <DN per unit>" makes the image predict raw digital numbers.',
     ('pbrt:sensor', 'table')),
    ('pbrt:rawSensor', 'Raw Camera RGB', 'bool', False, None, 'Sensor',
     'Named and table sensors: write camera-native RGB (no fit to the working space), as '
     'the camera\'s raw file holds it. Table sensors are raw unless this is set off.'),
    ('pbrt:whiteBalance', 'White Balance (K)', 'float', 0.0, (0, 12000), 'Sensor',
     'The colour temperature of the light that comes out neutral, as on a camera: 3200 for '
     'tungsten, 5600 for daylight. 0: off (the published cameras are then at 6500). From 4000 K '
     'daylight, below that a blackbody. Not for bands, film and raw camera RGB.'),
    ('pbrt:tint', 'Tint', 'float', 0.0, (-150, 150), 'Sensor',
     'Green/magenta part of the white balance, on the scale of raw converters: above 0 more '
     'magenta (for greenish light), below 0 greener. Needs White Balance.'),
    ('pbrt:filmStock', 'Film Stock', 'string', 'punkray_synthetic_negative', None, 'Sensor',
     'pbrt:sensor film: a stock in data/film (name) or a .json path. The image is the raw layer '
     'exposures (0.18 = mid grey): view it through punkray-film.ocio (tools/filmsim/make_ocio.py) '
     'and finish it with tools/filmsim/filmsim.py.', ('pbrt:sensor', 'film')),
    ('pbrt:filmExposure', 'Film Exposure (stops)', 'float', 0.0, (-6, 6), 'Sensor',
     'Exposure trim of the film sensor, in stops.', ('pbrt:sensor', 'film')),
    ('pbrt:filmUvCut', 'Film UV Cut (nm)', 'float', 410.0, (0, 450), 'Sensor',
     'The lens and UV filter in front of the film: violet and ultraviolet below this wavelength '
     'don\'t reach it. The eye hardly sees that light but film does, and saturated reds turn '
     'magenta with it. 0: no filter.', ('pbrt:sensor', 'film')),
    ('pbrt:lensFile', 'Lens File', 'file', '', None, 'Lens',
     'A pbrt lens file (tools/lens/prescription2pbrt.py writes them): renders through the real '
     'lens (pbrt realistic camera) with the camera\'s f-stop and focus distance; the lens sets '
     'the focal length (USD\'s is ignored), the film size is the camera\'s aperture. '
     'The scene must be in meters; as USD specifies, focal length and apertures are in tenths of '
     'a scene unit (50 mm = 0.5).'),
    ('pbrt:apertureShape', 'Aperture Shape', 'string', 'circular', None, 'Lens',
     'Bokeh shape: circular, pentagon, star, square, gaussian, or an image file.'),
]

# Render Geometry Settings LOP: primvars on geometry prims.
GEOMETRY_SETTINGS = [
    ('primvars:pbrt:irReflectance', 'Infrared Reflectance', 'float', 0.6, (0, 1), 'Infrared',
     'Diffuse reflectance above the red edge for these objects, for infrared renders '
     '(pbrt:sensor bands on the camera); overrides the material\'s. Real leaves reflect about '
     '0.5-0.6 there. The visible image is unchanged.'),
    ('primvars:pbrt:dicingRate', 'Dicing Rate (pixels)', 'float', 2.0, (0.25, 16), 'Displacement',
     'Edge length of these objects\' displaced triangles on screen, in pixels; overrides the '
     'render setting (smaller = finer, slower). A constant karma:object:dicingquality divides it.'),
    ('primvars:pbrt:dicingMaxTriangles', 'Dicing Max Triangles', 'int', 20000000,
     (100000, 100000000), 'Displacement',
     'Triangle budget for each of these displaced meshes; overrides the render setting.'),
    ('primvars:pbrt:dielectricPriority', 'Dielectric Priority', 'int', 0, (0, 16), 'Shading',
     'Nested glass and liquids: where closed dielectric objects overlap, the one with the '
     'highest priority (0 = highest) owns the overlap. Karma\'s Dielectric Priority (Karma tab) '
     'is read first.'),
    ('primvars:pbrt:insideDielectrics', 'Inside Dielectrics', 'bool', False, None, 'Volume',
     'For volumes: also there inside glass and liquids with a dielectric priority (bubbles or '
     'sediment in water). Off, the inside of such an object has only its own medium, as smoke '
     'doesn\'t enter glass. Overlapping volumes always add up.'),
    ('primvars:pbrt:phaseFunction', 'Phase Function', 'menu', 'hg', ['hg', 'doublehg', 'rayleigh', 'droplets', 'mie'], 'Volume',
     'Where a volume scatters light. hg: one lobe (Anisotropy). doublehg: two. rayleigh: '
     'particles far smaller than the wavelength (haze, blue smoke). droplets: a quick fit for '
     'fog and clouds, 5-50 micrometres. mie: exact for spheres of any size, per wavelength '
     '(rainbows, coronas, bubbles).'),
    ('primvars:pbrt:anisotropy', 'Anisotropy', 'float', 0.0, (-1, 1), 'Volume',
     'hg and doublehg: above 0 scatters forward, below 0 backward.'),
    ('primvars:pbrt:anisotropy2', 'Second Anisotropy', 'float', -0.3, (-1, 1), 'Volume', 'doublehg: the second lobe.'),
    ('primvars:pbrt:anisotropy2Weight', 'Second Weight', 'float', 0.5, (0, 1), 'Volume',
     'doublehg: the share of the light that the second lobe scatters.'),
    ('primvars:pbrt:particle', 'Particle', 'menu', 'water', ['water', 'bubble', 'custom'], 'Volume',
     'mie: water droplets in air, air bubbles in water, or a sphere of the index below.'),
    ('primvars:pbrt:particleDiameter', 'Particle Diameter (micrometres)', 'float', 20.0, (1, 1000), 'Volume',
     'droplets and mie: the median size. Fog 5-20, clouds 10-30, drizzle 200, rain 500-2000.'),
    ('primvars:pbrt:particleSpread', 'Particle Size Spread', 'float', 0.1, (0, 0.5), 'Volume',
     'mie: how much the sizes vary, as a share of the diameter.'),
    ('primvars:pbrt:particleIndex', 'Particle Index', 'float', 1.5, (1, 3), 'Volume',
     'mie, custom: refractive index against what is around the particles.'),
    ('primvars:pbrt:particleAbsorption', 'Particle Absorption', 'float', 0.0, (0, 1), 'Volume',
     'mie, custom: the imaginary part of the index (soot about 0.6).'),
    ('primvars:pbrt:particleAmount', 'Density Is', 'menu', 'none', ['none', 'volumefraction', 'number', 'foam', 'soot'], 'Volume',
     'For spray, mist, bubbles and foam from a simulation. volumefraction: the density field is the share of space the '
     'particles fill. number: how many there are per cubic centimetre. How much the volume scatters and absorbs then '
     'follows from the particles (Volume Density, Volume Albedo, the display colour and a smoke shader are not used), '
     'and Phase Function should be mie. foam: the density field is the share of space that is foam, bubbles that '
     'touch, Particle Diameter across (1000 if not set); Foam Liquid is how wet it is. soot: the density field is the share of '
     'space that is soot, which glows at the heat of the temperature field. none: the density is the smoke\'s thickness.'),
    ('primvars:pbrt:foamLiquid', 'Foam Liquid', 'float', 0.05, (0, 0.3), 'Volume',
     'Density Is foam: the share of the foam that is liquid. Fresh sea foam 0.1-0.3, drained foam 0.01-0.05. '
     'Wetter foam of the same bubbles is whiter.'),
    ('primvars:pbrt:fireBrightness', 'Fire Brightness', 'float', 1.0, (0, 1), 'Volume',
     'Density Is soot: 1 is the real brightness in cd/m2 (a candle is about 10000), for a camera with real exposure settings. '
     'Lower it for a scene lit by lights of brightness 1.'),
    ('primvars:pbrt:fireTemperatureScale', 'Temperature Scale', 'float', 1.0, (0, 3000), 'Volume',
     'Density Is soot: kelvin for each unit of the temperature field, after the offset is taken off. 1 for a field in '
     'kelvin; about 2000 for a simulation where 1 is the hottest.'),
    ('primvars:pbrt:fireTemperatureOffset', 'Temperature Offset', 'float', 0.0, (-300, 300), 'Volume',
     'Density Is soot: taken off the temperature field first; -273.15 for a field in Celsius.'),
    ('primvars:pbrt:particleAmountScale', 'Amount Scale', 'float', 1.0, (0, 10), 'Volume',
     'Multiplies the amount, for a field that is not in those units.'),
    ('primvars:pbrt:particleSizeField', 'Radius Field', 'string', '', None, 'Volume',
     'With an amount: the volume\'s field that holds the particles\' radius in scene units (pscale), in the same VDB '
     'file. Where it is 0, and without it, Particle Diameter holds.'),
    ('primvars:pbrt:particleMetersPerUnit', 'Metres per Unit', 'float', 1.0, (0, 1), 'Volume',
     'With an amount: how long a scene unit is, 0.01 for centimetres.'),
    ('primvars:pbrt:lightGroup', 'Light Group', 'string', '', None, 'AOVs',
     'The light group of these objects\' emission (emissive materials), for light-group AOVs '
     '(see the light\'s pbrt tab).'),
    ('primvars:pbrt:motionBlur', 'Motion Blur', 'bool', True, None, 'Motion Blur',
     'Motion blur of these objects, whatever the render setting says: off, they stand still at '
     'the frame; on, they blur also when Motion Blur is off in the render settings. Without it '
     'Karma\'s Enable Motion Blur (Karma tab) is read.'),
    ('primvars:pbrt:xformSamples', 'Transform Motion Samples', 'int', 2, (1, 16), 'Motion Blur',
     'Transform keys over the shutter for these objects (more than 2 follow curved motion, '
     '1 = no transform blur); overrides the render setting. Without it Karma\'s Transform Time '
     'Samples is read.'),
    ('primvars:pbrt:geoSamples', 'Deformation Motion Samples', 'int', 2, (1, 16), 'Motion Blur',
     'Point-position keys over the shutter for these objects (1 = no deformation blur); '
     'overrides the render setting. Without it Karma\'s Geometry Time Samples is read.'),
    ('primvars:pbrt:velocityBlurScale', 'Volume Velocity Scale', 'float', 1.0, (0, 4), 'Motion Blur',
     'How far a volume moves with its velocity field (vel) while the shutter is open: 1 is its '
     'real speed, 0 turns this blur off. Without it Karma\'s Volume Velocity Blur Scale is read.'),
    ('primvars:pbrt:maxDiffuse', 'Max Diffuse Bounces', 'float', -1.0, (-1, 16), 'Limits',
     "Diffuse bounces for paths that start on these objects; overrides the render setting (-1 = the "
     "render setting). As in Karma, the first object the camera sees, be it a mirror, glass or "
     "smoke, sets the limits for the whole path; light the object passes on to others isn't limited. With Use Karma's "
     "Limits on, Karma's limits (Karma tab) are read where these are unset."),
    ('primvars:pbrt:maxReflection', 'Max Reflections', 'float', -1.0, (-1, 16), 'Limits',
     'As Max Diffuse Bounces, for glossy and mirror reflections.'),
    ('primvars:pbrt:maxRefraction', 'Max Refractions', 'float', -1.0, (-1, 16), 'Limits',
     'As Max Diffuse Bounces, for refractions (one glass object takes two).'),
    ('primvars:pbrt:maxVolume', 'Max Volume Bounces', 'float', -1.0, (-1, 16), 'Limits',
     'As Max Diffuse Bounces, for scattering in smoke and fog behind the object.'),
    ('primvars:pbrt:maxSSS', 'Max SSS Bounces', 'float', -1.0, (-1, 16), 'Limits',
     'As Max Diffuse Bounces, for subsurface scattering and light through translucent sheets.'),
    ('primvars:pbrt:curveTessellate', 'Curves as Tubes', 'bool', False, None, 'Curves',
     'Render these curves as real tube meshes (round, or flat strips for curves with normals): '
     'true thickness and self-shadowing up close. Curves whose material has displacement '
     'always become tubes.'),
    ('primvars:pbrt:curveSides', 'Tube Sides', 'int', 8, (3, 64), 'Curves',
     'Sides around each tube.'),
    ('primvars:pbrt:curveSteps', 'Tube Steps', 'int', 8, (1, 64), 'Curves',
     'Rings per curve segment along each tube.'),
]

VALUE_TYPE = {'int': 'int', 'float': 'float', 'bool': 'bool', 'string': 'string', 'menu': 'token',
              'file': 'string', 'float2': 'float2'}
PARM_TYPE = {'int': 'integer', 'float': 'float', 'bool': 'toggle', 'string': 'string',
             'menu': 'string', 'file': 'file', 'float2': 'float'}


def q(s):
    return '"%s"' % str(s).replace('\\', '\\\\').replace('"', '\\"')


def value_parm(name, label, kind, default, extra, category, help, scope, usd, shows=None):
    enc = hou.text.encodeParm(name)
    lines = ['    parm {', '        name    %s' % q(enc), '        label   %s' % q(label),
             '        type    %s' % PARM_TYPE[kind],
             '        size    %d' % (2 if kind == 'float2' else 1)]
    if kind == 'float2':
        lines.append('        default { %s %s }' % default)
        lines.append('        range   { %s %s }' % extra)
    elif kind == 'bool':
        lines.append('        default { %d }' % int(default))
    elif kind in ('int', 'float'):
        lines.append('        default { %s }' % default)
        if extra:
            lines.append('        range   { %s %s }' % extra)
    else:
        lines.append('        default { %s }' % q(default))
    if kind == 'menu':
        lines.append('        menu {')
        for m in extra:
            lines.append('            %s %s' % (q(m), q(m)))
        lines.append('        }')
    lines.append('        help    %s' % q(help))
    lines.append('        parmtag { "spare_category" %s }' % q(category))
    lines.append('        parmtag { "uiscope" %s }' % q(scope))
    lines.append('        parmtag { "usdvaluetype" %s }' % q(VALUE_TYPE[kind]))
    if usd:
        c = hou.text.encodeParm(name + '_control')
        lines.append('        disablewhen "{ %s == block } { %s == none }"' % (c, c))
    if shows:
        lines.append('        hidewhen "{ %s != %s }"' % (hou.text.encodeParm(shows[0]), q(shows[1])))
    lines.append('    }')
    return lines


def control_parm(name, label, kind):
    vt = {'int': 'int', 'float': 'float', 'bool': 'bool', 'float2': 'float2'}.get(kind, 'string')
    return ['    parm {', '        name    %s' % q(hou.text.encodeParm(name + '_control')),
            '        label   %s' % q(label), '        type    string',
            '        default { "none" }', '        menujoin {',
            '            [ "import loputils" ]',
            '            [ "return loputils.createEditPropertiesControlMenu(kwargs, %s)" ]' % q(vt).replace('"', "'"),
            '            language python', '        }', '        parmtag { "sidefx::look" "icon" }',
            '    }']


def write(fname, header, usd, settings=SETTINGS):
    out = ['/// Generated by tools/make_houdini_ds.py; edit that, not this file.', header,
           '#include "$HFS/houdini/soho/parameters/CommonMacros.ds"', '{',
           '    name    "pbrt"', '    label   "Punk Ray"',
           '    parmtag { spare_opfilter "!!SHOP/PROPERTIES!!" }',
           '    parmtag { spare_classtags "render" }', '']
    for entry in settings:
        name, label, kind, default, extra, category, help = entry[:7]
        shows = entry[7] if len(entry) > 7 else None
        if usd:
            out += control_parm(name, label, kind)
        out += value_parm(name, label, kind, default, extra, category, help,
                          'viewport', usd, shows)
        out.append('')
    out.append('}')
    path = os.path.join(outdir, fname)
    with open(path, 'w') as f:
        f.write('\n'.join(out) + '\n')
    print('wrote', os.path.normpath(path))


os.makedirs(outdir, exist_ok=True)
write('HdPunkRayRendererPlugin_Viewport.ds',
      '/// hdPunkRay renderer settings in the viewport display options (SetRenderSetting).', False)
write('HdPunkRayRendererPlugin_Global.ds',
      '/// hdPunkRay render settings for the Render Settings LOP ("pbrt:*" attributes on the\n'
      '/// RenderSettings prim).', True)
write('HdPunkRayRendererPlugin_Light.ds',
      '/// hdPunkRay light properties ("pbrt:*" attributes on UsdLux light prims).', True,
      LIGHT_SETTINGS)
write('HdPunkRayRendererPlugin_Camera.ds',
      '/// hdPunkRay camera properties ("pbrt:*" attributes on camera prims).', True,
      CAMERA_SETTINGS)
write('HdPunkRayRendererPlugin_Geometry.ds',
      '/// hdPunkRay geometry properties (constant "primvars:pbrt:*" on geometry prims).', True,
      GEOMETRY_SETTINGS)
