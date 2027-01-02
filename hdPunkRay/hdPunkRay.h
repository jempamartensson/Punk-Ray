// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// hdPunkRay: a Hydra render delegate for pbrt-v4.
//
// The delegate keeps a light-weight copy of the Hydra scene (meshes are written
// to binary PLY files as they sync), writes a pbrt-v4 scene description when a
// render starts, and runs the pbrt executable in a child process. pbrt streams
// its progressive image back over its display-server socket protocol.
#ifndef HDPUNKRAY_H
#define HDPUNKRAY_H

#include "pxr/pxr.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/rect2i.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3i.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/tf/staticTokens.h"
#include "pxr/base/vt/array.h"
#include "pxr/imaging/hd/instancer.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/material.h"
#include "pxr/imaging/hd/mesh.h"
#include "pxr/imaging/hd/basisCurves.h"
#include "pxr/imaging/hd/points.h"
#include "pxr/imaging/hd/volume.h"
#include "pxr/imaging/hd/field.h"
#include "pxr/imaging/hd/camera.h"
#include "pxr/base/gf/range3d.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/imaging/hd/renderPass.h"
#include "pxr/imaging/hd/rendererPlugin.h"
#include "pxr/imaging/hd/timeSampleArray.h"
#include "pxr/imaging/hd/vtBufferSource.h"

#include "session.h"

#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>

PXR_NAMESPACE_OPEN_SCOPE

#define HDPUNKRAY_SETTINGS_TOKENS                  \
    ((pixelSamples, "pbrt:pixelSamples"))       \
    ((adaptiveSampling, "pbrt:adaptiveSampling")) \
    ((adaptiveMinSamples, "pbrt:adaptiveMinSamples")) \
    ((timeLimit, "pbrt:timeLimit"))             \
    ((cpuHoursLimit, "pbrt:cpuHoursLimit"))     \
    ((checkpoint, "pbrt:checkpoint"))           \
    ((resume, "pbrt:resume"))                   \
    ((checkpointInterval, "pbrt:checkpointInterval")) \
    ((recordPaths, "pbrt:recordPaths"))         \
    ((maxDepth, "pbrt:maxDepth"))               \
    ((maxDiffuse, "pbrt:maxDiffuse"))           \
    ((maxReflection, "pbrt:maxReflection"))     \
    ((maxRefraction, "pbrt:maxRefraction"))     \
    ((maxVolume, "pbrt:maxVolume"))             \
    ((maxSSS, "pbrt:maxSSS"))                   \
    ((useKarmaLimits, "pbrt:useKarmaLimits"))   \
    ((integrator, "pbrt:integrator"))           \
    ((integratorMode, "pbrt:integratorMode"))   \
    ((device, "pbrt:device"))                   \
    ((accelerator, "pbrt:accelerator"))         \
    ((roundCurves, "pbrt:roundCurves"))         \
    ((gpuDevice, "pbrt:gpuDevice"))             \
    ((sampler, "pbrt:sampler"))                 \
    ((threads, "pbrt:threads"))                 \
    ((regularize, "pbrt:regularize"))           \
    ((guiding, "pbrt:guiding"))                 \
    ((guidingTrainingSamples, "pbrt:guidingTrainingSamples")) \
    ((guidingProbability, "pbrt:guidingProbability")) \
    ((denoise, "pbrt:denoise"))                 \
    ((splatIntensity, "pbrt:splatIntensity"))   \
    ((depthOfField, "pbrt:depthOfField"))       \
    ((motionBlur, "pbrt:motionBlur"))           \
    ((xformSamples, "pbrt:xformSamples"))       \
    ((geoSamples, "pbrt:geoSamples"))           \
    ((subdivLevel, "pbrt:subdivLevel"))         \
    ((volumeDensity, "pbrt:volumeDensity"))     \
    ((volumeAlbedo, "pbrt:volumeAlbedo"))       \
    ((volumeTemperatureScale, "pbrt:volumeTemperatureScale")) \
    ((fireLights, "pbrt:fireLights"))                         \
    ((throughMirrors, "pbrt:throughMirrors"))                 \
    ((volumeQuantize, "pbrt:volumeQuantize"))   \
    ((volumeQuantizeTolerance, "pbrt:volumeQuantizeTolerance")) \
    ((exportPath, "pbrt:exportPath"))           \
    ((materialPreview, "pbrt:materialPreview")) \
    ((energyConservation, "pbrt:energyConservation")) \
    ((layering, "pbrt:layering")) \
    ((displacement, "pbrt:displacement"))       \
    ((dicingRate, "pbrt:dicingRate"))           \
    ((dicingMaxTriangles, "pbrt:dicingMaxTriangles")) \
    ((dicingCameraTolerance, "pbrt:dicingCameraTolerance")) \
    ((dicingCamera, "pbrt:dicingCamera"))       \
    ((freezeDicing, "pbrt:freezeDicing"))       \
    ((pbrtExecutable, "pbrt:executable"))       \
    ((workingSpace, "pbrt:workingSpace"))

TF_DECLARE_PUBLIC_TOKENS(HdPunkRaySettingsTokens, HDPUNKRAY_SETTINGS_TOKENS);

// The rendering (working) color space: what RGB numbers in the scene mean
// (material and light colors, displayColor, COP images, raw textures) and what
// the color AOV holds. ACEScg by default, as Houdini/Karma and Blender with an
// ACES setup; "lin_rec709" (pbrt:workingSpace) for the Typhoon comparisons.
// Images are read in their own color space (file metadata, the shader's color
// space, else sRGB primaries, as Karma and Blender assume) and pbrt converts.
struct HdPunkRayWorkingSpace {
    std::string pbrtName = "acescg";  // pbrt ColorSpace / "colorspace" name
    bool aces = true;
    // Linear Rec.709 -> working space (Bradford D65 -> ACES white for ACEScg,
    // as OCIO's and Karma's conversion); identity for lin_rec709.
    GfVec3f FromRec709(GfVec3f const &c) const;
    // Relative luminance weights of the working space's primaries.
    GfVec3f Luminance() const;
    float Luminance(GfVec3f const &c) const;
    static HdPunkRayWorkingSpace FromSetting(std::string const &name);
};

// Instancer primvars and transforms are sampled over this window (frames
// relative to the current time) and resampled at the shutter times.
constexpr float HdPunkRay_SampleWindow = 1.f;

// A time-sampled transform at time t: between neighboring samples, the
// translation, rotation (slerp) and scale are interpolated separately so
// rotations don't shrink. Clamps outside the samples; identity if empty.
GfMatrix4d HdPunkRay_XformAt(const HdTimeSampleArray<GfMatrix4d, 4> &sa, float t);
GfMatrix4d HdPunkRay_InterpolateXform(const GfMatrix4d &a, const GfMatrix4d &b, double u);

// pbrt text for transforms at times of the shutter (geom.cpp): a shape's or an
// instance's transform, and the keys as parameters (N-key instances, lights).
bool HdPunkRay_Moving(const std::vector<GfMatrix4d> &keys);
std::string HdPunkRay_MotionTransform(const std::vector<GfMatrix4d> &keys,
                                      const std::vector<float> &times, std::string *motionAttr);
std::string HdPunkRay_MotionKeys(const std::vector<GfMatrix4d> &keys,
                                 const std::vector<float> &times);

// Sample a transform over HdPunkRay_SampleWindow for motion blur. sample(start,
// end, &sa) wraps the scene delegate's SampleTransform/SampleInstancerTransform.
// A time-varying transform is evaluated on a 1/16-frame grid: USD composes the
// transform exactly at each time (a rotateY orbit follows its arc), which
// interpolating authored samples of the composed matrix can't do. Delegates
// that only return authored samples (legacy path) are resampled instead.
template <typename F>
void HdPunkRay_SampleXform(F &&sample, HdTimeSampleArray<GfMatrix4d, 4> *out)
{
    const float w = HdPunkRay_SampleWindow;
    sample(-w, w, out);
    if (out->count < 2)
        return;
    bool varies = false;
    for (size_t k = 1; k < out->count; ++k)
        varies |= out->values[k] != out->values[0];
    if (!varies)
        return;
    const int n = int(32 * w);
    HdTimeSampleArray<GfMatrix4d, 4> dense;
    dense.Resize(n + 1);
    for (int k = 0; k <= n; ++k) {
        const float t = -w + 2.f * w * float(k) / float(n);
        // A zero-width interval counts as not time-varying; a tiny one has
        // its edges evaluated exactly.
        HdTimeSampleArray<GfMatrix4d, 4> one;
        sample(t, t + 1e-3f, &one);
        bool exact = false;
        for (size_t j = 0; j < one.count && !exact; ++j)
            if (std::fabs(one.times[j] - t) < 1e-4f) {
                dense.values[k] = one.values[j];
                exact = true;
            }
        if (!exact)
            dense.values[k] = HdPunkRay_XformAt(*out, t);
        dense.times[k] = t;
    }
    *out = dense;
}

