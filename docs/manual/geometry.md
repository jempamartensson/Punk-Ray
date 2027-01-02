# Geometry

[Manual](README.md) · [Object settings](settings.md#object-settings)

Meshes, USD's basic shapes, curves, points, point instancers, [volumes](volumes.md) and Gaussian splats work. Settings for single
objects are on the Punk Ray tab of the Render Geometry Settings LOP.

## Subdivision

Meshes marked catmullClark or loop are subdivided evenly, with creases and holes. **Subdivision Level** is 2 by default; each
level makes four times the faces, and 0 shows the cage.

## Displacement

![Vector displacement](../images/vector_displacement.png)

Connect a displacement to the material: height along the normal, or a vector in tangent space. Images and node graphs both work.
The mesh is cut into triangles about **Dicing Rate** pixels long (2 by default), so detail follows the camera.

- The mesh needs uvs, or its displacement is ignored with a warning.
- A smaller rate is finer and slower. Geometry outside the picture is cut four times more coarsely.
- **Dicing Max Triangles** caps each mesh (20 million). A mesh that hits it is coarser.
- Set the rate per object for a hero, or with Karma's dicing quality: 2 is twice as fine.

**While you work:** set a **Dicing Camera** to cut for the shot camera while you look around, or turn on **Freeze Dicing**.

**In an animation:** a dicing camera that stands still keeps the triangles from changing between frames.

## Curves

Curves are drawn as flat ribbons facing the ray by default. That is right for hair and fur, where a strand is about a pixel wide.
Curves with normals become fixed ribbons, such as grass.

Close up, ribbons lack real thickness. Two ways to get it:

- **Round Curves** (render setting, CPU): shadows between strands follow round tubes.
- **Curves as Tubes** (per object): real tube meshes. Curves with displacement always become tubes.

Widths come from the `widths` attribute, in scene units. Hair needs the [Chiang hair BSDF](../../examples/hair/README.md).

## Points and instances

Points are spheres with their width as diameter. With an emissive material each point is a light, with its own colour or temperature: good for
sparks. Point instancers can be nested, and instances can have their own primvars. Volumes can't be instanced.

## Gaussian splats

![Splats and CG](../../examples/splats/splats.png)

USD's `ParticleField3DGaussianSplat` prims show up in reflections and block light, and CG objects can stand among them. They glow with
the light they were captured in, so CG lights don't change them. Match them to the CG with **Splat Intensity**. See the
[example](../../examples/splats/README.md).

## Motion blur

Moving objects, deforming meshes and the camera blur over the camera's shutter. It is on by default, but needs three things:

1. a shutter with a length: set shutter open and close on the camera;
2. motion in the stage: authored time samples (in Houdini, a Cache LOP makes them) or a `velocities` attribute;
3. for a simulation whose point count changes, `velocities` is the only way.

**Motion samples:** two by default, which gives straight streaks. For a propeller or a spinning wheel raise **Transform Motion Samples**; for
bending meshes, **Deformation Motion Samples**.

![Two samples against nine](../images/curved_motion.png)

Motion blur can be switched per object, both ways: an object can stand still in a blurred scene, or blur alone.
Karma's per-object settings are read too.

Particles and points blur too, from their velocities or from moving positions. With `accelerations` the streaks bend;
raise **Deformation Motion Samples** to see it. Smoke, fire and spray have [their own page](volumes.md#motion-blur).

Lights that move, turn or grow blur their light and shadows, and so does a sky that turns. Each light has its own
**Motion Blur** and **Transform Motion Samples** ([light settings](settings.md#light-settings)).

**Doesn't blur:** the changing shape of curves (curves that move as a whole do), and a light's brightness or color. The camera moves in a straight line during the shutter.