// Tabulate an IES profile (angle scale and normalization applied) as the
// one-channel theta x phi table pbrt's light shaping reads (patch 8).
bool HdPunkRay_WriteIESTable(const std::string &iesPath, float angleScale, bool normalize,
                          const std::string &outPfm);

// Thin-lens parameters for pbrt's perspective camera, in world units.
// lensRadius 0 = pinhole (no depth of field).
struct HdPunkRayLens {
    float lensRadius = 0.f, focusDistance = 0.f;
    std::string sensor;  // Film sensor parameters (camera pbrt:sensor), or ""
    // GPUPLAN L6.5: camera pbrt:lensFile -> pbrt's realistic camera.
    std::string lensFile, aperture;
    float fStop = 0.f, focalLengthMm = 0.f, filmDiagonalMm = 0.f;
    float filmExposure = 0.f;  // L7.5: stops, multiplies the camera exposure
    bool operator==(HdPunkRayLens const &o) const {
        return lensRadius == o.lensRadius && focusDistance == o.focusDistance &&
               sensor == o.sensor && lensFile == o.lensFile && aperture == o.aperture &&
               fStop == o.fStop && focalLengthMm == o.focalLengthMm &&
               filmDiagonalMm == o.filmDiagonalMm && filmExposure == o.filmExposure;
    }
    bool operator!=(HdPunkRayLens const &o) const { return !(*this == o); }
};

class HdPunkRayRenderDelegate;
class HdPunkRayMesh;
class HdPunkRayGeom;
class HdPunkRayLight;

// GPUPLAN L11.3: a problem worth the artist's attention (a missing file, an
// unsupported node, ...). Printed once (TF_WARN) and listed in the render
// stats; the same message again is counted, not printed again. Cleared when a
// render delegate is created.
void HdPunkRay_Problem(const std::string &message);
#define PUNKRAY_WARN(...) HdPunkRay_Problem(TfStringPrintf(__VA_ARGS__))
// The problems so far (oldest first, at most 200) and how many there were.
std::vector<std::string> HdPunkRay_Problems(size_t *total = nullptr);
void HdPunkRay_ClearProblems();

// Format helpers shared by the scene writers.
std::string HdPunkRay_Quote(const std::string &s);
// UDIM / UVTILE sets (material.cpp): the file name's tile token ("<UDIM>",
// "%(UDIM)d", "<UVTILE>") or null, and the tiles on disk (tile text, path).
const char *HdPunkRay_TileToken(const std::string &path);
std::vector<std::pair<std::string, std::string>> HdPunkRay_ListTiles(const std::string &pattern);
std::string HdPunkRay_Matrix(const GfMatrix4d &m);
std::string HdPunkRay_Rgb(const GfVec3f &c);

// Screen-space dicing of displaced meshes (pbrt patch 39): the camera a
// mesh is diced for.
struct HdPunkRayDiceCamera {
    // The size of a pixel (radians at the camera, or world units for an
    // orthographic camera), and the camera position in world space.
    float pixel = 0.f;
    bool ortho = false;
    GfVec3d pos{0, 0, 0};
    GfMatrix4d view{1.0};                // camera from world
    double window[4] = {0, 0, 0, 0};     // screen window x0 x1 y0 y1
    std::string text;  // " \"float punkraydiceview\" [...] \"float punkraydicewindow\" [...]"
};

struct HdPunkRayWriteContext {
    std::set<SdfPath> texturesWritten;
    HdPunkRayDiceCamera dice;  // the camera's (see HdPunkRayGeom::_DiceCamera)
    int objectCounter = 0;
    int volumeCounter = 0;
    size_t numMeshes = 0, numInstances = 0;
    // SCENEAPI step 13 (the scene as per-prim chunks): a material's textures
    // (and the displayColor texture) go to their own chunk, by key, not to
    // the first geom's text; names counted per geom (objects, volumes) carry
    // the geom's prefix, so a geom's text doesn't depend on the others.
    std::map<std::string, std::string> *sharedChunks = nullptr;
    std::string namePrefix;
    // SCENEAPI step 14: where geoms put the data their text names as
    // buffers (null: they write files, as for the whole-text path).
    std::vector<punkray::SessionBuffer> *buffers = nullptr;
};

class HdPunkRayRenderParam : public HdRenderParam {
public:
    explicit HdPunkRayRenderParam(HdPunkRayRenderDelegate *d) : delegate(d) {}
    void Edit() { ++sceneVersion; }
    std::atomic<int> sceneVersion{1};
    HdPunkRayRenderDelegate *delegate;
};

// ---------------------------------------------------------------------------
// Material: UsdPreviewSurface / MaterialX standard_surface / OpenPBR mapped
// to pbrt's diffuse, punkraylayered, conductor and dielectric materials.
struct HdPunkRayMaterialDesc {
    std::string type = "diffuse";
    GfVec3f baseColor{0.18f, 0.18f, 0.18f};
    std::string baseColorTexture;    // named pbrt texture, or empty
    bool baseColorFromPrimvar = false;  // use the mesh's displayColor
    std::string otherParams;         // remaining pbrt parameters
    bool writeReflectance = true;    // false: no "reflectance" (conductor with eta/k)
    std::string mediumName;          // interior medium (defined in `textures`), or empty
    std::string water;               // CLOSUREPLAN V4: the shader input pbrt:water (a type), or empty
    // CLOSUREPLAN V6: foam on the surface, shader inputs pbrt:foam*. Lengths in mm; the attribute
    // (a primvar, 0..1) multiplies the amount, the share of the surface that is covered.
    float foamAmount = 0, foamThickness = 5, foamBubbleSize = 1, foamLiquid = 0.05f;
    std::string foamAttribute;
    std::string textures;            // Texture directives this material needs
    GfVec3f emission{0, 0, 0};
    // Varying emission (image or primvar; color x weight): a spectrum texture
    // for the area light ("punkrayltexture", pbrt patch 46), or empty.
    std::string emissionTexture;
    float opacity = 1.f;
    std::string opacityTexture;
    TfToken uvPrimvar;
    // Volume shading (Karma pyro shader): parameters for pbrt's nanovdb
    // medium (pbrt patch 35) and the fields it reads. Empty: not a pyro material.
    std::string volumeParams;
    TfToken densityField, fireField;
    // From MaterialX's volume nodes instead: their phase function (the prim's own
    // pbrt:phase wins), what of them isn't rendered, and whether a mesh's interior
    // (mediumName) was meant to read fields, which a mesh doesn't have.
    std::string volumePhase;
    std::vector<std::string> volumeNotes;
    bool volumeMaterialX = false, mediumReadsFields = false;
    // Infrared reflectance (pbrt patch 38): the diffuse reflectance above the
    // red edge (nm), for infrared renders; < 0: the RGB fit continues.
    float irReflectance = -1.f;
    // GPUPLAN L9.2: measured reflectance (CSV wavelength_nm,reflectance) used
    // in place of the base colour, from the shader input pbrt:reflectanceSpectrum.
    std::string reflectanceSpectrum;
    float irEdge = 720.f;
    // True displacement (pbrt patch 39): a float texture along the normal,
    // displacement = scale * (texture + offset).
    std::string displacementTexture;
    float displacementScale = 1.f, displacementOffset = 0.f;
    // Vector displacement (MaterialX ND_displacement_vector3): the texture's
    // RGB in (dPdu, dPdv, N) space, d = vectorScale * rgb + vectorBias.
    bool displacementVector = false;
    GfVec3f displacementVectorScale{1.f}, displacementVectorBias{0.f};
    // Procedural displacement (pbrt patch 41): a compiled MaterialX graph
    // (mtlxGraph.cpp) in place of the texture, its images (file, encoding).
    std::string displacementGraph;
    std::vector<std::string> displacementGraphImages;
    // Primvars the graph reads (geompropvalue / geomcolor): name, width.
    std::vector<std::pair<std::string, int>> displacementGraphPrimvars;
    // Primvars the surface textures read ("punkrayprimvar" textures): name,
    // width. Meshes write them per vertex; other shapes get the defaults.
    std::vector<std::pair<std::string, int>> surfacePrimvars;
};

class HdPunkRayMaterial final : public HdMaterial {
public:
    HdPunkRayMaterial(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits) override;
    HdDirtyBits GetInitialDirtyBitsMask() const override { return AllDirty; }

    // The description to render: the preview one under pbrt:materialPreview.
    HdPunkRayMaterialDesc GetDesc() const;
    // SCENEAPI step 13: bumped by every Sync (geoms' cached text depends on it).
    uint64_t TextVersion() const { return _textVersion.load(); }

private:
    std::atomic<uint64_t> _textVersion{1};
    HdPunkRayMaterialDesc _Build(VtValue const &materialResource) const;
    // The same with its surface as a tree of closures ("punkrayclosure"; CLOSUREPLAN C6): `layering`
    // is "exact" or "albedo". What the tree can't hold stays as in `plain`.
    HdPunkRayMaterialDesc _BuildClosure(VtValue const &materialResource, HdPunkRayMaterialDesc const &plain,
                                     std::string const &layering, bool gpu) const;
    void _BuildDisplacement(HdMaterialNetworkMap const &map, HdPunkRayMaterialDesc *result) const;

    HdPunkRayRenderDelegate *_delegate;
    mutable std::mutex _mutex;
    HdPunkRayMaterialDesc _desc;
    HdPunkRayMaterialDesc _previewDesc;  // from the universal context (UsdPreviewSurface)
    VtValue _resource;                // the network, for the closure versions:
    mutable std::map<std::string, HdPunkRayMaterialDesc> _closureDescs;  // by layering and device, made when asked for
    HdPunkRayWorkingSpace _space;
    std::string _layering;            // the material's own pbrt:layering, or empty
};

// closureCheck.cpp: would pbrt take this closure text, on the GPU or the CPU? (Too large, say; *why gets the reason.)
bool HdPunkRay_ClosureFits(const std::string &text, bool gpu, std::string *why);
// Whether pbrt takes this light path expression (CLOSUREPLAN 2c.2), and why not.
bool HdPunkRay_LpeValid(const std::string &expression, std::string *why);

// True while HdPunkRayMaterial fetches its preview network (material.cpp).
// Procedural displacement (pbrt patch 41): compiles the MaterialX graph
// driving `disp` (ND_displacement_float / _vector3: displacement x scale) into
// a pbrt "punkraygraph" program; false (with the reason) for unsupported graphs.
bool HdPunkRay_CompileDisplacementGraph(const HdMaterialNetwork2 &net, const HdMaterialNode2 &disp,
                                     HdPunkRayRenderDelegate *delegate, std::string *program,
                                     std::vector<std::string> *images,
                                     std::vector<std::pair<std::string, int>> *primvars,
                                     std::string *error);
// Node graphs on surface inputs (GPUPLAN L17): the graph driving `input` of
// `node` as a pbrt "punkraygraph" texture's program, or a constant. `square`:
// a roughness, given as GGX alpha. `foldOnly`: only constants are wanted.
struct HdPunkRaySurfaceGraph {
    struct Image {
        std::string file, encoding, space;
        bool clamp = false;
    };
    std::string program;
    std::vector<std::string> heights;  // a normal's bump maps, programs too
    std::vector<std::string> derivs;   // derivatives (kma_stderiv), programs too
    std::vector<Image> images;
    std::vector<std::pair<std::string, int>> primvars;
    bool isConst = false;
    std::array<float, 4> value{0, 0, 0, 0};
    int width = 1;
};
// The node graph on a normal input as a world-space normal (GPUPLAN L17 step 3).
bool HdPunkRay_CompileNormal(const HdMaterialNetwork2 &net, const HdMaterialNode2 &node,
                             const char *input, HdPunkRayRenderDelegate *delegate,
                             HdPunkRaySurfaceGraph *graph, std::string *error);
bool HdPunkRay_CompileSurfaceInput(const HdMaterialNetwork2 &net, const HdMaterialNode2 &node,
                                   const char *input, bool square, bool foldOnly,
                                   HdPunkRayRenderDelegate *delegate, HdPunkRaySurfaceGraph *graph,
                                   std::string *error);
// A surface shader as the BSDF graph it is made of (CLOSUREPLAN C6): Standard Surface, OpenPBR, glTF,
// LAMA's nodes ... become the pbrlib nodes in their MaterialX nodegraphs, constants worked out.
// `surface`: the shader, then the node in its place. `walk`: for the walk through the layers, which
// does itself what OpenPBR's graph approximates (else for albedo scaling).
bool HdPunkRay_ExpandClosures(HdMaterialNetwork2 *net, SdfPath *surface, bool walk,
                              HdPunkRayRenderDelegate *delegate, std::string *error);
// An image format pbrt reads (material.cpp).
bool HdPunkRay_SupportedImage(const std::string &path);
bool HdPunkRay_PreviewContexts();

// Karma pyro shader node -> HdPunkRayMaterialDesc volume fields (material.cpp).
bool HdPunkRay_PyroVolume(const HdMaterialNetwork2 &net, const HdMaterialNode2 &n,
                       SdfPath const &id, HdPunkRayMaterialDesc *d);

// Writes the pbrt "Material" line for a material (or the default material).
// irReflectance >= 0 overrides the material's (a geometry primvar).
// displayColorTexture: a texture of the shape's per-vertex displayColor,
// used in place of the constant when the base color reads displayColor.
// reflectanceSpectrum: a CSV path overriding the material's (a geometry primvar).
std::string HdPunkRay_MaterialLine(const HdPunkRayMaterialDesc &m,
                                const GfVec3f *displayColor, float irReflectance = -1.f,
                                const std::string &displayColorTexture = std::string(),
                                const std::string &reflectanceSpectrum = std::string());
// The shared "punkrayprimvar" texture of displayColor (HdPunkRay_MaterialLine).
extern const char *const HdPunkRay_DisplayColorTexture;
HdPunkRayMaterialDesc HdPunkRay_DefaultMaterial();

// ---------------------------------------------------------------------------
class HdPunkRayInstancer final : public HdInstancer {
public:
    HdPunkRayInstancer(HdSceneDelegate *delegate, SdfPath const &id);
    ~HdPunkRayInstancer() override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits) override;
    // Fetch and cache the instance indices for a prototype (and up the
    // parent instancer chain). Call while syncing the prototype.
    void UpdateInstanceIndices(SdfPath const &prototypeId);
    // Instance transforms (flattened over parent instancers) at a time
    // relative to the current frame, within HdPunkRay_SampleWindow, from the
    // cached samples and indices (no scene delegate calls).
    VtMatrix4dArray ComputeInstanceTransforms(SdfPath const &prototypeId, float time = 0.f);
    // Light-linking categories per instance, flattened like the transforms
    // (a nested instance is in its own and its parents' collections).
    std::vector<VtArray<TfToken>> ComputeInstanceCategories(SdfPath const &prototypeId);
    // Instance-rate primvar `name` (Cd falls back to displayColor) as `width`
    // floats per instance, flattened like the transforms (a nested
    // instancer's own value wins over its parents'); has[i]: instance i has
    // a value. False when no instancer in the chain has the primvar.
    bool ComputeInstancePrimvar(SdfPath const &prototypeId, std::string const &name, int width,
                                std::vector<float> *values, std::vector<char> *has);
    // SCENEAPI step 13: bumped by every Sync (geoms' cached text depends on it).
    uint64_t TextVersion() const { return _textVersion.load(); }

private:
    std::atomic<uint64_t> _textVersion{1};
    std::mutex _mutex;
    std::map<SdfPath, VtIntArray> _indices;
    std::vector<VtArray<TfToken>> _categories;  // by instance index
    VtArray<TfToken> _ownCategories;  // the instancer's own: all its instances
    std::map<TfToken, HdTimeSampleArray<VtValue, 4>> _primvars;
    bool _accelerated = false;  // the positions (HdPunkRay_Accelerated)
    HdTimeSampleArray<GfMatrix4d, 4> _xform;
    bool _visible = true;
};

// Primvar lookup shared by the geometry prims: the first of names found (by
// interpolation, face-varying first), indexed primvars expanded. anyVec2:
// fall back to any float2 primvar (texture coordinates).
struct HdPunkRayPrimvar {
    VtValue value;
    HdInterpolation interp = HdInterpolationConstant;
    bool valid = false;
};
HdPunkRayPrimvar HdPunkRay_FindPrimvar(HdSceneDelegate *sd, SdfPath const &id,
                                 const std::vector<TfToken> &names, bool anyVec2 = false);
GfVec3f HdPunkRay_AverageColor(VtValue const &v, bool *ok);
// A primvar name materials ask for to read object-space P (the points).
constexpr const char *HdPunkRay_ObjectPPrimvar = "__punkrayPobject";
// On prims without points: row k (0-2) of object from world, as "<this>k".
constexpr const char *HdPunkRay_ObjectRowPrimvar = "__punkrayObjRow";
// GPUPLAN L17 step 5: object-space normals for node graphs: the normals primvar.
constexpr const char *HdPunkRay_ObjectNPrimvar = "__punkrayNobject";
// A primvar value as `width` floats per element (fewer components broadcast
// from one, else padded with zeros). False for types that aren't numbers.
bool HdPunkRay_FlattenPrimvar(const VtValue &v, int width, std::vector<float> *out);
// Points at time t from samples (mesh.cpp; linear between neighbors).
// accelerated: along the parabola through three samples (USD moves such points by
// v t + a t^2 / 2 but samples whole frames), see HdPunkRay_Accelerated.
VtVec3fArray HdPunkRay_PointsAt(const HdTimeSampleArray<VtVec3fArray, 4> &sa, float t,
                                bool accelerated = false);
// Whether the samples come from the prim's velocities and accelerations.
bool HdPunkRay_Accelerated(HdSceneDelegate *sd, SdfPath const &id,
                           const HdTimeSampleArray<VtVec3fArray, 4> &sa);
// Primvar `name` (Houdini's Cd falls back to displayColor;
// HdPunkRay_ObjectPPrimvar is the points) as `width` floats per element, with
// its interpolation. False when the prim doesn't have it (*unsupported: it
// has it, in a type that can't be read as floats).
bool HdPunkRay_FetchPrimvar(HdSceneDelegate *sd, SdfPath const &id, std::string const &name,
                         int width, HdInterpolation *interp, std::vector<float> *vals,
                         bool *unsupported = nullptr);
// A binary PLY: positions, optional normals and uvs, triangles (meshes, and
// curves as tubes).
bool HdPunkRay_WritePlyFile(const std::string &path, const std::string &comment,
                            const std::vector<GfVec3f> &p, const std::vector<GfVec3f> &n,
                            const std::vector<GfVec2f> &uv, const std::vector<int32_t> &indices);
// GPUPLAN L10.2 (bake.cpp): Karma's bake image filters
// (karma:global:imagefilter JSON: shift, uv_enlarger) applied to a bake's
// images, w x h texels, n floats each; coverage is the texels' alpha. True
// when a filter changed something.
struct HdPunkRayBakeImage {
    std::string name;  // the render var's name (Karma's filters list these)
    std::vector<float> *data;
    int n;
    bool isCoverage = false;  // the coverage image itself: left as it is
};
bool HdPunkRay_ApplyBakeFilters(std::string const &json, int w, int h,
                                std::vector<float> const &coverage,
                                std::vector<HdPunkRayBakeImage> &images);
// pbrt shape parameters for per-shape primvars (pbrt patch 44): `count`
// values (x width) of each primvar in `values`, named by `names`.
std::string HdPunkRay_ShapePrimvarParams(std::vector<std::pair<std::string, int>> const &names,
                                      std::vector<std::vector<float>> const &values, int count);
// Limits per bounce type: diffuse, reflection, refraction, volume, SSS (negative: none).
using HdPunkRayLimits = std::array<float, 5>;

// N evenly spaced times over the shutter (N >= 2), or {open} without blur.
std::vector<float> HdPunkRay_ShutterTimes(GfVec2f shutter, int n);

// ---------------------------------------------------------------------------
// Uniform subdivision of a catmullClark or loop mesh (OpenSubdiv).
class HdPunkRaySubdiv {
public:
    // nullptr when the scheme isn't refined or the topology is invalid.
    // fvarIndices: one face-varying channel (uv value index per face corner).
    static std::shared_ptr<HdPunkRaySubdiv> Create(HdMeshTopology const &topology, int level,
                                                VtIntArray const *fvarIndices,
                                                SdfPath const &id);
    ~HdPunkRaySubdiv();
    // The refined faces (holes dropped), same scheme and orientation.
    HdMeshTopology const &RefinedTopology() const { return _topology; }
    VtVec3fArray RefinePoints(VtVec3fArray const &points) const;
    VtVec2fArray RefineVertexUV(VtVec2fArray const &uv, bool varying) const;
    // values per face-varying value index; result per refined face corner.
    VtVec2fArray RefineFaceVaryingUV(VtVec2fArray const &values) const;

private:
    HdPunkRaySubdiv();
    struct _Impl;
    std::unique_ptr<_Impl> _impl;
    HdMeshTopology _topology;
    bool _hasFVar = false;
};

// ---------------------------------------------------------------------------
// Shared by the geometry rprims (mesh, curves, points): transform samples,
// visibility, display color and instancing, and writing the shapes with their
// material, motion keys and instances. The rprim supplies its pbrt shapes.
// A triangle mesh as pbrt's plymesh takes it (per vertex; shared with the
// chunks sent, SCENEAPI step 14).
struct HdPunkRayPlyData {
    std::shared_ptr<const std::vector<GfVec3f>> P, N;
    std::shared_ptr<const std::vector<GfVec2f>> uv;
    std::shared_ptr<const std::vector<int32_t>> indices;
};
bool HdPunkRay_WritePlyData(const std::string &path, const std::string &comment,
                            const HdPunkRayPlyData &d);

class HdPunkRayGeom {
public:
    explicit HdPunkRayGeom(HdPunkRayRenderDelegate *delegate);
    virtual ~HdPunkRayGeom();

    // Append this prim's pbrt description to the scene.
    virtual void Write(std::ostream &os, HdRenderIndex &index, TfTokenVector const &renderTags,
                       HdPunkRayWriteContext &ctx) const;

    // GPUPLAN L10 (texture baking): the object-space PLY a bake camera reads
    // (meshes; "" for prims that can't be baked) and whether it has uvs.
    virtual std::string BakePly(bool *hasUV) const { return {}; }
    GfMatrix4d WorldXformAt(float t) const;
    bool IsInstanced() const { return _instanced; }
    // The prim path: the scene is written in path order, the same every
    // session (checkpoints hash the scene text; the BVH and light sampler
    // follow the order).
    SdfPath const &PrimPath() const { return _Prim().GetId(); }
    // SCENEAPI step 13: what Write's text depends on, as a string (equal
    // keys: the text the last Write gave): this prim's Syncs, its material's
    // and instancers', and the camera's dicing if it was displaced. The
    // delegate adds what all geoms share (settings, shutter, render tags).
    std::string TextKey(HdRenderIndex &index, HdPunkRayWriteContext const &ctx) const;

protected:
    // Every Sync (each subclass's) calls this first. A sync without a scene bit
    // (NewRepr and custom bits alone: Hydra sent every shape one at each light
    // edit of Punk-Manager with light groups on) changes nothing in the text.
    void _TextChanged(HdDirtyBits bits)
    {
        if (bits & HdChangeTracker::AllSceneDirtyBits & ~HdChangeTracker::Varying)
            ++_textVersion;
    }
    std::atomic<uint64_t> _textVersion{1};
    mutable bool _wroteDisplaced = false;
    // PERFPLAN P1.6: a displaced mesh stays diced for the camera it was diced
    // for (_dice) while the current one is close enough for its world bounds
    // (pbrt:dicingCameraTolerance), so camera moves don't dice it again.
    // pbrt:freezeDicing keeps it whatever the camera does (once diced).
    mutable HdPunkRayDiceCamera _dice;
    mutable bool _diceValid = false;
    mutable GfRange3d _diceBounds;
    GfRange3d _extent;  // object space (meshes and curves: their Syncs)
    void _SyncExtent(HdSceneDelegate *sd);
    HdPunkRayDiceCamera const &_DiceCamera(HdPunkRayWriteContext const &ctx) const;
    // The context of the Write in progress (for _Shapes; _mutex held).
    mutable HdPunkRayWriteContext *_writeCtx = nullptr;
    // SCENEAPI steps 14 and 16: this Write sends data as buffers (the
    // chunked API path; PUNKRAY_MESH_BUFFERS=0: files).
    bool _Buffers() const;
    // Adds buffer <namePrefix><name> and returns its parameter text
    // (` "buffer <param>" "<namePrefix><name>"`).
    std::string _Buffer(const std::string &param, const std::string &name,
                        punkray::SessionBuffer::Type type, size_t count,
                        std::shared_ptr<const void> data) const;
    // `Shape "plymesh"` with the data as buffers (names prefixed by `tag`).
    std::string _PlyBufferShape(const HdPunkRayPlyData &d, const std::string &tag = "") const;
    virtual HdRprim const &_Prim() const = 0;
    // pbrt Shape lines in object space ("" for nothing); extra goes on every
    // Shape (prim id, alpha). Called with _mutex held.
    virtual std::string _Shapes(std::string const &extra) const = 0;
    // Emissive materials become area lights on these shapes (meshes, points).
    virtual bool _CanEmit() const { return false; }
    // Displaced by the material's displacement (meshes with uvs).
    virtual bool _CanDisplace() const { return false; }
    // Called first when the scene is written, with whether the material asks
    // for displacement (curves then become tube meshes). With _mutex held.
    virtual void _PrepareWrite(bool displaced) const {}
    // Called before that with whether the material emits (points then become
    // one particle cloud). With _mutex held.
    virtual void _PrepareEmitter(bool emissive) const {}
    // `width` floats per pbrt vertex of primvar `name` for displacement
    // graphs (null when the prim lacks it), kept until the geometry changes.
    // Called with _mutex held.
    using FloatsPtr = std::shared_ptr<const std::vector<float>>;
    virtual FloatsPtr _PrimvarValues(std::string const &name, int width) const { return {}; }
    // The same values in a file, for the text form ("" when none; written
    // once per values). Called with _mutex held.
    std::string _PrimvarFile(std::string const &name, int width) const;
    // Forgets (and removes) the files _PrimvarFile wrote.
    void _ForgetPrimvarFiles() const;
    mutable std::map<std::string, std::string> _pvPaths;  // name#width -> file
    // Primvars for "punkrayprimvar" textures on shapes other than meshes
    // (pbrt "punkrayshapeprimvars"): one parameter string per pbrt Shape line
    // that _Shapes writes, or a single one for all; `found` gets the names
    // the prim has. Called with _mutex held, when the scene is written.
    using PrimvarList = std::vector<std::pair<std::string, int>>;
    virtual std::vector<std::string> _ShapePrimvars(PrimvarList const &pvs,
                                                    std::set<std::string> *found) const {
        return {};
    }
    // Constant primvars only, the same for every shape (implicit prims).
    std::vector<std::string> _ConstantShapePrimvars(PrimvarList const &pvs,
                                                    std::set<std::string> *found) const;
    // The shape primvar parameters of pbrt Shape line i (for _Shapes).
    std::string const &_ShapePv(size_t i) const;

public:
    // PERFPLAN P13.5: the object's own limits per bounce type (primvars:pbrt:max*)
    // and Karma's (primvars:karma:object:*limit), negative without one.
    void OwnLimits(HdPunkRayLimits *own, HdPunkRayLimits *karma) const;
protected:
    void _SyncTransform(HdSceneDelegate *sd);
    void _SyncInstancing(HdSceneDelegate *sd);  // after the instancer synced
    void _SyncDisplayColor(HdSceneDelegate *sd);  // and the other per-object primvars
    void _SyncOverrides(HdSceneDelegate *sd);     // (called by _SyncDisplayColor)
    void _SyncCategories(HdSceneDelegate *sd);  // light-linking collections

    HdPunkRayRenderDelegate *_delegate;
    mutable std::mutex _mutex;
    // Transform samples over HdPunkRay_SampleWindow, resampled at the shutter
    // when the scene is written.
    HdTimeSampleArray<GfMatrix4d, 4> _xform;
    bool _visible = true;
    GfVec3f _displayColor{0.18f, 0.18f, 0.18f};
    bool _hasDisplayColor = false;
    bool _displayColorVarying = false;  // not constant (meshes: per-vertex texture)
    float _displayOpacity = 1.f;
    float _irReflectance = -1.f;  // primvar pbrt:irReflectance, < 0: none
    std::string _reflectanceSpectrum;  // primvar pbrt:reflectanceSpectrum (L9.2)
    std::string _lightGroup;  // primvar pbrt:lightGroup: an emitter's group (PERFPLAN P11)
    // Per-object dicing primvars (pbrt:dicingRate, karma:object:dicingquality,
    // pbrt:dicingMaxTriangles), < 0: none (the render settings).
    float _dicingRate = -1.f, _dicingQuality = -1.f;
    int _dicingMaxTriangles = -1;
    // GPUPLAN L13: nested-dielectric priority (Karma's: 0 = highest), -1 = unset.
    int _dielectricPriority = -1;
    bool _renderHidden = false;  // karma:object:rendervisibility "" (GPUPLAN L10.3)
    // Motion blur per object (primvars pbrt:motionBlur, xformSamples, geoSamples, else
    // karma:object:mblur, xformsamples, geosamples), < 0: the render settings.
    float _ownBlur = -1.f, _ownXformSamples = -1.f, _ownGeoSamples = -1.f;
    HdPunkRayLimits _ownLimits{-1, -1, -1, -1, -1}, _ownKarmaLimits{-1, -1, -1, -1, -1};
    std::string _ownName;  // primvar pbrt:aov: a volume's label in light path expressions (CLOSUREPLAN C7)
    // Primvar pbrt:insideDielectrics: this volume is also inside nested glass and liquids
    // (bubbles, sediment); without it their interiors replace it (CLOSUREPLAN V1).
    bool _insideDielectrics = false;
    bool _insideDielectricsSet = false;  // (by the prim itself)
    // CLOSUREPLAN V5: pbrt:particleAmount is on (the density is an amount of particles);
    // the field with their radius in scene units, and metres per scene unit.
    bool _particleAmount = false;
    std::string _sizeField;
    float _particleMeters = 1;
    std::string _phase;  // a volume's phase function (pbrt:phaseFunction, ...), medium parameters
    // This object's shutter ({0, 0}: no blur, it stands at the frame), and the times its
    // motion is sampled at (one time without blur). With _mutex held.
    GfVec2f _Shutter() const;
    std::vector<float> _MotionTimes(TfToken const &setting, float own) const;
    mutable bool _warnedNoUV = false;  // displacement without uvs
    bool _instanced = false;
    VtArray<TfToken> _categories;
    // The scene delegate from the last sync (_SyncDisplayColor), for primvars
    // fetched when the scene is written.
    HdSceneDelegate *_sd = nullptr;
    mutable std::vector<std::string> _shapePv;  // see _ShapePrimvars
};

// ---------------------------------------------------------------------------
class HdPunkRayMesh final : public HdMesh, public HdPunkRayGeom {
public:
    HdPunkRayMesh(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayMesh() override;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    bool _CanEmit() const override { return true; }
    bool _CanDisplace() const override { return _hasUV; }
    FloatsPtr _PrimvarValues(std::string const &name, int width) const override;
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

public:
    std::string BakePly(bool *hasUV) const override;

private:
    void _WritePly(HdSceneDelegate *sceneDelegate, HdDirtyBits dirtyBits);
    // Deformation blur: (re)write the PLYs of the poses at the given times
    // when they changed. Called with _mutex held.
    void _UpdateMotion(std::vector<float> const &times) const;

    // The mesh as pbrt's plymesh takes it. The PLY file is written from it
    // only when a path is needed (_PlyFile).
    HdPunkRayPlyData _ply;
    std::string _PlyFile() const;  // _mutex held; empty: none
    mutable std::string _plyPath;
    bool _hasUV = false;
    size_t _numTriangles = 0;
    int _plyVersion = 0;

    // Deformation blur (only for meshes whose points are time-sampled): the
    // points over HdPunkRay_SampleWindow and how to rebuild the PLY from them.
    struct _Motion {
        HdTimeSampleArray<VtVec3fArray, 4> points;
        bool accelerated = false;  // (HdPunkRay_Accelerated)
        std::vector<int> source;       // PLY vertex -> point index
        std::vector<int32_t> indices;  // PLY triangle vertex indices
        VtVec3fArray normals;          // per PLY vertex: authored (static) normals
        bool smoothNormals = false;    // recompute vertex normals per pose
        HdMeshTopology topology;       // for smoothNormals (refined when subdivided)
        std::shared_ptr<HdPunkRaySubdiv> subdiv;  // refines each pose's points
        std::vector<GfVec2f> uvs;      // per PLY vertex (empty: none)
    };
    std::unique_ptr<_Motion> _motion;
    mutable std::vector<float> _motionTimes;
    // The poses at _motionTimes (P, N; uv and indices are _ply's), and their
    // PLY files, written when the text form needs them (_MotionPlys).
    mutable std::vector<HdPunkRayPlyData> _motionPoses;
    mutable std::vector<std::string> _motionPlys;
    const std::vector<std::string> &_MotionPlys() const;

    // Primvars for displacement graphs, fetched when a material asks for
    // them (the scene delegate is used outside Sync, while the scene is
    // written) and mapped like the PLY's vertices.
    struct _PvSource {
        HdSceneDelegate *sd = nullptr;
        std::vector<int> source;      // PLY vertex -> point index
        std::vector<size_t> corner;   // PLY vertex -> triangle corner (unwelded)
        bool unweld = false;
        VtVec3iArray tris;            // triangles (refined points)
        VtIntArray primParams;        // per triangle: coarse face
        HdMeshTopology topology;      // triangulated (refined when subdivided)
        std::shared_ptr<HdPunkRaySubdiv> subdiv;
        size_t numBasePoints = 0;
    };
    _PvSource _pv;
    mutable std::map<std::string, FloatsPtr> _pvValues;  // name#width -> values
    mutable std::set<std::string> _pvWarned;
};

// ---------------------------------------------------------------------------
class HdPunkRayCurves final : public HdBasisCurves, public HdPunkRayGeom {
public:
    HdPunkRayCurves(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayCurves() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    std::vector<std::string> _ShapePrimvars(PrimvarList const &pvs,
                                            std::set<std::string> *found) const override;
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}
    // GPUPLAN L14 A: as tube meshes (pbrt:curveTessellate, or a displaced
    // material) they displace like meshes and take per-vertex primvars.
    void _PrepareWrite(bool displaced) const override;
    bool _CanDisplace() const override { return _tubes; }
    FloatsPtr _PrimvarValues(std::string const &name, int width) const override;

private:
    void _BuildShapes(HdSceneDelegate *sceneDelegate);
    const HdPunkRayPlyData &_TubeMesh() const;  // builds the tube mesh once (P null: empty)
    std::string _TubePly() const;  // writes it once; "" if empty
    std::vector<std::string> _shapes;  // one pbrt curve per USD curve, object space
    // Per pbrt curve, for shape primvars and tubes: its USD curve, the point
    // index of each of its vertices, its Bezier/B-spline segment count, its
    // control points, widths through the same basis, and (ribbons) normals
    // at the segment boundaries.
    struct _CurveShape {
        size_t curve = 0;
        std::vector<int> points;
        int segments = 0;
        std::vector<GfVec3f> cp;
        std::vector<float> widths;
        std::vector<GfVec3f> normals;
        bool bspline = false;
    };
    bool _tessellate = false;  // primvar pbrt:curveTessellate
    int _tubeSides = 8, _tubeSteps = 8;  // pbrt:curveSides, pbrt:curveSteps
    mutable bool _tubes = false;  // this write uses tubes (_PrepareWrite)
    mutable HdPunkRayPlyData _tubeData;
    mutable std::string _tubePlyPath;
    // Per tube vertex: its pbrt curve and parameter (segment + t), for primvars.
    mutable std::vector<std::pair<int, float>> _tubeVertex;
    mutable std::map<std::string, FloatsPtr> _tubePvValues;
    std::vector<_CurveShape> _curveShapes;
    size_t _numPoints = 0, _numCurves = 0;
    TfToken _curveType, _curveBasis, _curveWrap;
};

// ---------------------------------------------------------------------------
class HdPunkRayPoints final : public HdPoints, public HdPunkRayGeom {
public:
    HdPunkRayPoints(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayPoints() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    std::vector<std::string> _ShapePrimvars(PrimvarList const &pvs,
                                            std::set<std::string> *found) const override;
    bool _CanEmit() const override { return true; }
    void _PrepareEmitter(bool emissive) const override;
    FloatsPtr _PrimvarValues(std::string const &name, int width) const override;
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

private:
    std::string _CloudShape(std::string const &extra) const;

    VtVec3fArray _points;
    std::shared_ptr<const std::vector<float>> _radii;  // per point (<= 0: not drawn)
    // The points over HdPunkRay_SampleWindow when they move (count 0: static).
    HdTimeSampleArray<VtVec3fArray, 4> _samples;
    std::vector<int> _pointIndex;  // per drawn sphere: its point
    // PERFPLAN P7: emissive points are one "punkrayparticles" shape (pbrt
    // patch 158) with per-point primvars; others a sphere each.
    mutable bool _cloud = false;
    bool _accelerated = false;  // (HdPunkRay_Accelerated)
    mutable std::map<std::string, FloatsPtr> _pvValues;  // name#width
};

// ---------------------------------------------------------------------------
// UsdVol 3D Gaussian splats (Hydra particleField) as pbrt "punkraygaussians"
// (splats.cpp, GPUPLAN L5).
class HdPunkRayParticleField final : public HdRprim, public HdPunkRayGeom {
public:
    HdPunkRayParticleField(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayParticleField() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;
    TfTokenVector const &GetBuiltinPrimvarNames() const override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

private:
    void _SyncSplats(HdSceneDelegate *sd);
    // The splats (SCENEAPI step 18: sent as buffers on the chunked path) and
    // their binary file (pbrt shapes.cpp has the format), written when the
    // text form needs it (_File; _mutex held).
    struct _Splats {
        std::shared_ptr<const std::vector<float>> pos, quat, scl, opa, sh;  // quat: x y z w
        int degree = 0;
    };
    _Splats _splats;
    mutable std::string _file;
    std::string _File() const;
    void _ForgetFile() const;
    size_t _count = 0;
};

// ---------------------------------------------------------------------------
// UsdGeom Sphere / Cylinder / Cone / Capsule as exact pbrt shapes (implicit.cpp).
class HdPunkRayImplicit final : public HdRprim, public HdPunkRayGeom {
public:
    HdPunkRayImplicit(TfToken const &type, SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayImplicit() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;
    TfTokenVector const &GetBuiltinPrimvarNames() const override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    std::vector<std::string> _ShapePrimvars(PrimvarList const &pvs,
                                            std::set<std::string> *found) const override;
    bool _CanEmit() const override { return true; }
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

private:
    void _SyncShape(HdSceneDelegate *sd);
    TfToken _type;
    std::string _axis;                 // rotation from +z to the prim's axis
    std::vector<std::string> _shapes;  // object-space pbrt shapes
};

// ---------------------------------------------------------------------------
// One output of a deferred Punk Post procedural (PERFPLAN P12, procedural.cpp):
// prim <procedural>/<output> of type punkRayProceduralOutput, made by
// HdPunkRay's procedural scene index from a PunkGraph generative procedural.
// It writes Shape "punkgraph": pbrt cooks the graph's chunks where rays go.
class HdPunkRayProcedural final : public HdRprim, public HdPunkRayGeom {
public:
    HdPunkRayProcedural(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayProcedural() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;
    TfTokenVector const &GetBuiltinPrimvarNames() const override;
    // The prim type (registered with Punk Post's runtime only).
    static TfToken const &PrimType();
    static bool Available();  // built with Punk Post

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &extra) const override;
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

private:
    void _SyncGraph(HdSceneDelegate *sd);
    struct _Data;  // graph text, output and bound inputs (procedural.cpp)
    std::shared_ptr<const _Data> _data;
};

// ---------------------------------------------------------------------------
// Camera that keeps its transform samples (over HdPunkRay_SampleWindow) for
// camera motion blur.
class HdPunkRayCamera final : public HdCamera {
public:
    explicit HdPunkRayCamera(SdfPath const &id);
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits) override;
    HdTimeSampleArray<GfMatrix4d, 4> GetTransformSamples() const;
    // pbrt Film parameters for the camera's spectral response (pbrt:sensor).
    std::string GetSensorParams() const;
    // GPUPLAN L6.5: pbrt:lensFile (resolved path, "" = thin lens) and
    // pbrt:apertureShape (pbrt's "aperture": "" = circular).
    std::string GetLensFile() const;
    std::string GetApertureShape() const;
    // GPUPLAN L7.5: exposure trim (stops) of the film sensor (pbrt:filmExposure).
    float GetFilmExposure() const;

private:
    mutable std::mutex _mutex;
    HdTimeSampleArray<GfMatrix4d, 4> _xform;
    std::string _sensor, _lensFile, _aperture;
    float _filmExposure = 0.f;
};

// GPUPLAN L7.5: pbrt Film parameters of a film stock (camera.cpp). uvCut: the
// lens's UV edge in nm (pbrt:filmUvCut), 0 = none.
std::string HdPunkRay_FilmSensorParams(std::string const &stock, float uvCut, const char *who);
// GPUPLAN L8.1: one of pbrt's named camera sensors (canon_eos_5d_mkii, ...).
bool HdPunkRay_IsNamedCameraSensor(std::string const &name);

// ---------------------------------------------------------------------------
// A volume field (openvdbAsset, or houdiniFieldAsset with a file on disk).
// CLOSUREPLAN V7: a grid in Houdini's memory (an "op:" path), held from the field's sync
// on. id: another one whenever its voxels or its place change. Null outside Houdini.
struct HdPunkRayHeldGrid {
    void *grid = nullptr;
    unsigned long long id = 0;
    bool empty = false;
    ~HdPunkRayHeldGrid();
};
std::shared_ptr<HdPunkRayHeldGrid> HdPunkRay_HoldGrid(
    const std::string &path, const std::string &name, int index,
    const std::shared_ptr<HdPunkRayHeldGrid> &last);
bool HdPunkRay_WriteHeld(const std::string &file, const std::vector<const HdPunkRayHeldGrid *> &grids,
                         const std::vector<std::string> &names);

class HdPunkRayField final : public HdField {
public:
    explicit HdPunkRayField(SdfPath const &id);
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits) override;
    HdDirtyBits GetInitialDirtyBitsMask() const override { return AllDirty; }
    void Get(std::string *filePath, std::string *gridName) const {
        std::lock_guard<std::mutex> l(_mutex);
        *filePath = _filePath;
        *gridName = _gridName;
        // Several grids of one name in a file: OpenVDB calls them name[0], name[1], ...
        if (_index > 0 && !_gridName.empty() && _filePath.rfind("op:", 0) != 0)
            *gridName += "[" + std::to_string(_index) + "]";
    }
    // Houdini's memory again: a volume moved in SOPs only changes its extent, not its fields.
    void Hold();
    std::shared_ptr<HdPunkRayHeldGrid> Held() const {
        std::lock_guard<std::mutex> l(_mutex);
        return _held;
    }

private:
    mutable std::mutex _mutex;
    std::string _filePath, _gridName;
    int _index = -1;
    std::shared_ptr<HdPunkRayHeldGrid> _held;
};

// ---------------------------------------------------------------------------
// A volume: its density field as a pbrt nanovdb medium in an interface box.
class HdPunkRayVolume final : public HdVolume, public HdPunkRayGeom {
public:
    HdPunkRayVolume(SdfPath const &id, HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayVolume() override;
    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits, TfToken const &reprToken) override;
    void Finalize(HdRenderParam *renderParam) override;
    void Write(std::ostream &os, HdRenderIndex &index, TfTokenVector const &renderTags,
               HdPunkRayWriteContext &ctx) const override;

protected:
    HdRprim const &_Prim() const override { return *this; }
    std::string _Shapes(std::string const &) const override { return ""; }
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override {}

private:
    // Its field bindings (Sync), resolved again when the scene is written
    // (PERFPLAN P1.7: a field's file can change without the volume being
    // synced); under _mutex.
    std::vector<HdVolumeFieldDescriptor> _fields;
    void _ResolveFields(HdRenderIndex &index) const;
    mutable std::string _fieldKey;   // the files and grids _nvdb was made from
    mutable std::string _nvdb;       // converted density (+ temperature) grids
    mutable GfRange3d _bbox;         // density's active voxels, volume object space
    mutable bool _hasTemperature = false;
    // CLOSUREPLAN V7: the simulation field the volume's fields name (an index into
    // volume.cpp's kSimFields), or -1. Under _mutex.
    mutable int _simField = -1;
    mutable std::string _heldKey;  // the held grids _nvdb is made of
    mutable std::vector<std::string> _heldFiles;
    mutable bool _hasSize = false;  // _nvdb has the particles' sizes (_sizeField)
    // Motion blur: from a velocity field, `_velocityScale` x it in units per second.
    float _velocityScale = 1.f;
    mutable float _velocityPerFrame = 0.f;  // (the scale for ray times, which are frames; 0: none)
    const int _slot;  // which size its box has (HdPunkRayRenderDelegate::VolumeSlot)
};

// ---------------------------------------------------------------------------
class HdPunkRayLight final : public HdLight {
public:
    HdPunkRayLight(SdfPath const &id, TfToken const &lightType,
                HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayLight() override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
              HdDirtyBits *dirtyBits) override;
    HdDirtyBits GetInitialDirtyBitsMask() const override { return AllDirty; }
    void Finalize(HdRenderParam *renderParam) override;

    // Append this light's pbrt description to the scene.
    void Write(std::ostream &os) const;
    bool IsDome() const { return _type == HdPrimTypeTokens->domeLight; }
    // Its light-link bit (-1: it lights everything).
    int LightLink() const { return _lightLink; }

private:
    HdPunkRayRenderDelegate *_delegate;
    TfToken _type;
    mutable std::mutex _mutex;
    // Under _mutex. The light in its own space (_body; empty: none), its
    // transform at the frame, and around it for motion blur.
    std::string _body;
    bool _area = false;  // _body is an area light and its shape
    GfMatrix4d _xf{1.0};
    HdTimeSampleArray<GfMatrix4d, 4> _xform;
    float _ownBlur = -1.f, _ownXformSamples = -1.f;  // pbrt:motionBlur, pbrt:xformSamples
    std::atomic<int> _lightLink{-1};
};

// ---------------------------------------------------------------------------
class HdPunkRayRenderBuffer;

class HdPunkRayRenderPass final : public HdRenderPass {
public:
    HdPunkRayRenderPass(HdRenderIndex *index, HdRprimCollection const &collection,
                     HdPunkRayRenderDelegate *delegate);
    ~HdPunkRayRenderPass() override;
    bool IsConverged() const override;

protected:
    void _Execute(HdRenderPassStateSharedPtr const &renderPassState,
                  TfTokenVector const &renderTags) override;

private:
    HdPunkRayRenderDelegate *_delegate;
    int _lastSceneVersion = -1;
    int _lastSettingsVersion = -1;
    GfMatrix4d _view{0.0}, _proj{0.0};
    HdPunkRayLens _lens;
    float _exposureScale = 1.f;  // camera exposure (UsdGeomCamera exposure:*)
    GfMatrix4d _viewOpen{0.0}, _viewClose{0.0};  // world-to-view at shutter open/close
    GfRect2i _dataWindow;
    TfTokenVector _renderTags;
    uint64_t _imageVersion = 0;
    std::vector<float> _image, _depth, _primIds, _instanceIds, _alpha;
    // GPUPLAN L15.1: pbrt AOVs the render vars ask for, and their data.
    std::vector<std::string> _aovNames;
    bool _wantCoverage = false;
    std::map<std::string, std::vector<float>> _aovData;
    std::vector<float> _aovScratch;
    static void _ToNdcDepth(std::vector<float> *zs, GfMatrix4d const &proj);
    std::string _BakeFilters() const;  // GPUPLAN L10.2
    bool _converged = false;
    bool _started = false;
    bool _pending = false;
    double _changeTime = 0, _lastStart = 0;
};

void HdPunkRay_SetHostFps(double fps);  // sceneIndexPlugin.cpp

// ---------------------------------------------------------------------------
class HdPunkRayRenderDelegate final : public HdRenderDelegate {
public:
    HdPunkRayRenderDelegate();
    explicit HdPunkRayRenderDelegate(HdRenderSettingsMap const &settingsMap);
    ~HdPunkRayRenderDelegate() override;

    HdRenderParam *GetRenderParam() const override { return _renderParam.get(); }
    const TfTokenVector &GetSupportedRprimTypes() const override;
    const TfTokenVector &GetSupportedSprimTypes() const override;
    const TfTokenVector &GetSupportedBprimTypes() const override;
    HdResourceRegistrySharedPtr GetResourceRegistry() const override;
    HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override;
    VtDictionary GetRenderStats() const override;

    HdRenderPassSharedPtr CreateRenderPass(HdRenderIndex *index,
                                           HdRprimCollection const &collection) override;
    HdInstancer *CreateInstancer(HdSceneDelegate *delegate, SdfPath const &id) override;
    void DestroyInstancer(HdInstancer *instancer) override;
    HdRprim *CreateRprim(TfToken const &typeId, SdfPath const &rprimId) override;
    void DestroyRprim(HdRprim *rPrim) override;
    HdSprim *CreateSprim(TfToken const &typeId, SdfPath const &sprimId) override;
    HdSprim *CreateFallbackSprim(TfToken const &typeId) override;
    void DestroySprim(HdSprim *sPrim) override;
    HdBprim *CreateBprim(TfToken const &typeId, SdfPath const &bprimId) override;
    HdBprim *CreateFallbackBprim(TfToken const &typeId) override;
    void DestroyBprim(HdBprim *bPrim) override;
    void CommitResources(HdChangeTracker *tracker) override {}
    HdAovDescriptor GetDefaultAovDescriptor(TfToken const &name) const override;
    TfTokenVector GetMaterialRenderContexts() const override;
    TfToken GetMaterialBindingPurpose() const override { return HdTokens->full; }
    void SetRenderSetting(TfToken const &key, VtValue const &value) override;

    // --- used by the prims and the render pass ---
    void Register(HdPunkRayGeom *g);
    void Unregister(HdPunkRayGeom *g);
    void Register(HdPunkRayLight *l);
    void Unregister(HdPunkRayLight *l);

    const std::string &GetTempDir() const { return _tempDir; }
    std::string NewTempPath(const std::string &stem, const std::string &ext);
    // pbrt:workingSpace (default ACEScg); read when prims sync.
    HdPunkRayWorkingSpace GetWorkingSpace() const;

    // Convert a lat-long environment image to pbrt's equal-area square
    // layout (cached). Returns an empty string on failure.
    std::string GetEquiAreaTexture(const std::string &latlong);
    // Convert an OpenVDB file's density grid (and temperature grid, if named)
    // to NanoVDB for pbrt's nanovdb medium with punkray_vdb2nvdb (cached).
    // bbox: the density's active voxels in the file's world space.
    // Light linking: each light-/shadow-link collection a light uses gets a
    // bit (0..63; -1 for none or when out of bits). LinkParam gives the
    // " \"integer punkraylinks\" [...]" shape parameter for a prim's
    // categories, or "" when no light uses linking.
    int LinkBit(TfToken const &collection);
    std::string LinkParam(VtArray<TfToken> const &categories);
    // GPUPLAN L12.2: a point file for Karma's Point Read (kma_pcread) in pbrt's
    // format (positions, radius and the looked-up attribute), converted from
    // a Houdini geometry file through the HDK (Houdini flavor only); cached
    // per file, mtime and attribute names. Empty on failure (warns).
    std::string GetPointFile(const std::string &file, const std::string &pattrib,
                             const std::string &radattrib, const std::string &attrib);
    // HdPunkRay_WriteIESTable, cached per file, mtime, angle scale and normalize.
    std::string GetIESTable(const std::string &ies, float angleScale, bool normalize);
    // A Houdini op: image (COP node, Houdini flavor) cooked into a float PFM.
    // Each op: path keeps its file; when the node changes, PollHoudiniImages
    // rewrites it and restarts the render (Houdini's viewport doesn't resync
    // anything when a COP changes, so the scene text can't depend on it).
    // Empty on failure (warns).
    std::string GetHoudiniImage(const std::string &opPath);
    // PERFPLAN P2: an image pbrt can't read (.tx, TIFF, .rat) converted with
    // Houdini's image library into the conversion cache (UDIM sets tile by tile;
    // the pattern comes back). "" without Houdini or if it can't be read.
    std::string GetConvertedImage(const std::string &file);
    // The same for a dome light: the image in pbrt's equal-area layout.
    std::string GetHoudiniEquiArea(const std::string &opPath);
    // Called by the render pass on every execute (at most 4 checks a second).
    void PollHoudiniImages();
    // GPUPLAN L12.1: one grid of a .vdb (float or vector) as a NanoVDB file for
    // pbrt's "punkrayvolumesample" texture; cached per file, mtime and grid.
    // Empty on failure (warns).
    std::string GetVolumeGrid(const std::string &vdb, const std::string &grid);
    // GPUPLAN L12.3: a VDB points grid (grid "" = the first) as a NanoVDB point
    // grid for pbrt's "punkraypointread" (P, attrib, radattrib and id only);
    // cached per file, mtime, grid and attributes. Empty on failure (warns).
    std::string GetPointGrid(const std::string &vdb, const std::string &grid,
                             const std::string &attrib, const std::string &radattrib);
    // quantize: "" (float, or lossless half for grids saved as half), "fp16" or
    // "fpn:<tolerance>" (PERFPLAN P6a.2, punkray_vdb2nvdb --quantize; the error
    // is printed per grid). velocity: "" or "grids open close" (--velocity).
    bool GetNanoVDB(const std::string &vdb, const std::string &densityGrid,
                    const std::string &temperatureGrid, const std::string &sizeGrid,
                    const std::string &quantize, const std::string &velocity,
                    std::string *nvdb, GfRange3d *bbox);
    // pbrt:volumeQuantize (+ tolerance) as GetNanoVDB's quantize argument.
    std::string GetVolumeQuantize() const;

    // Write the full pbrt scene to a file and start rendering it.
    // A coverage AOV ("Af") is bound: record coverage whatever the lights are.
    void SetWantCoverage(bool want) { _wantCoverage = want; }
    // The last started render's colour is premultiplied by coverage (no
    // environment the camera sees), so the coverage is the colour's alpha too.
    bool ColorHasCoverage() const { return _colorHasCoverage; }
    std::atomic<bool> _wantCoverage{false}, _colorHasCoverage{false};
    bool StartRender(HdRenderIndex *index, const GfMatrix4d &view,
                     const GfMatrix4d &proj, int width, int height,
                     TfTokenVector const &renderTags, HdPunkRayLens const &lens,
                     const GfMatrix4d *viewClose = nullptr, float exposureScale = 1.f,
                     const std::vector<std::string> &aovs = {});
    void StopRender() { _session.Stop(); }
    punkray::PbrtSession &GetSession() { return _session; }
    int GetSpp() const;

    template <typename T>
    T GetSetting(TfToken const &key, T const &def) const;

    // Motion blur shutter interval in frames relative to the current time
    // (open == close: no blur). Set by the render pass from the camera; the
    // prims sample their transforms over it when they sync.
    GfVec2f GetShutter() const { return _shutter; }
    void SetShutter(GfVec2f s) { _shutter = s; }
    // pbrt:motionBlur: what objects without a setting of their own do. The shutter is also
    // open when it is off but an object turns its blur on.
    bool GetBlurDefault() const { return _blurDefault; }
    void SetBlurDefault(bool b) { _blurDefault = b; }
    void CountOwnBlur(int change) { _ownBlurOn += change; }
    bool AnyOwnBlur() const { return _ownBlurOn > 0; }
    // PERFPLAN P13.5: the limit set of an object with these limits (0: the scene's).
    int LimitSet(HdPunkRayLimits const &own, HdPunkRayLimits const &karma) const;
    // The lowest number no other volume has (CLOSUREPLAN V1; see HdPunkRayVolume::Write).
    int VolumeSlot();
    void ReleaseVolumeSlot(int slot);

private:
    std::mutex _volumeSlotMutex;
    std::set<int> _volumeSlots;
    std::string _BakeCamera(HdRenderIndex *index) const;  // GPUPLAN L10
    // PERFPLAN P13: the integrator's maxdepth and limits per bounce type.
    std::string _DepthParameters();
    HdPunkRayLimits _ResolveLimits(HdPunkRayLimits const &own, HdPunkRayLimits const &karma) const;
    // PERFPLAN P13.5: the scene's limits, whether objects' Karma limits count (per
    // type), and the other sets that objects have, numbered from 1. Set by
    // _DepthParameters, before the geoms are written.
    HdPunkRayLimits _limits{-1, -1, -1, -1, -1};
    std::array<bool, 5> _followKarma{};
    std::map<HdPunkRayLimits, int> _limitSets;
    std::string _limitSetText;
    bool _notedKarmaLimits = false;
    void _Init();
    std::string _PbrtExecutable() const;

    std::unique_ptr<HdPunkRayRenderParam> _renderParam;
    HdRenderSettingDescriptorList _settingDescriptors;
    std::mutex _registryMutex;
    std::set<HdPunkRayGeom *> _geoms;
    std::set<HdPunkRayLight *> _lights;
    std::string _tempDir;
    std::atomic<int> _tempCounter{0};
    std::mutex _texMutex;
    std::mutex _convertMutex;
    std::map<std::string, std::string> _equiAreaCache;
    std::map<std::string, std::pair<std::string, GfRange3d>> _nanoVdbCache;
    std::map<std::string, std::string> _iesCache;
    std::map<std::string, std::string> _pointFileCache;
    struct _HoudiniImage {
        std::string version, file;   // file: stable for the op: path
        std::string equiArea;        // stable too, when a dome uses it
        int opid = -1;
        long long nodeVersion = -1;  // HdPunkRay_HoudiniImageVersion at the last cook
        bool ok = false;
    };
    bool _CookHoudiniImage(const std::string &opPath, _HoudiniImage &img);  // _texMutex held
    bool _MakeEquiArea(const std::string &latlong, const std::string &out);
    std::map<std::string, _HoudiniImage> _houdiniImages;
    std::chrono::steady_clock::time_point _lastHoudiniPoll;
    std::mutex _linkMutex;
    std::map<TfToken, int> _linkBits;
public:
    // SCENEAPI step 13: what every geom's text depends on beyond its own
    // inputs: the light-link bits (they only grow) and the fields (volumes).
    std::atomic<uint64_t> linkVersion{0}, fieldVersion{0};
private:
    // Geoms' text from the last render, by path (StartRender, chunked).
    struct _GeomText {
        std::string key, text;
        std::map<std::string, std::string> shared;  // its sharedChunks entries
        std::vector<punkray::SessionBuffer> buffers;  // its data (SCENEAPI step 14)
    };
    std::map<SdfPath, _GeomText> _geomText;
    punkray::PbrtSession _session;
    // GPUPLAN H4: what the last render ran on ("cpu", or "gpu" and pbrt's
    // "GPU n: <name>" line, read from its log); warn once about a fallback.
    std::string _renderDevice = "cpu";
    mutable std::string _gpuName;
    std::string _gpuNameKey;  // command line _gpuName was read for
    std::atomic<int> _fileEpoch{0};  // COP images rewritten in place
    // GPUPLAN L11.2: what the current render started with, for the render
    // stats (and through husk.metadata, the EXR's metadata).
    mutable std::mutex _statsMutex;
    GfMatrix4d _statsView{1.0}, _statsProj{1.0};
    int _statsWidth = 0, _statsHeight = 0;
    std::string _statsEngine;
    VtDictionary _statsSettings;
    // L11.3c: the last full render's statistics; a camera-only render (kept
    // world) doesn't count the scene again, so its missing scene-level
    // entries come from here.
    mutable VtDictionary _worldStatistics;
    bool _warnedGpuFallback = false;
    // PERFPLAN P14: the path cache this session wrote last, and its frame.
    std::string _recordPath;
    float _recordFrame = 0;
    int _renderCount = 0;
    GfVec2f _shutter{0.f, 0.f};
    bool _blurDefault = true;
    std::atomic<int> _ownBlurOn{0};  // objects with their own blur on

    static std::mutex _resourceRegistryMutex;
    static std::atomic_int _counterResourceRegistry;
    static HdResourceRegistrySharedPtr _resourceRegistry;
};

// ---------------------------------------------------------------------------
class HdPunkRayRendererPlugin final : public HdRendererPlugin {
public:
    HdPunkRayRendererPlugin() = default;
    ~HdPunkRayRendererPlugin() override = default;
    HdRenderDelegate *CreateRenderDelegate() override;
    HdRenderDelegate *CreateRenderDelegate(HdRenderSettingsMap const &settingsMap) override;
    void DeleteRenderDelegate(HdRenderDelegate *renderDelegate) override;
#if PXR_VERSION >= 2608
    bool IsSupported(const HdRendererCreateArgsSchema &args,
                     std::string *reasonWhyNot = nullptr) const override;
#elif PXR_VERSION >= 2505
    bool IsSupported(HdRendererCreateArgs const &args,
                     std::string *reasonWhyNot = nullptr) const override;
#else
    bool IsSupported(bool gpuEnabled = true) const override;
#endif
};

// Depth AOV convention (reversed in Houdini). See renderPass.cpp.
bool HdPunkRay_ReversedDepth();
float HdPunkRay_FarDepth();

PXR_NAMESPACE_CLOSE_SCOPE

#endif
