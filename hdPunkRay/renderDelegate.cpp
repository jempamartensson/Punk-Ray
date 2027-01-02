// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0

#include "hdPunkRay.h"
#include "env.h"
#include "renderBuffer.h"

#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/resourceRegistry.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/tf/pathUtils.h"

#include "punkray_version.h"
#include <algorithm>
#include <map>
#include <set>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char **environ;

#ifdef PUNKRAY_HOUDINI
std::string HdPunkRay_HoudiniImageKind(const std::string &src);
bool HdPunkRay_HoudiniConvertImage(const std::string &src, const std::string &dst);
// houdiniImage.cpp (HDK)
bool HdPunkRay_HoudiniImage(const std::string &path, std::string *version,
                         std::string (*writeTo)(void *ctx, const std::string &version),
                         void *ctx, int *opid, std::string *error);
long long HdPunkRay_HoudiniImageVersion(int opid);
bool HdPunkRay_HoudiniPointFile(const std::string &in, const std::string &out,
                                const std::string &pattrib, const std::string &radattrib,
                                const std::string &attrib, std::string *warning,
                                std::string *error);
#endif

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PUBLIC_TOKENS(HdPunkRaySettingsTokens, HDPUNKRAY_SETTINGS_TOKENS);

// --- formatting helpers ------------------------------------------------------

// GPUPLAN L16: the scene's identity for checkpoints. FNV-1a over the scene
// text without comments and without the output path; each file the delegate
// wrote (meshes, images, ...: names change between sessions) counts by its
// contents. Files elsewhere count by path.
static uint64_t HdPunkRay_Fnv(const char *p, size_t n, uint64_t h = 1469598103934665603ull)
{
    for (size_t i = 0; i < n; ++i) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static std::string HdPunkRay_SceneHash(const std::string &text, const std::string &output,
                                       const std::string &tempDir)
{
    std::map<std::string, std::string> fileHash;
    auto hashFile = [&](const std::string &path) -> std::string {
        auto it = fileHash.find(path);
        if (it != fileHash.end())
            return it->second;
        uint64_t h = 1469598103934665603ull;
        std::ifstream f(path, std::ios::binary);
        std::vector<char> buf(1 << 20);
        while (f) {
            f.read(buf.data(), buf.size());
            h = HdPunkRay_Fnv(buf.data(), size_t(f.gcount()), h);
        }
        return fileHash[path] = TfStringPrintf("%016llx", (unsigned long long)h);
    };
    const std::string prefix = tempDir + "/";
    uint64_t h = 1469598103934665603ull;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line[0] == '#')
            continue;
        if (!output.empty())
            for (size_t at; (at = line.find(output)) != std::string::npos;)
                line.erase(at, output.size());
        for (size_t at = 0; (at = line.find(prefix, at)) != std::string::npos;) {
            size_t q = line.find('"', at);
            if (q == std::string::npos)
                q = line.size();
            const std::string id = hashFile(line.substr(at, q - at));
            line.replace(at, q - at, id);
            at += id.size();
        }
        h = HdPunkRay_Fnv(line.data(), line.size(), h);
        h = HdPunkRay_Fnv("\n", 1, h);
    }
    return TfStringPrintf("%016llx", (unsigned long long)h);
}

// $F and $F2..$F9 (zero padded) in a checkpoint or path cache path.
static std::string HdPunkRay_ExpandFrame(std::string path, double frame)
{
    const long f = std::lround(frame);
    for (size_t at; (at = path.find("$F")) != std::string::npos;) {
        size_t len = 2;
        int pad = 0;
        if (at + 2 < path.size() && path[at + 2] >= '1' && path[at + 2] <= '9') {
            pad = path[at + 2] - '0';
            len = 3;
        }
        path.replace(at, len, TfStringPrintf("%0*ld", pad, f));
    }
    return path;
}

std::string HdPunkRay_Quote(const std::string &s)
{
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\')
            r += '\\';
        r += c;
    }
    return r + "\"";
}

std::string HdPunkRay_Matrix(const GfMatrix4d &m)
{
    // pbrt's Transform takes the matrix in the same element order as
    // GfMatrix4d's row-vector storage (translation in elements 12..14).
    char buf[512];
    const double *d = m.GetArray();
    int n = snprintf(buf, sizeof(buf), "[");
    for (int i = 0; i < 16; ++i)
        n += snprintf(buf + n, sizeof(buf) - n, "%s%.9g", i ? " " : "", d[i]);
    snprintf(buf + n, sizeof(buf) - n, "]");
    return buf;
}

std::string HdPunkRay_Rgb(const GfVec3f &c)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "[%.7g %.7g %.7g]", c[0], c[1], c[2]);
    return buf;
}

// --- delegate ----------------------------------------------------------------

static const TfTokenVector _supportedRprims = {
    HdPrimTypeTokens->mesh,   HdPrimTypeTokens->basisCurves, HdPrimTypeTokens->points,
    HdPrimTypeTokens->volume, HdPrimTypeTokens->sphere,      HdPrimTypeTokens->cylinder,
    HdPrimTypeTokens->cone,   HdPrimTypeTokens->capsule,     TfToken("particleField")};
static const TfTokenVector _supportedSprims = {
    HdPrimTypeTokens->camera,      HdPrimTypeTokens->material,
    HdPrimTypeTokens->distantLight, HdPrimTypeTokens->sphereLight,
    HdPrimTypeTokens->rectLight,   HdPrimTypeTokens->diskLight,
    HdPrimTypeTokens->cylinderLight, HdPrimTypeTokens->domeLight};
TF_DEFINE_PRIVATE_TOKENS(_fieldTokens, (openvdbAsset)(houdiniFieldAsset));
static const TfTokenVector &_SupportedBprims()
{
    static const TfTokenVector types = {HdPrimTypeTokens->renderBuffer,
                                        _fieldTokens->openvdbAsset,
                                        _fieldTokens->houdiniFieldAsset};
    return types;
}

// GPUPLAN L11.3: problems for the artist, once each.
namespace {
std::mutex _problemMutex;
std::vector<std::string> _problems;
std::set<std::string> _problemSet;
size_t _problemCount = 0;
}  // namespace

void HdPunkRay_Problem(const std::string &message)
{
    {
        std::lock_guard<std::mutex> lock(_problemMutex);
        ++_problemCount;
        if (!_problemSet.insert(message).second)
            return;  // known: counted, not printed again
        if (_problems.size() < 200)
            _problems.push_back(message);
    }
    TF_WARN("%s", message.c_str());
    if (HdPunkRay_HasEnv("DEBUG"))  // (hython drops Tf warnings, and only 200 are kept)
        fprintf(stderr, "hdPunkRay problem: %s\n", message.c_str());
}

std::vector<std::string> HdPunkRay_Problems(size_t *total)
{
    std::lock_guard<std::mutex> lock(_problemMutex);
    if (total)
        *total = _problemSet.size();
    return _problems;
}

void HdPunkRay_ClearProblems()
{
    std::lock_guard<std::mutex> lock(_problemMutex);
    _problems.clear();
    _problemSet.clear();
    _problemCount = 0;
}

// Velocities are in units per second, sampled at times in frames (sceneIndexPlugin.cpp).
static void _HostFps(TfToken const &key, VtValue const &value)
{
    static const TfToken houdiniFps("houdini:fps");
    if (key != houdiniFps)
        return;
    const VtValue fps = VtValue::Cast<double>(value);
    HdPunkRay_SetHostFps(fps.IsEmpty() ? 0 : fps.UncheckedGet<double>());
}

HdPunkRayRenderDelegate::HdPunkRayRenderDelegate() : HdRenderDelegate() { _Init(); }

HdPunkRayRenderDelegate::HdPunkRayRenderDelegate(HdRenderSettingsMap const &settingsMap)
    : HdRenderDelegate(settingsMap)
{
    for (auto const &kv : settingsMap)
        _HostFps(kv.first, kv.second);
    if (HdPunkRay_HasEnv("DEBUG"))
        for (auto const &kv : settingsMap)
            fprintf(stderr, "hdPunkRay: initial setting %s = %s\n", kv.first.GetText(),
                    TfStringify(kv.second).c_str());
    _Init();
}

void HdPunkRayRenderDelegate::_Init()
{
    HdPunkRay_ClearProblems();  // GPUPLAN L11.3: a new session
    _renderParam = std::make_unique<HdPunkRayRenderParam>(this);

    auto add = [&](const char *name, TfToken const &key, VtValue def) {
        _settingDescriptors.push_back({name, key, def});
        if (_settingsMap.find(key) == _settingsMap.end())
            _settingsMap[key] = def;
    };
    add("Pixel Samples", HdPunkRaySettingsTokens->pixelSamples, VtValue(256));
    // PERFPLAN P4: Pixel Samples is the average; noisy pixels get up to 4x.
    add("Adaptive Sampling", HdPunkRaySettingsTokens->adaptiveSampling, VtValue(false));
    add("Adaptive Minimum Samples", HdPunkRaySettingsTokens->adaptiveMinSamples, VtValue(32));
    // GPUPLAN L16: render limits and checkpoints (batch renders).
    add("Time Limit (s, 0 = none)", HdPunkRaySettingsTokens->timeLimit, VtValue(0.f));
    add("CPU Hours Limit (0 = none)", HdPunkRaySettingsTokens->cpuHoursLimit, VtValue(0.f));
    add("Checkpoint ($F: frame)", HdPunkRaySettingsTokens->checkpoint, VtValue(std::string()));
    add("Resume From Checkpoint", HdPunkRaySettingsTokens->resume, VtValue(true));
    add("Checkpoint Interval (s)", HdPunkRaySettingsTokens->checkpointInterval, VtValue(300.f));
    // PERFPLAN P14: write the camera paths instead of an image (batch renders).
    add("Record Paths To ($F: frame)", HdPunkRaySettingsTokens->recordPaths,
        VtValue(std::string()));
    add("Max Depth", HdPunkRaySettingsTokens->maxDepth, VtValue(5));
    // PERFPLAN P13: limits per bounce type, in bounces as Karma counts them.
    add("Max Diffuse Bounces (-1 = no limit)", HdPunkRaySettingsTokens->maxDiffuse, VtValue(-1.f));
    add("Max Reflections (-1 = no limit)", HdPunkRaySettingsTokens->maxReflection, VtValue(-1.f));
    add("Max Refractions (-1 = no limit)", HdPunkRaySettingsTokens->maxRefraction, VtValue(-1.f));
    add("Max Volume Bounces (-1 = no limit)", HdPunkRaySettingsTokens->maxVolume, VtValue(-1.f));
    add("Max SSS Bounces (-1 = no limit)", HdPunkRaySettingsTokens->maxSSS, VtValue(-1.f));
    add("Use Karma's Limits", HdPunkRaySettingsTokens->useKarmaLimits, VtValue(false));
    add("Integrator (volpath, path, bdpt, simplepath, ambientocclusion, ...)",
        HdPunkRaySettingsTokens->integrator, VtValue(std::string("volpath")));
    add("Sampler (zsobol, sobol, halton, pmj02bn, independent, ...)",
        HdPunkRaySettingsTokens->sampler, VtValue(std::string("zsobol")));
    add("Threads (0 = all but two)", HdPunkRaySettingsTokens->threads, VtValue(0));
    add("Regularize BSDFs", HdPunkRaySettingsTokens->regularize, VtValue(false));
    // PERFPLAN P3: Embree on the CPU (the default since 2026-12-11; GPU runs keep HIPRT).
    add("Accelerator (embree, bvh)", HdPunkRaySettingsTokens->accelerator,
        VtValue(std::string("embree")));
    // PERFPLAN P3.4: curves as round tubes in Embree (opt-in; embree only).
    add("Round Curves (Embree)", HdPunkRaySettingsTokens->roundCurves, VtValue(false));
    // PERFPLAN P5: path guiding (Open PGL; CPU volpath only).
    add("Path Guiding (off, surface, volume, both)", HdPunkRaySettingsTokens->guiding,
        VtValue(std::string("off")));
    add("Guiding Training Samples", HdPunkRaySettingsTokens->guidingTrainingSamples,
        VtValue(128));
    add("Guiding Probability", HdPunkRaySettingsTokens->guidingProbability, VtValue(0.5f));
    add("Denoise", HdPunkRaySettingsTokens->denoise, VtValue(false));
    add("Splat Intensity", HdPunkRaySettingsTokens->splatIntensity, VtValue(1.0f));
    add("Depth of Field (camera fStop / focusDistance)", HdPunkRaySettingsTokens->depthOfField,
        VtValue(true));
    add("Motion Blur (camera shutter)", HdPunkRaySettingsTokens->motionBlur, VtValue(true));
    add("Transform Motion Samples", HdPunkRaySettingsTokens->xformSamples, VtValue(2));
    add("Deformation Motion Samples", HdPunkRaySettingsTokens->geoSamples, VtValue(2));
    add("Subdivision Level (catmullClark/loop meshes, 0 = off)",
        HdPunkRaySettingsTokens->subdivLevel, VtValue(2));
    add("Volume Density Scale", HdPunkRaySettingsTokens->volumeDensity, VtValue(1.f));
    add("Volume Albedo", HdPunkRaySettingsTokens->volumeAlbedo, VtValue(0.9f));
    add("Volume Temperature Scale (Kelvin per unit, 0 = no emission)",
        HdPunkRaySettingsTokens->volumeTemperatureScale, VtValue(0.f));
    // PERFPLAN P6.2: pyro fire as a light (NEE with MIS).
    add("Fire Lights (pyro fire sampled as a light)", HdPunkRaySettingsTokens->fireLights,
        VtValue(true));
    add("Passes Through Mirrors Too (punkray:through:...)", HdPunkRaySettingsTokens->throughMirrors, VtValue(false));
    // PERFPLAN P6a.2: lossy grid quantization (opt-in; the error is printed).
    add("Volume Quantize (off, fp16, fpn)", HdPunkRaySettingsTokens->volumeQuantize,
        VtValue(std::string("off")));
    add("Volume Quantize Tolerance (fpn, fraction of the grid's range)",
        HdPunkRaySettingsTokens->volumeQuantizeTolerance, VtValue(0.005f));
    add("Export .pbrt Scene To", HdPunkRaySettingsTokens->exportPath, VtValue(std::string()));
    add("Displacement (true displacement of meshes)", HdPunkRaySettingsTokens->displacement,
        VtValue(true));
    add("Dicing Rate (displacement edge length in pixels)", HdPunkRaySettingsTokens->dicingRate,
        VtValue(2.f));
    add("Dicing Max Triangles (per displaced mesh)", HdPunkRaySettingsTokens->dicingMaxTriangles,
        VtValue(20000000));
    add("Dicing Camera Tolerance (0 = dice again at every camera change)",
        HdPunkRaySettingsTokens->dicingCameraTolerance, VtValue(0.25f));
    add("Dicing Camera (camera prim path; empty = the render camera)",
        HdPunkRaySettingsTokens->dicingCamera, VtValue(std::string()));
    add("Freeze Dicing (displaced meshes keep their dicing while the camera moves)",
        HdPunkRaySettingsTokens->freezeDicing, VtValue(false));
    add("Material Preview (UsdPreviewSurface instead of MaterialX / Karma graphs)",
        HdPunkRaySettingsTokens->materialPreview, VtValue(false));
    add("Energy-Conserving Rough Surfaces (off: rough glass and metal as before patch 231)",
        HdPunkRaySettingsTokens->energyConservation, VtValue(true));
    add("Material Layers (standard, exact: light followed through every layer, albedo: fast preview)",
        HdPunkRaySettingsTokens->layering, VtValue(std::string("exact")));
    // GPUPLAN H4: gpu runs punkray-cuda (NVIDIA) or punkray-hip (AMD) --gpu (wavefront
    // integrator; falls back to the CPU, with one warning, without either and its GPU).
    add("Device (cpu, gpu)", HdPunkRaySettingsTokens->device, VtValue(std::string("cpu")));
    add("GPU Device (-1 = automatic)", HdPunkRaySettingsTokens->gpuDevice, VtValue(-1));
    _PopulateDefaultSettings(_settingDescriptors);

    std::string base = HdPunkRay_Getenv("TMPDIR");
    if (base.empty())
        base = std::filesystem::temp_directory_path().string();
    // PUNKRAY_TMPDIR may name a directory that doesn't exist yet: make it (a
    // missing one used to leave pbrt nowhere to write, and the render black).
    std::error_code mkEc;
    std::filesystem::create_directories(base, mkEc);
    // Remove directories left behind by crashed processes (punkray-<pid>-*, and
    // hdpbrt-<pid>-* from before the rename).
    std::error_code ec;
    for (auto &e : std::filesystem::directory_iterator(base, ec)) {
        const std::string name = e.path().filename().string();
        size_t prefix = 0;
        if (TfStringStartsWith(name, "punkray-"))
            prefix = 8;
        else if (TfStringStartsWith(name, "hdpbrt-"))
            prefix = 7;
        else
            continue;
        pid_t pid = (pid_t)atoi(name.c_str() + prefix);
        if (pid > 0 && pid != getpid() && kill(pid, 0) != 0 && errno == ESRCH)
            std::filesystem::remove_all(e.path(), ec);
    }
    std::string tmpl = base + "/punkray-" + std::to_string(getpid()) + "-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back(0);
    if (mkdtemp(buf.data()))
        _tempDir = buf.data();
    else
        PUNKRAY_WARN("cannot create a temp directory in %s: %s", base.c_str(), strerror(errno));
}

HdPunkRayRenderDelegate::~HdPunkRayRenderDelegate()
{
    _session.Stop();
    if (!_tempDir.empty() && HdPunkRay_Getenv("KEEP_TMP").empty()) {
        std::error_code ec;
        std::filesystem::remove_all(_tempDir, ec);
    }
}

const TfTokenVector &HdPunkRayRenderDelegate::GetSupportedRprimTypes() const
{
    // PERFPLAN P12: deferred Punk Post procedurals, when built with Punk Post.
    static const TfTokenVector types = [] {
        TfTokenVector t = _supportedRprims;
        if (HdPunkRayProcedural::Available())
            t.push_back(HdPunkRayProcedural::PrimType());
        return t;
    }();
    return types;
}
const TfTokenVector &HdPunkRayRenderDelegate::GetSupportedSprimTypes() const { return _supportedSprims; }
const TfTokenVector &HdPunkRayRenderDelegate::GetSupportedBprimTypes() const { return _SupportedBprims(); }

HdResourceRegistrySharedPtr HdPunkRayRenderDelegate::GetResourceRegistry() const
{
    static HdResourceRegistrySharedPtr registry = std::make_shared<HdResourceRegistry>();
    return registry;
}

HdPunkRayLimits HdPunkRayRenderDelegate::_ResolveLimits(HdPunkRayLimits const &own,
                                                        HdPunkRayLimits const &karma) const
{
    HdPunkRayLimits l = _limits;
    for (size_t t = 0; t < l.size(); ++t) {
        if (own[t] >= 0)
            l[t] = own[t];
        else if (_followKarma[t] && karma[t] >= 0)
            l[t] = karma[t];
    }
    return l;
}

int HdPunkRayRenderDelegate::VolumeSlot()
{
    std::lock_guard<std::mutex> lock(_volumeSlotMutex);
    int slot = 0;
    while (!_volumeSlots.insert(slot).second)
        ++slot;
    return slot;
}

void HdPunkRayRenderDelegate::ReleaseVolumeSlot(int slot)
{
    std::lock_guard<std::mutex> lock(_volumeSlotMutex);
    _volumeSlots.erase(slot);
}

int HdPunkRayRenderDelegate::LimitSet(HdPunkRayLimits const &own, HdPunkRayLimits const &karma) const
{
    if (_limitSets.empty())
        return 0;
    auto it = _limitSets.find(_ResolveLimits(own, karma));
    return it == _limitSets.end() ? 0 : it->second;
}

std::string HdPunkRayRenderDelegate::_DepthParameters()
{
    // Karma's property, its default, the vertices one such bounce takes (a
    // subsurface walk: its entry and its exit), our setting and pbrt's name.
    struct Limit {
        TfToken karma;
        float karmaDefault;
        int vertices;
        TfToken setting;
        const char *pbrt;
    };
    static const Limit types[] = {
        {TfToken("karma:object:diffuselimit"), 1, 1, HdPunkRaySettingsTokens->maxDiffuse, "diffuse"},
        {TfToken("karma:object:reflectlimit"), 4, 1, HdPunkRaySettingsTokens->maxReflection,
         "reflection"},
        {TfToken("karma:object:refractlimit"), 4, 1, HdPunkRaySettingsTokens->maxRefraction,
         "refraction"},
        {TfToken("karma:object:volumelimit"), 0, 1, HdPunkRaySettingsTokens->maxVolume, "volume"},
        {TfToken("karma:object:ssslimit"), 1, 2, HdPunkRaySettingsTokens->maxSSS, "sss"}};
    const bool karma = GetSetting<bool>(HdPunkRaySettingsTokens->useKarmaLimits, false);
    int depth = std::max(1, GetSetting<int>(HdPunkRaySettingsTokens->maxDepth, 5));
    bool authored = false;
    std::string limits;
    for (size_t i = 0; i < _limits.size(); ++i) {
        const Limit &t = types[i];
        authored |= !GetRenderSetting(t.karma).IsEmpty();
        float limit = GetSetting<float>(t.setting, -1.f);
        _followKarma[i] = karma && limit < 0;
        if (_followKarma[i])
            limit = std::max(0.f, GetSetting<float>(t.karma, t.karmaDefault));
        _limits[i] = limit >= 0 ? limit : -1.f;
        if (limit >= 0) {
            char s[64];
            snprintf(s, sizeof(s), " \"float punkraymax%s\" %.9g", t.pbrt, limit);
            limits += s;
        }
    }
    // PERFPLAN P13.5: objects with limits of their own. Sorted by value, so the
    // numbers don't depend on the order objects came in.
    _limitSets.clear();
    {
        std::lock_guard<std::mutex> lock(_registryMutex);
        for (HdPunkRayGeom *g : _geoms) {
            HdPunkRayLimits own, theirs;
            g->OwnLimits(&own, &theirs);
            const HdPunkRayLimits l = _ResolveLimits(own, theirs);
            if (l != _limits)
                _limitSets[l] = 0;
        }
    }
    _limitSetText.clear();
    // The longest path the limits allow, with direct light where it ends (on
    // skin that takes the walk's two vertices).
    float longest = 0;
    auto pathLength = [&](HdPunkRayLimits const &l) {
        float n = 2;
        for (size_t i = 0; i < l.size(); ++i)
            n += types[i].vertices * std::ceil(std::max(0.f, l[i]));
        longest = std::max(longest, n);
    };
    pathLength(_limits);
    int set = 0;
    for (auto &kv : _limitSets) {
        kv.second = ++set;
        pathLength(kv.first);
        for (float v : kv.first) {
            char s[32];
            snprintf(s, sizeof(s), " %.9g", v);
            _limitSetText += s;
        }
    }
    if (set > 0)
        limits += " \"float punkraylimitsets\" [" + _limitSetText + " ]";
    if (!karma) {
        if (authored && !_notedKarmaLimits) {
            _notedKarmaLimits = true;
            fprintf(stderr, "hdPunkRay: the scene's Karma ray limits (karma:object:*limit) are "
                            "ignored; pbrt:useKarmaLimits follows them.\n");
        }
    } else {
        // The default depth would cut paths that Karma keeps. (By value:
        // Houdini's viewport sends every setting, authored or not.)
        if (depth == 5)
            depth = std::max(depth, (int)std::min(longest, 256.f));
        static const TfToken colorTok("karma:object:limitcolor");
        const VtValue color = GetRenderSetting(colorTok);
        if ((color.IsHolding<GfVec3f>() && color.UncheckedGet<GfVec3f>() != GfVec3f(0)) ||
            (color.IsHolding<GfVec3d>() && color.UncheckedGet<GfVec3d>() != GfVec3d(0)))
            PUNKRAY_WARN("hdPunkRay: karma:object:limitcolor isn't followed: paths over a limit "
                         "stay black.");
    }
    return " \"integer maxdepth\" " + std::to_string(depth) + limits;
}

HdRenderSettingDescriptorList HdPunkRayRenderDelegate::GetRenderSettingDescriptors() const
{
    return _settingDescriptors;
}

void HdPunkRayRenderDelegate::SetRenderSetting(TfToken const &key, VtValue const &value)
{
    // Accept "pixelSamples" as well as "pbrt:pixelSamples" (Blender passes
    // whatever the add-on returns; USD render settings use the namespaced name).
    TfToken k = key;
    if (!TfStringStartsWith(key.GetString(), "pbrt:")) {
        TfToken ns("pbrt:" + key.GetString());
        for (auto &d : _settingDescriptors)
            if (d.key == ns)
                k = ns;
    }
    static const bool debug = HdPunkRay_HasEnv("DEBUG");
    if (debug)
        fprintf(stderr, "hdPunkRay: setting %s = %s\n", k.GetText(), TfStringify(value).c_str());
    // Settings that change what HdPunkRayMaterial::GetDesc returns, with their defaults.
    const bool energy = k == HdPunkRaySettingsTokens->energyConservation;
    const bool inDesc = energy || k == HdPunkRaySettingsTokens->materialPreview;
    const bool before = inDesc && GetSetting<bool>(k, energy);
    const bool layers = k == HdPunkRaySettingsTokens->layering;
    const std::string layering = layers ? GetSetting<std::string>(k, "exact") : std::string();
    const bool isDevice = k == HdPunkRaySettingsTokens->device;
    const std::string device = isDevice ? GetSetting<std::string>(k, "cpu") : std::string();
    HdRenderDelegate::SetRenderSetting(k, value);
    _HostFps(k, value);
    if (layers && layering != GetSetting<std::string>(k, "exact"))
        _renderParam->Edit();
    // (What fits the CPU may be too large for the GPU, HdPunkRayMaterial::GetDesc.)
    if (isDevice && device != GetSetting<std::string>(k, "cpu"))
        _renderParam->Edit();
    // Materials hold every version (HdPunkRayMaterial::GetDesc): write the scene again.
    if (inDesc && before != GetSetting<bool>(k, energy))
        _renderParam->Edit();
}

template <typename T>
T HdPunkRayRenderDelegate::GetSetting(TfToken const &key, T const &def) const
{
    VtValue v = GetRenderSetting(key);
    if (v.IsHolding<T>())
        return v.UncheckedGet<T>();
    if constexpr (std::is_same_v<T, int>) {
        if (v.IsHolding<int64_t>()) return (int)v.UncheckedGet<int64_t>();
        if (v.IsHolding<float>()) return (int)v.UncheckedGet<float>();
        if (v.IsHolding<double>()) return (int)v.UncheckedGet<double>();
        if (v.IsHolding<bool>()) return (int)v.UncheckedGet<bool>();
    }
    if constexpr (std::is_same_v<T, float>) {
        if (v.IsHolding<double>()) return (float)v.UncheckedGet<double>();
        if (v.IsHolding<int>()) return (float)v.UncheckedGet<int>();
        if (v.IsHolding<int64_t>()) return (float)v.UncheckedGet<int64_t>();
    }
    if constexpr (std::is_same_v<T, bool>) {
        if (v.IsHolding<int>()) return v.UncheckedGet<int>() != 0;
        if (v.IsHolding<int64_t>()) return v.UncheckedGet<int64_t>() != 0;
    }
    if constexpr (std::is_same_v<T, std::string>) {
        if (v.IsHolding<TfToken>()) return v.UncheckedGet<TfToken>().GetString();
        if (v.IsHolding<SdfAssetPath>()) return v.UncheckedGet<SdfAssetPath>().GetAssetPath();
        if (v.IsHolding<SdfPath>()) return v.UncheckedGet<SdfPath>().GetString();
    }
    return def;
}
// Used from the render pass too.
template bool HdPunkRayRenderDelegate::GetSetting<bool>(TfToken const &, bool const &) const;
template int HdPunkRayRenderDelegate::GetSetting<int>(TfToken const &, int const &) const;
template float HdPunkRayRenderDelegate::GetSetting<float>(TfToken const &, float const &) const;
template std::string HdPunkRayRenderDelegate::GetSetting<std::string>(TfToken const &,
                                                                   std::string const &) const;

int HdPunkRayRenderDelegate::GetSpp() const
{
    return std::max(1, GetSetting<int>(HdPunkRaySettingsTokens->pixelSamples, 256));
}

VtDictionary HdPunkRayRenderDelegate::GetRenderStats() const
{
    VtDictionary d;
    d["rendererName"] = std::string("Punk Ray (pbrt-v4 based)");
    // GPUPLAN L11.1: stage and progress from pbrt (--display-stats). Flat
    // keys for Houdini's generic stats panel (HUSD_RENDERSTATS_TOKENS); the
    // nested Karma-style ones are what UsdRenderers.json's statsdatapaths,
    // husk's verbose callback and husk.metadata read.
    const std::map<std::string, std::string> st = _session.Stats();
    auto stat = [&](const char *k) {
        auto it = st.find(k);
        return it == st.end() ? std::string() : it->second;
    };
    const bool finished = _session.IsFinished();
    const double elapsed = _session.ElapsedSeconds();
    std::string stage = stat("stage");
    double fraction = 0.0;
    if (finished) {
        fraction = 1.0;
        stage = _session.Failed() ? "Failed" : "Done";
    } else if (stage == "Rendering" || stage == "Camera change, world kept") {
        fraction = std::clamp(atof(stat("progress").c_str()), 0.0, 1.0);
        stage = "Rendering";
    } else if (stage.empty())
        stage = "Starting pbrt";
    d["percentDone"] = 100.0 * fraction;
    d["fractionDone"] = fraction;
    d["percent_complete"] = 100.0 * fraction;
    d["totalClockTime"] = elapsed;
    d["rendererStage"] = stage;
    d["render_stage_label"] = stage;
    VtDictionary times;
    times["wallclock"] = elapsed;
    d["system_time"] = times;
    size_t memNow = 0, memPeak = 0;
    if (_session.Memory(&memNow, &memPeak)) {
        d["totalMemory"] = int64_t(memNow);
        d["peakMemory"] = int64_t(memPeak);
        VtDictionary mem;
        mem["current"] = int64_t(memNow);
        mem["peak"] = int64_t(memPeak);
        d["system_memory"] = mem;
    }
    // PERFPLAN P5.3: seconds spent updating the guiding field.
    if (!stat("guiding_training_seconds").empty())
        d["guiding_training_seconds"] = atof(stat("guiding_training_seconds").c_str());
    const double ttfp = _session.TimeToFirstPixel();
    if (ttfp >= 0)
        d["time_to_first_pixel"] = ttfp;
    int spp = GetSpp();
    // GPUPLAN L16: a limited or resumed render reports what it reached.
    std::string limitsNote, pathsNote;
    if (finished && !_session.Failed()) {
        std::ifstream log(_session.LogFile());
        std::string line, resumed;
        while (std::getline(log, line)) {
            // PERFPLAN P14 (this frame's: a session's log goes on over its frames)
            if (!_recordPath.empty() &&
                TfStringStartsWith(line, "Punk Ray: path cache: " + _recordPath + ": "))
                pathsNote = line.substr(22);
            else if (TfStringStartsWith(line, "Punk Ray: limits: ")) {
                limitsNote = line.substr(18);
                spp = std::max(0, atoi(limitsNote.c_str()));
            } else if (TfStringStartsWith(line, "Punk Ray: resumed ") ||
                       line.find("Punk Ray: checkpoint ") != std::string::npos ||
                       TfStringStartsWith(line, "Punk Ray: no checkpoint"))
                resumed = line.substr(line.find("Punk Ray: ") + 10);
        }
        if (!limitsNote.empty()) {
            if (!resumed.empty())
                limitsNote += "; " + resumed;
            d["punkray_limits"] = limitsNote;
        }
        if (!pathsNote.empty())
            d["punkray_path_cache"] = pathsNote;
    }
    d["samples_per_pixel"] = spp;
    std::string progressNote;
    if (stage == "Rendering" && fraction > 0 && !finished) {
        double eta = elapsed / fraction - elapsed;
        // GPUPLAN L16: a time limit ends it sooner (roughly: a resumed render
        // has used part of it already).
        static const TfToken renderModeTok("renderMode");
        const float limit = GetSetting<std::string>(renderModeTok, "") == "batch"
                                ? GetSetting<float>(HdPunkRaySettingsTokens->timeLimit, 0.f) : 0.f;
        if (limit > 0)
            eta = std::max(0.0, std::min(eta, double(limit) - elapsed));
        progressNote = TfStringPrintf("%d/%d spp, %.0f s left",
                                      int(std::floor(fraction * spp)), spp, eta);
    } else if (finished && !_session.Failed())
        progressNote = TfStringPrintf("%d spp in %.1f s", spp, elapsed);
    if (!limitsNote.empty())
        progressNote = limitsNote;
    if (!pathsNote.empty())
        progressNote += "; path cache " + pathsNote;
    d["renderProgressAnnotation"] = progressNote;
    std::string device = _renderDevice;
    if (device == "gpu") {
        if (_gpuName.empty()) {
            // pbrt prints "GPU n: <name> (<arch>, ...), HIP" at start-up.
            std::ifstream log(_session.LogFile());
            std::string line;
            for (int i = 0; i < 20 && std::getline(log, line); ++i)
                if (line.rfind("GPU ", 0) == 0) {
                    _gpuName = line;
                    break;
                }
        }
        if (!_gpuName.empty())
            device += " (" + _gpuName + ")";
    }
    d["pbrt:device"] = device;
    {
        // GPUPLAN L11.2: for husk.metadata (UsdRenderers.json) and the EXR.
        std::lock_guard<std::mutex> lock(_statsMutex);
        if (_statsWidth > 0) {
            d["resolution"] = GfVec2i(_statsWidth, _statsHeight);
            // Near/far from the GL projection (perspective or orthographic).
            const GfMatrix4d &p = _statsProj;
            const bool ortho = std::fabs(p[3][3] - 1.0) < 1e-6;
            double nearClip, farClip;
            if (ortho) {
                nearClip = (p[3][2] + 1) / p[2][2];
                farClip = (p[3][2] - 1) / p[2][2];
            } else {
                nearClip = p[3][2] / (p[2][2] - 1);
                farClip = p[3][2] / (p[2][2] + 1);
            }
            d["camera_near_far"] = GfVec2d(nearClip, farClip);
            // Karma's conventions (what compositing tools reading Houdini EXRs
            // expect; checked against Karma in tests/diagnostics/exr_metadata.py):
            // camera space looks down +z (Hydra's GL view looks down -z), and
            // NDC depth is f/(f-n) z - f n/(f-n) (0 at near, 1 at far, over w = z).
            const GfMatrix4d flipZ(GfVec4d(1, 1, -1, 1));
            const GfMatrix4d worldToCamera = _statsView * flipZ;
            GfMatrix4d proj = flipZ * p;  // Karma camera space -> GL clip space
            const double range = farClip - nearClip;
            if (range > 0) {
                proj[0][2] = proj[1][2] = 0;
                proj[2][2] = ortho ? 1 / range : farClip / range;
                proj[3][2] = ortho ? -nearClip / range : -farClip * nearClip / range;
            }
            d["world_to_camera"] = worldToCamera;
            d["world_to_screen"] = worldToCamera * proj;
            d["engine"] = _statsEngine;
            d["render_settings"] = _statsSettings;
        }
    }
    d["renderer_version"] = std::string("Punk Ray " PUNKRAY_GIT_COMMIT ", pbrt-v4 + ") +
                            std::to_string(PUNKRAY_PBRT_PATCHES) + " patches";
    d["punkray_commit"] = std::string(PUNKRAY_GIT_COMMIT);
    {
        static const std::string host = [] {
            char h[256] = {0};
            gethostname(h, sizeof(h) - 1);
            return std::string(h);
        }();
        static const std::string cpu = [] {
            std::ifstream in("/proc/cpuinfo");
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("model name", 0) == 0) {
                    size_t c = line.find(':');
                    return c == std::string::npos ? std::string() : TfStringTrim(line.substr(c + 1));
                }
            return std::string();
        }();
        const char *user = getenv("USER");
        d["hostname"] = host;
        d["cpu_brand"] = cpu;
        d["username"] = std::string(user ? user : "");
    }
    std::string note = "Device: " + device;
    if (ttfp >= 0)
        note += TfStringPrintf("\nFirst pixel: %.2f s", ttfp);
    // GPUPLAN L11.3: pbrt's statistics table ("  Category" lines, then
    // "    Title    value" lines) as statistics.<category>.<title> = value text.
    const std::string statsText = stat("statistics");
    if (!statsText.empty()) {
        VtDictionary all, cat;
        std::string catName;
        for (const std::string &line : TfStringSplit(statsText, "\n")) {
            if (TfStringStartsWith(line, "    ")) {
                const std::string body = TfStringTrim(line);
                const size_t gap = body.find("  ");
                if (gap != std::string::npos && !catName.empty())
                    cat[body.substr(0, gap)] = TfStringTrim(body.substr(gap));
            } else if (TfStringStartsWith(line, "  ")) {
                if (!catName.empty())
                    all[catName] = cat;
                catName = TfStringTrim(line);
                cat = VtDictionary();
            }
        }
        if (!catName.empty())
            all[catName] = cat;
        std::lock_guard<std::mutex> lock(_statsMutex);
        if (all.count("Scene")) {
            _worldStatistics = all;
        } else if (!_worldStatistics.empty()) {
            // Camera-only render: scene-level entries from the world's render.
            for (const char *c : {"Scene", "Geometry", "BVH", "Memory"}) {
                auto w = _worldStatistics.find(c);
                if (w == _worldStatistics.end() || !w->second.IsHolding<VtDictionary>())
                    continue;
                VtDictionary merged = all.count(c) && all[c].IsHolding<VtDictionary>()
                                          ? all[c].UncheckedGet<VtDictionary>() : VtDictionary();
                for (auto const &kv : w->second.UncheckedGet<VtDictionary>())
                    if (!merged.count(kv.first) && kv.first != "Nodes visited")
                        merged[kv.first] = kv.second;
                all[c] = merged;
            }
            d["statistics_world_kept"] = true;
        }
        d["statistics"] = all;
    }
    // GPUPLAN L11.3: pbrt's warnings and errors join the delegate's problems.
    for (const std::string &line : TfStringSplit(stat("problems"), "\n"))
        if (!line.empty())
            HdPunkRay_Problem("pbrt " + line);
    size_t nProblems = 0;
    const std::vector<std::string> problems = HdPunkRay_Problems(&nProblems);
    d["problem_count"] = int(nProblems);
    if (nProblems > 0) {
        VtStringArray list;
        for (const std::string &p : problems)
            list.push_back(TfStringStartsWith(p, "hdPunkRay: ") ? p.substr(11) : p);
        d["problems"] = list;
        const std::string what = nProblems == 1 ? "1 problem" :
                                 std::to_string(nProblems) + " problems";
        d["rendererStage"] = stage + " (" + what + ", see console)";
        note += "\n" + what + ": " + list[0] + (nProblems > 1 ? " ..." : "");
    }
    d["renderStatsAnnotation"] = note;
    return d;
}

HdAovDescriptor HdPunkRayRenderDelegate::GetDefaultAovDescriptor(TfToken const &name) const
{
    if (name == HdAovTokens->color)
        return HdAovDescriptor(HdFormatFloat32Vec4, false, VtValue(GfVec4f(0, 0, 0, 1)));
    // Houdini's viewport composites the delegate image using its depth AOV and
    // draws nothing without one; selection uses the id AOVs. Depth is NDC z
    // mapped to [0, 1] (as hdEmbree and Storm), from pbrt's first-hit depth;
    // reversed in Houdini (see HdPunkRayRenderPass::_ToNdcDepth).
    if (name == HdAovTokens->depth)
        return HdAovDescriptor(HdFormatFloat32, false, VtValue(HdPunkRay_FarDepth()));
    if (name == HdAovTokens->primId || name == HdAovTokens->instanceId ||
        name == HdAovTokens->elementId)
        return HdAovDescriptor(HdFormatInt32, false, VtValue(-1));
    return HdAovDescriptor();
}

TfTokenVector HdPunkRayRenderDelegate::GetMaterialRenderContexts() const
{
    // Hydra takes the first context a material has. MaterialX ("mtlx"), then
    // Karma's ("kma": a Karma Material Builder's MaterialX graph, the pyro
    // shader's kma:volume), then the universal one (UsdPreviewSurface, which
    // a Karma Material Builder also writes as a simplified preview).
    // HdPunkRayMaterial also fetches each material with the universal context
    // first, for pbrt:materialPreview.
    if (HdPunkRay_PreviewContexts())
        return {TfToken(), TfToken("mtlx"), TfToken("kma")};
    return {TfToken("mtlx"), TfToken("kma"), TfToken()};
}

HdRenderPassSharedPtr HdPunkRayRenderDelegate::CreateRenderPass(HdRenderIndex *index,
                                                             HdRprimCollection const &collection)
{
    return std::make_shared<HdPunkRayRenderPass>(index, collection, this);
}

HdInstancer *HdPunkRayRenderDelegate::CreateInstancer(HdSceneDelegate *delegate, SdfPath const &id)
{
    return new HdPunkRayInstancer(delegate, id);
}

void HdPunkRayRenderDelegate::DestroyInstancer(HdInstancer *instancer) { delete instancer; }

HdRprim *HdPunkRayRenderDelegate::CreateRprim(TfToken const &typeId, SdfPath const &rprimId)
{
    if (typeId == HdPrimTypeTokens->mesh)
        return new HdPunkRayMesh(rprimId, this);
    if (typeId == HdPrimTypeTokens->basisCurves)
        return new HdPunkRayCurves(rprimId, this);
    if (typeId == HdPrimTypeTokens->points)
        return new HdPunkRayPoints(rprimId, this);
    if (typeId == TfToken("particleField"))  // GPUPLAN L5: Gaussian splats
        return new HdPunkRayParticleField(rprimId, this);
    if (typeId == HdPunkRayProcedural::PrimType())  // PERFPLAN P12
        return new HdPunkRayProcedural(rprimId, this);
    if (typeId == HdPrimTypeTokens->volume)
        return new HdPunkRayVolume(rprimId, this);
    if (typeId == HdPrimTypeTokens->sphere || typeId == HdPrimTypeTokens->cylinder ||
        typeId == HdPrimTypeTokens->cone || typeId == HdPrimTypeTokens->capsule)
        return new HdPunkRayImplicit(typeId, rprimId, this);
    return nullptr;
}

void HdPunkRayRenderDelegate::DestroyRprim(HdRprim *rPrim)
{
    _renderParam->Edit();
    delete rPrim;
}

HdSprim *HdPunkRayRenderDelegate::CreateSprim(TfToken const &typeId, SdfPath const &sprimId)
{
    if (typeId == HdPrimTypeTokens->camera)
        return new HdPunkRayCamera(sprimId);
    if (typeId == HdPrimTypeTokens->material)
        return new HdPunkRayMaterial(sprimId, this);
    if (std::find(_supportedSprims.begin(), _supportedSprims.end(), typeId) !=
        _supportedSprims.end())
        return new HdPunkRayLight(sprimId, typeId, this);
    return nullptr;
}

HdSprim *HdPunkRayRenderDelegate::CreateFallbackSprim(TfToken const &typeId)
{
    return CreateSprim(typeId, SdfPath::EmptyPath());
}

void HdPunkRayRenderDelegate::DestroySprim(HdSprim *sPrim)
{
    _renderParam->Edit();
    delete sPrim;
}

HdBprim *HdPunkRayRenderDelegate::CreateBprim(TfToken const &typeId, SdfPath const &bprimId)
{
    if (typeId == HdPrimTypeTokens->renderBuffer)
        return new HdPunkRayRenderBuffer(bprimId);
    if (typeId == _fieldTokens->openvdbAsset || typeId == _fieldTokens->houdiniFieldAsset)
        return new HdPunkRayField(bprimId);
    return nullptr;
}

HdBprim *HdPunkRayRenderDelegate::CreateFallbackBprim(TfToken const &typeId)
{
    return CreateBprim(typeId, SdfPath::EmptyPath());
}

void HdPunkRayRenderDelegate::DestroyBprim(HdBprim *bPrim) { delete bPrim; }

void HdPunkRayRenderDelegate::Register(HdPunkRayGeom *g)
{
    std::lock_guard<std::mutex> l(_registryMutex);
    _geoms.insert(g);
}
void HdPunkRayRenderDelegate::Unregister(HdPunkRayGeom *g)
{
    std::lock_guard<std::mutex> l(_registryMutex);
    _geoms.erase(g);
}
void HdPunkRayRenderDelegate::Register(HdPunkRayLight *l)
{
    if (l->GetId().IsEmpty())
        return;  // fallback prim
    std::lock_guard<std::mutex> g(_registryMutex);
    _lights.insert(l);
}
void HdPunkRayRenderDelegate::Unregister(HdPunkRayLight *l)
{
    std::lock_guard<std::mutex> g(_registryMutex);
    _lights.erase(l);
}

std::string HdPunkRayRenderDelegate::NewTempPath(const std::string &stem, const std::string &ext)
{
    return _tempDir + "/" + stem + "_" + std::to_string(++_tempCounter) + ext;
}

// An executable in dir: name, else its pre-rename name (warned about once, for
// one release, so an old install dir still renders); "" when neither exists.
static std::string _FindTool(const std::filesystem::path &dir, const char *name,
                             const char *oldName)
{
    if (access((dir / name).c_str(), X_OK) == 0)
        return (dir / name).string();
    if (oldName && access((dir / oldName).c_str(), X_OK) == 0) {
        static std::mutex mutex;
        static std::set<std::string> warned;
        std::lock_guard<std::mutex> lock(mutex);
        if (warned.insert(oldName).second)
            PUNKRAY_WARN("Punk Ray: using %s, the pre-rename name of %s; reinstall to get %s",
                    (dir / oldName).c_str(), name, name);
        return (dir / oldName).string();
    }
    return {};
}

std::string HdPunkRayRenderDelegate::_PbrtExecutable() const
{
    std::string exe = GetSetting<std::string>(HdPunkRaySettingsTokens->pbrtExecutable, "");
    if (!exe.empty())
        return exe;
    exe = HdPunkRay_Getenv("EXECUTABLE", {}, "PBRT_EXECUTABLE");
    if (!exe.empty())
        return exe;
    Dl_info info;
    if (dladdr((void *)&HdPunkRay_Quote, &info) && info.dli_fname) {
        std::filesystem::path dir = std::filesystem::path(info.dli_fname).parent_path();
        for (auto d : {dir, dir / ".." / "bin"})
            if (std::string exe = _FindTool(d, "punkray", "pbrt"); !exe.empty())
                return exe;
    }
    return "/usr/local/bin/punkray";
}

static bool _RunTool(const std::vector<std::string> &args, const std::string &logFile)
{
    std::vector<char *> argv;
    for (auto &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<std::string> envs;
    for (char **e = environ; e && *e; ++e)
        if (strncmp(*e, "LD_LIBRARY_PATH=", 16) && strncmp(*e, "LD_PRELOAD=", 11))
            envs.emplace_back(*e);
    envs.push_back("PBRT_PARENT_PID=" + std::to_string(getpid()));  // ends with this process
    std::vector<char *> envp;
    for (auto &e : envs)
        envp.push_back(const_cast<char *>(e.c_str()));
    envp.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, logFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int rc = posix_spawn(&pid, args[0].c_str(), &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return false;
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// The folder of converted images ("" without one: PUNKRAY_CONVERTED_IMAGES,
// GetConvertedImage).
static const std::string &_ConvertedDir()
{
    static const std::string dir = [] {
        std::string d = HdPunkRay_Getenv("CONVERTED_IMAGES");
        if (d.empty()) {
            const char *xdg = getenv("XDG_CACHE_HOME");
            const char *home = getenv("HOME");
            d = xdg && *xdg ? std::string(xdg) + "/punkray/converted"
                : home && *home ? std::string(home) + "/.cache/punkray/converted"
                                : std::string();
        }
        std::error_code ec;
        if (!d.empty())
            std::filesystem::create_directories(d, ec);
        return d;
    }();
    return dir;
}

static std::string _PathHash(const std::string &path)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : path)
        h = (h ^ c) * 1099511628211ull;
    char hash[32];
    snprintf(hash, sizeof(hash), "%016llx", (unsigned long long)h);
    return hash;
}

std::string HdPunkRayRenderDelegate::GetEquiAreaTexture(const std::string &latlong)
{
    struct stat st;
    if (stat(latlong.c_str(), &st) != 0)
        return {};
    std::string ext = TfStringToLower(TfGetExtension(latlong));
    if (ext != "exr" && ext != "hdr" && ext != "pfm" && ext != "png")
        return {};
    std::string key = latlong + "@" + std::to_string((long long)st.st_mtime);
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _equiAreaCache.find(key);
    if (it != _equiAreaCache.end())
        return it->second;
    // Kept with the converted images: an 8k sky takes minutes of CPU time, and
    // every new process needs it. The source's time is in the name, so an edited
    // file gets another one (a kept world must see the change).
    std::string out;
    if (const std::string &dir = _ConvertedDir();
        !dir.empty() && access(dir.c_str(), W_OK) == 0) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const std::string stem = _PathHash(fs::absolute(latlong, ec).lexically_normal().string());
        char time[40];
        snprintf(time, sizeof(time), "-%llx.%lx-%llx.equiarea.exr", (long long)st.st_mtim.tv_sec,
                 (long)st.st_mtim.tv_nsec, (long long)st.st_size);
        out = dir + "/" + stem + time;
        if (access(out.c_str(), R_OK) != 0) {
            // This file's older versions go (after a week: another process may
            // still read one).
            for (auto &e : fs::directory_iterator(dir, ec)) {
                std::error_code ec2;
                const auto t = fs::last_write_time(e.path(), ec2);
                if (!ec2 && TfStringStartsWith(e.path().filename().string(), stem + "-") &&
                    t < fs::file_time_type::clock::now() - std::chrono::hours(24 * 7))
                    fs::remove(e.path(), ec2);
            }
            if (!_MakeEquiArea(latlong, out))
                out.clear();
        }
    }
    if (out.empty()) {
        out = NewTempPath("env", ".exr");
        if (!_MakeEquiArea(latlong, out))
            out.clear();
    }
    _equiAreaCache[key] = out;
    return out;
}

bool HdPunkRayRenderDelegate::_MakeEquiArea(const std::string &latlong, const std::string &out)
{
    std::string imgtool =
        _FindTool(std::filesystem::path(_PbrtExecutable()).parent_path(), "punkray-imgtool",
                  "imgtool");
    // Through a temporary file, so `out` is replaced in one step.
    const std::string tmp = out + ".tmp" + std::to_string(getpid()) + ".exr";
    bool ok = _RunTool({imgtool, "makeequiarea", latlong, "--outfile", tmp},
                       NewTempPath("imgtool", ".log")) &&
              rename(tmp.c_str(), out.c_str()) == 0;
    if (!ok) {
        unlink(tmp.c_str());
        PUNKRAY_WARN("hdPunkRay: imgtool makeequiarea failed for %s", latlong.c_str());
    }
    return ok;
}

int HdPunkRayRenderDelegate::LinkBit(TfToken const &collection)
{
    if (collection.IsEmpty())
        return -1;
    std::lock_guard<std::mutex> l(_linkMutex);
    auto it = _linkBits.find(collection);
    if (it != _linkBits.end())
        return it->second;
    if (_linkBits.size() >= 64) {
        PUNKRAY_WARN("hdPunkRay: more than 64 light-linking collections; %s is ignored",
                collection.GetText());
        return -1;
    }
    const int bit = int(_linkBits.size());
    _linkBits.emplace(collection, bit);
    ++linkVersion;  // SCENEAPI step 13: geoms' cached text is stale
    return bit;
}

std::string HdPunkRayRenderDelegate::LinkParam(VtArray<TfToken> const &categories)
{
    std::lock_guard<std::mutex> l(_linkMutex);
    if (_linkBits.empty())
        return {};
    std::string s = " \"integer punkraylinks\" [";
    bool any = false;
    for (TfToken const &c : categories) {
        auto it = _linkBits.find(c);
        if (it != _linkBits.end()) {
            s += " " + std::to_string(it->second);
            any = true;
        }
    }
    return s + (any ? " ]" : " -1 ]");  // -1: in no collection
}

std::string HdPunkRayRenderDelegate::GetIESTable(const std::string &ies, float angleScale,
                                              bool normalize)
{
    struct stat st;
    if (stat(ies.c_str(), &st) != 0) {
        PUNKRAY_WARN("hdPunkRay: IES file not found: %s", ies.c_str());
        return {};
    }
    const std::string key = ies + "@" + std::to_string((long long)st.st_mtime) + "@" +
                            TfStringify(angleScale) + "@" + (normalize ? "1" : "0");
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _iesCache.find(key);
    if (it != _iesCache.end())
        return it->second;
    std::string out = NewTempPath("ies", ".pfm");
    if (!HdPunkRay_WriteIESTable(ies, angleScale, normalize, out)) {
        PUNKRAY_WARN("hdPunkRay: could not read IES profile %s", ies.c_str());
        out.clear();
    }
    _iesCache[key] = out;
    return out;
}

std::string HdPunkRayRenderDelegate::GetPointFile(const std::string &file,
                                                 const std::string &pattrib,
                                                 const std::string &radattrib,
                                                 const std::string &attrib)
{
    struct stat st;
    if (stat(file.c_str(), &st) != 0) {
        PUNKRAY_WARN("hdPunkRay: point file not found: %s", file.c_str());
        return {};
    }
#ifdef PUNKRAY_HOUDINI
    const std::string key = file + "@" + std::to_string((long long)st.st_mtime) + "@" +
                            pattrib + "@" + radattrib + "@" + attrib;
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _pointFileCache.find(key);
    if (it != _pointFileCache.end())
        return it->second;
    std::string out = NewTempPath("points", ".prp"), warning, error;
    if (!::HdPunkRay_HoudiniPointFile(file, out, pattrib, radattrib, attrib, &warning,
                                      &error)) {
        PUNKRAY_WARN("hdPunkRay: Point Read: %s", error.c_str());
        out.clear();
    } else if (!warning.empty())
        PUNKRAY_WARN("hdPunkRay: Point Read: %s", warning.c_str());
    _pointFileCache[key] = out;
    return out;
#else
    PUNKRAY_WARN("hdPunkRay: Point Read (%s) needs Houdini to read point files",
                 file.c_str());
    return {};
#endif
}

bool HdPunkRayRenderDelegate::_CookHoudiniImage(const std::string &opPath, _HoudiniImage &img)
{
#ifdef PUNKRAY_HOUDINI
    if (img.file.empty())
        img.file = NewTempPath("cop", ".pfm");
    struct Ctx {
        _HoudiniImage *img;
        std::string tmp;
    } ctx{&img, {}};
    // Written next to the file and renamed over it: a pbrt still starting
    // never sees half an image.
    auto writeTo = [](void *c, const std::string &version) -> std::string {
        Ctx &x = *static_cast<Ctx *>(c);
        if (x.img->ok && x.img->version == version)
            return {};  // unchanged
        x.tmp = x.img->file + ".tmp";
        return x.tmp;
    };
    std::string version, error;
    int opid = -1;
    const bool ok = ::HdPunkRay_HoudiniImage(opPath, &version, writeTo, &ctx, &opid, &error);
    img.opid = opid;
    img.nodeVersion = ::HdPunkRay_HoudiniImageVersion(opid);
    if (ok && !ctx.tmp.empty() && rename(ctx.tmp.c_str(), img.file.c_str()) != 0) {
        error = "could not rename " + ctx.tmp;
        unlink(ctx.tmp.c_str());
        img.ok = false;
    } else {
        img.ok = ok;
        // The file keeps its name: the scene must change too, or a persistent
        // pbrt (L4 B) would keep the world with the old image.
        if (ok && !ctx.tmp.empty())
            ++_fileEpoch;
    }
    if (!img.ok) {
        PUNKRAY_WARN("hdPunkRay: Houdini image %s: %s", opPath.c_str(), error.c_str());
        img.version.clear();
        return false;
    }
    if (img.version != version && !img.equiArea.empty() &&
        !_MakeEquiArea(img.file, img.equiArea))
        img.equiArea.clear();
    img.version = version;
    return true;
#else
    (void)img;
    PUNKRAY_WARN("hdPunkRay: op: images (%s) need Houdini", opPath.c_str());
    return false;
#endif
}

std::string HdPunkRayRenderDelegate::GetHoudiniImage(const std::string &opPath)
{
    std::lock_guard<std::mutex> l(_texMutex);
    _HoudiniImage &img = _houdiniImages[opPath];
    return _CookHoudiniImage(opPath, img) ? img.file : std::string();
}

// PERFPLAN P2: images pbrt can't read, converted once into
// $XDG_CACHE_HOME (or ~/.cache)/punkray/converted (PUNKRAY_CONVERTED_IMAGES: another
// dir), named by a hash of the source path; a file is converted again when its
// source is newer. pbrt then makes its tile files from the converted image.
std::string HdPunkRayRenderDelegate::GetConvertedImage(const std::string &file)
{
#ifdef PUNKRAY_HOUDINI
    std::lock_guard<std::mutex> l(_convertMutex);
    namespace fs = std::filesystem;
    const std::string &dir = _ConvertedDir();
    if (dir.empty())
        return {};
    std::error_code ec;
    const std::string abs = fs::absolute(file, ec).lexically_normal().string();
    const std::string hash = _PathHash(abs);

    // (tile text, source) pairs; one pair with empty text for a plain file.
    std::vector<std::pair<std::string, std::string>> sources;
    const char *token = HdPunkRay_TileToken(abs);
    if (token)
        sources = HdPunkRay_ListTiles(abs);
    else
        sources.emplace_back("", abs);
    if (sources.empty() || !fs::exists(sources[0].second))
        return {};
    const std::string kind = HdPunkRay_HoudiniImageKind(sources[0].second);
    if (kind.empty()) {
        PUNKRAY_WARN("hdPunkRay: texture %s: Houdini can't read it; using the input's value",
                     file.c_str());
        return {};
    }
    auto out = [&](const std::string &tile) {
        return dir + "/" + hash + (tile.empty() ? "" : "." + tile) + "." + kind;
    };
    for (const auto &[tile, src] : sources) {
        const std::string dst = out(tile);
        if (fs::exists(dst, ec) && fs::last_write_time(dst, ec) >= fs::last_write_time(src, ec))
            continue;
        const std::string tmp = dir + "/" + hash + (tile.empty() ? "" : "." + tile) + ".tmp" +
                                std::to_string(getpid()) + "." + kind;
        if (!HdPunkRay_HoudiniConvertImage(src, tmp) || rename(tmp.c_str(), dst.c_str()) != 0) {
            unlink(tmp.c_str());
            PUNKRAY_WARN("hdPunkRay: texture %s: couldn't convert it; using the input's value",
                         src.c_str());
            return {};
        }
    }
    if (!token)
        return out("");
    // The set as a pattern again (Houdini's %(UDIM)d as <UDIM>).
    const std::string t = std::string(token) == "<UVTILE>" ? "<UVTILE>" : "<UDIM>";
    return dir + "/" + hash + "." + t + "." + kind;
#else
    (void)file;
    return {};
#endif
}

std::string HdPunkRayRenderDelegate::GetHoudiniEquiArea(const std::string &opPath)
{
    std::lock_guard<std::mutex> l(_texMutex);
    _HoudiniImage &img = _houdiniImages[opPath];
    if (!_CookHoudiniImage(opPath, img))
        return {};
    if (img.equiArea.empty()) {
        std::string out = NewTempPath("env", ".exr");
        if (_MakeEquiArea(img.file, out))
            img.equiArea = out;
    }
    return img.equiArea;
}

void HdPunkRayRenderDelegate::PollHoudiniImages()
{
#ifdef PUNKRAY_HOUDINI
    bool changed = false;
    {
        std::lock_guard<std::mutex> l(_texMutex);
        if (_houdiniImages.empty())
            return;
        const auto now = std::chrono::steady_clock::now();
        if (now - _lastHoudiniPoll < std::chrono::milliseconds(250))
            return;
        _lastHoudiniPoll = now;
        static const bool debug = HdPunkRay_HasEnv("DEBUG");
        for (auto &kv : _houdiniImages) {
            _HoudiniImage &img = kv.second;
            if (img.opid < 0 || ::HdPunkRay_HoudiniImageVersion(img.opid) == img.nodeVersion)
                continue;
            const std::string before = img.version;
            _CookHoudiniImage(kv.first, img);
            if (debug)
                fprintf(stderr, "hdPunkRay: op: image %s changed (%s -> %s)\n", kv.first.c_str(),
                        before.c_str(), img.version.c_str());
            changed |= img.version != before;
        }
    }
    if (changed && _renderParam)
        _renderParam->Edit();  // the render pass restarts pbrt with the new files
#endif
}

HdPunkRayWorkingSpace HdPunkRayWorkingSpace::FromSetting(std::string const &name)
{
    HdPunkRayWorkingSpace ws;
    const std::string n = TfStringToLower(name);
    if (n == "lin_rec709" || n == "lin_srgb" || n == "srgb" || n == "rec709") {
        ws.pbrtName = "srgb";
        ws.aces = false;
    } else if (!n.empty() && n != "acescg" && n != "lin_ap1") {
        PUNKRAY_WARN("hdPunkRay: pbrt:workingSpace \"%s\" unknown (acescg or lin_rec709); using "
                "ACEScg", name.c_str());
    }
    return ws;
}

GfVec3f HdPunkRayWorkingSpace::FromRec709(GfVec3f const &c) const
{
    if (!aces)
        return c;
    // Linear Rec.709 -> ACEScg with Bradford adaptation D65 -> ACES white
    // (OCIO's conversion; Karma's color temperature under an ACES config).
    return GfVec3f(0.6130974f * c[0] + 0.3395231f * c[1] + 0.0473795f * c[2],
                   0.0701937f * c[0] + 0.9163539f * c[1] + 0.0134524f * c[2],
                   0.0206156f * c[0] + 0.1095698f * c[1] + 0.8698146f * c[2]);
}

GfVec3f HdPunkRayWorkingSpace::Luminance() const
{
    return aces ? GfVec3f(0.2722287f, 0.6740818f, 0.0536895f)
                : GfVec3f(0.2126390f, 0.7151687f, 0.0721923f);
}

float HdPunkRayWorkingSpace::Luminance(GfVec3f const &c) const { return GfDot(Luminance(), c); }

HdPunkRayWorkingSpace HdPunkRayRenderDelegate::GetWorkingSpace() const
{
    return HdPunkRayWorkingSpace::FromSetting(
        GetSetting<std::string>(HdPunkRaySettingsTokens->workingSpace, "acescg"));
}

std::string HdPunkRayRenderDelegate::GetVolumeQuantize() const
{
    const std::string q =
        GetSetting<std::string>(
            HdPunkRaySettingsTokens->volumeQuantize, "off");
    if (q == "fp16")
        return q;
    if (q == "fpn") {
        const float tol = GetSetting<float>(
            HdPunkRaySettingsTokens->volumeQuantizeTolerance, 0.005f);
        char b[64];
        snprintf(b, sizeof(b), "fpn:%.6g", tol > 0 ? tol : 0.005f);
        return b;
    }
    if (q != "off" && !q.empty()) {
        static std::once_flag warned;
        std::call_once(warned, [&] {
            PUNKRAY_WARN("hdPunkRay: pbrt:volumeQuantize \"%s\" isn't off, fp16 or fpn: off.",
                         q.c_str());
        });
    }
    return std::string();
}

bool HdPunkRayRenderDelegate::GetNanoVDB(const std::string &vdb, const std::string &densityGrid,
                                      const std::string &temperatureGrid,
                                      const std::string &sizeGrid,
                                      const std::string &quantize, const std::string &velocity,
                                      std::string *nvdb, GfRange3d *bbox)
{
    struct stat st;
    if (stat(vdb.c_str(), &st) != 0) {
        PUNKRAY_WARN("hdPunkRay: volume file not found: %s", vdb.c_str());
        return false;
    }
    const std::string key = vdb + "@" + std::to_string((long long)st.st_mtime) + "@" +
                            densityGrid + "@" + temperatureGrid + "@" + sizeGrid + "@" + quantize + "@" + velocity;
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _nanoVdbCache.find(key);
    if (it == _nanoVdbCache.end()) {
        std::string tool = _FindTool(std::filesystem::path(_PbrtExecutable()).parent_path(),
                                     "punkray_vdb2nvdb", "hdpbrt_vdb2nvdb");
        std::string out = NewTempPath("volume", ".nvdb");
        std::vector<std::string> args = {tool};
        if (!quantize.empty()) {
            args.push_back("--quantize");
            args.push_back(quantize);
        }
        if (!velocity.empty()) {
            const size_t b = velocity.rfind(' '), a = velocity.rfind(' ', b - 1);
            args.insert(args.end(), {"--velocity", velocity.substr(0, a),
                                     velocity.substr(a + 1, b - a - 1), velocity.substr(b + 1)});
        }
        args.insert(args.end(), {vdb, out, densityGrid});
        if (!temperatureGrid.empty() || !sizeGrid.empty())
            args.push_back(temperatureGrid);
        if (!sizeGrid.empty())
            args.push_back(sizeGrid);
        GfRange3d range;
        bool nothing = false;  // (an empty grid: no spray in this frame)
        bool ok = _RunTool(args, NewTempPath("vdb2nvdb", ".log"));
        // PERFPLAN P6a.2: quantization is lossy; say by how much.
        if (ok && !quantize.empty())
            if (FILE *f = fopen((out + ".stats").c_str(), "r")) {
                char name[256], kind[16];
                unsigned long long floatBytes, bytes;
                double maxAbs, maxRel, rms;
                while (fscanf(f, "%255s %15s %llu %llu %lf %lf %lf", name, kind, &floatBytes,
                              &bytes, &maxAbs, &maxRel, &rms) == 7)
                    fprintf(stderr,
                            "hdPunkRay: %s \"%s\" as %s: %.1f -> %.1f MB, max error %.3g "
                            "(%.3g%% of range), rms %.3g%% of range\n",
                            vdb.c_str(), name, kind, floatBytes / 1048576.0, bytes / 1048576.0,
                            maxAbs, 100 * maxRel, 100 * rms);
                fclose(f);
            }
        if (ok) {
            ok = false;
            if (FILE *f = fopen((out + ".bbox").c_str(), "r")) {
                double v[6];
                if (fscanf(f, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4],
                           &v[5]) == 6) {
                    range = GfRange3d(GfVec3d(v[0], v[1], v[2]), GfVec3d(v[3], v[4], v[5]));
                    ok = !range.IsEmpty();
                    nothing = !ok;
                }
                fclose(f);
            }
        }
        if (!ok) {
            if (!nothing)
                PUNKRAY_WARN("hdPunkRay: converting grid \"%s\" of %s to NanoVDB failed (%s)",
                    densityGrid.c_str(), vdb.c_str(), tool.c_str());
            out.clear();
        }
        it = _nanoVdbCache.emplace(key, std::make_pair(out, range)).first;
    }
    *nvdb = it->second.first;
    *bbox = it->second.second;
    return !nvdb->empty();
}

std::string HdPunkRayRenderDelegate::GetVolumeGrid(const std::string &vdb,
                                                  const std::string &grid)
{
    struct stat st;
    if (stat(vdb.c_str(), &st) != 0) {
        PUNKRAY_WARN("hdPunkRay: VDB Sample: file not found: %s", vdb.c_str());
        return {};
    }
    const std::string key =
        "grid@" + vdb + "@" + std::to_string((long long)st.st_mtime) + "@" + grid;
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _nanoVdbCache.find(key);
    if (it == _nanoVdbCache.end()) {
        std::string tool = _FindTool(std::filesystem::path(_PbrtExecutable()).parent_path(),
                                     "punkray_vdb2nvdb", "hdpbrt_vdb2nvdb");
        std::string out = NewTempPath("grid", ".nvdb");
        const std::string log = NewTempPath("vdb2nvdb", ".log");
        if (!_RunTool({tool, "--grid", vdb, out, grid}, log)) {
            std::string why;
            if (FILE *f = fopen(log.c_str(), "r")) {
                char buf[512];
                if (fgets(buf, sizeof(buf), f))
                    why = TfStringTrim(buf);
                fclose(f);
            }
            PUNKRAY_WARN("hdPunkRay: VDB Sample: grid \"%s\" of %s: %s", grid.c_str(),
                         vdb.c_str(), why.empty() ? "conversion failed" : why.c_str());
            out.clear();
        }
        it = _nanoVdbCache.emplace(key, std::make_pair(out, GfRange3d())).first;
    }
    return it->second.first;
}

std::string HdPunkRayRenderDelegate::GetPointGrid(const std::string &vdb, const std::string &grid,
                                                  const std::string &attrib,
                                                  const std::string &radattrib)
{
    struct stat st;
    if (stat(vdb.c_str(), &st) != 0) {
        PUNKRAY_WARN("hdPunkRay: VDB Sample: file not found: %s", vdb.c_str());
        return {};
    }
    const std::string key = "points@" + vdb + "@" + std::to_string((long long)st.st_mtime) +
                            "@" + grid + "@" + attrib + "@" + radattrib;
    std::lock_guard<std::mutex> l(_texMutex);
    auto it = _nanoVdbCache.find(key);
    if (it == _nanoVdbCache.end()) {
        std::string tool = _FindTool(std::filesystem::path(_PbrtExecutable()).parent_path(),
                                     "punkray_vdb2nvdb", "hdpbrt_vdb2nvdb");
        std::string out = NewTempPath("points", ".nvdb");
        const std::string log = NewTempPath("vdb2nvdb", ".log");
        if (!_RunTool({tool, "--points", vdb, out, grid, attrib, radattrib}, log)) {
            std::string why;
            if (FILE *f = fopen(log.c_str(), "r")) {
                char buf[512];
                if (fgets(buf, sizeof(buf), f))
                    why = TfStringTrim(buf);
                fclose(f);
            }
            PUNKRAY_WARN("hdPunkRay: VDB Sample: points of %s: %s", vdb.c_str(),
                         why.empty() ? "conversion failed" : why.c_str());
            out.clear();
        }
        it = _nanoVdbCache.emplace(key, std::make_pair(out, GfRange3d())).first;
    }
    return it->second.first;
}

// GPUPLAN L10: the Camera statement for a texture bake, from the settings the
// Karma Bake LOP writes on its RenderSettings prim (husk hands them over as
// render settings); "" when not baking or the bake mesh can't be used.
std::string HdPunkRayRenderDelegate::_BakeCamera(HdRenderIndex *index) const
{
    static const TfToken modeTok("karma:global:bake_mode"), lowTok("karma:global:bake_low"),
        udimTok("karma:global:bake_udim"), uvTok("karma:global:bake_uv");
    const std::string mode = GetSetting<std::string>(modeTok, "");
    if (mode.empty() || !index)
        return {};
    // GPUPLAN L10.3: "trace" finds the high meshes (everything visible: the
    // LOP hides the low and cage meshes with karma:object:rendervisibility "")
    // along the low mesh's normals.
    const bool trace = mode == "trace";
    if (mode != "single" && !trace)
        PUNKRAY_WARN("Texture baking: bake mode \"%s\" isn't supported yet; baking the low "
                     "res mesh itself (\"single\")", mode.c_str());
    // The prim itself, or the first mesh under it (as Karma's baker looks for
    // uvs on the children).
    auto findMesh = [&](std::string const &path) -> HdPunkRayGeom const * {
        if (!SdfPath::IsValidPathString(path))
            return nullptr;
        const SdfPath root(path);
        for (SdfPath const &id : index->GetRprimIds()) {
            if (!id.HasPrefix(root))
                continue;
            auto const *g = dynamic_cast<HdPunkRayGeom const *>(index->GetRprim(id));
            if (g && !g->BakePly(nullptr).empty())
                return g;
        }
        return nullptr;
    };
    const std::string low = GetSetting<std::string>(lowTok, "");
    HdPunkRayGeom const *geom = findMesh(low);
    if (!geom) {
        PUNKRAY_WARN("Texture baking: no mesh at \"%s\" (the bake's Low Res Mesh)", low.c_str());
        return {};
    }
    bool hasUV = false;
    const std::string ply = geom->BakePly(&hasUV);
    if (!hasUV) {
        PUNKRAY_WARN("Texture baking: \"%s\" has no uvs", low.c_str());
        return {};
    }
    const std::string uvName = GetSetting<std::string>(uvTok, "st");
    if (!uvName.empty() && uvName != "st" && uvName != "uv")
        PUNKRAY_WARN("Texture baking: UV primvar \"%s\" isn't supported yet; using the mesh's "
                     "st/uv", uvName.c_str());
    if (geom->IsInstanced())
        PUNKRAY_WARN("Texture baking: \"%s\" is instanced; baking the prototype in place",
                     low.c_str());
    const int udim = GetSetting<int>(udimTok, 1001);
    std::ostringstream c;
    c << "Camera \"punkraybake\" \"string filename\" " << HdPunkRay_Quote(ply)
      << " \"integer udim\" " << (udim >= 1001 && udim <= 9999 ? udim : 1001)
      << " \"float meshxform\" " << HdPunkRay_Matrix(geom->WorldXformAt(0.f));
    if (trace) {
        static const TfToken biasTok("karma:global:bake_trace_bias"),
            biasOptTok("karma:global:bake_trace_bias_opt"), maxTok("karma:global:bake_trace_max"),
            maxOptTok("karma:global:bake_trace_max_opt"), cageTok("karma:global:bake_cage"),
            highTok("karma:global:bake_high");
        for (TfToken const *opt : {&biasOptTok, &maxOptTok}) {
            const std::string o = GetSetting<std::string>(*opt, "global");
            if (!o.empty() && o != "global")
                PUNKRAY_WARN("Texture baking: %s \"%s\" isn't supported yet; using the global "
                             "value", opt->GetText(), o.c_str());
        }
        // A cage: rays along the line from its matching point (same faces)
        // through the low point (Karma's "cagetopology").
        static const TfToken cageModeTok("karma:global:bake_cagemode");
        const std::string cagePath = GetSetting<std::string>(cageTok, "");
        if (!cagePath.empty()) {
            const std::string cageMode = GetSetting<std::string>(cageModeTok, "cagetopology");
            if (cageMode != "cagetopology" && !cageMode.empty())
                PUNKRAY_WARN("Texture baking: cage mode \"%s\" isn't supported yet; matching "
                             "the cage by topology", cageMode.c_str());
            if (HdPunkRayGeom const *cg = findMesh(cagePath))
                c << " \"string cagefilename\" " << HdPunkRay_Quote(cg->BakePly(nullptr))
                  << " \"float cagexform\" " << HdPunkRay_Matrix(cg->WorldXformAt(0.f));
            else
                PUNKRAY_WARN("Texture baking: no cage mesh at \"%s\"; tracing along the low "
                             "res mesh's normals", cagePath.c_str());
        }
        if (!GetSetting<std::string>(highTok, "").empty())
            PUNKRAY_WARN("Texture baking: the High Res Mesh list isn't supported yet; every "
                         "visible mesh is traced");
        char t[128];
        snprintf(t, sizeof(t), " \"string mode\" \"trace\" \"float bias\" %.9g \"float tracemax\" %.9g",
                 std::max(1e-6f, GetSetting<float>(biasTok, 1e-3f)),
                 GetSetting<float>(maxTok, 1e17f));
        c << t;
    }
    return c.str();
}

bool HdPunkRayRenderDelegate::StartRender(HdRenderIndex *index, const GfMatrix4d &view,
                                       const GfMatrix4d &proj, int width, int height,
                                       TfTokenVector const &renderTags,
                                       HdPunkRayLens const &lens, const GfMatrix4d *viewClose,
                                       float exposureScale,
                                       const std::vector<std::string> &aovs)
{
    if (width <= 0 || height <= 0 || _tempDir.empty())
        return false;
    punkray::TimingMark();
    _session.Stop();
    punkray::TimingNote("stopped");

    const int n = ++_renderCount;
    const std::string sceneFile = _tempDir + "/scene_" + std::to_string(n) + ".pbrt";
    const std::string pfm = _tempDir + "/render_" + std::to_string(n) + ".pfm";
    const std::string log = _tempDir + "/pbrt.log";
    // Previous render's files are no longer in use.
    if (n > 1) {
        unlink((_tempDir + "/scene_" + std::to_string(n - 1) + ".pbrt").c_str());
        unlink((_tempDir + "/render_" + std::to_string(n - 1) + ".pfm").c_str());
    }

    // Lights, written once here so the Film knows whether the background is
    // an environment (dome, or the fallback white one) or empty. With an
    // empty background pbrt sends coverage as alpha, so the host's viewport
    // background shows through.
    // SCENEAPI step 13: the world goes to pbrt as per-prim chunks (each
    // sent only when its text changed: punkray::ChunkScene), through the scene
    // API. PUNKRAY_CHUNKS=0 sends the whole text (TextScene) as before; so
    // does PUNKRAY_WORLD_IN_PLACE=0 (a changed world starts a new process).
    const bool sceneApi = HdPunkRay_Getenv("SCENE_API", "1") != "0" &&
                          HdPunkRay_Getenv("PERSISTENT", "1") != "0" &&
                          punkray::PbrtSession::HaveSceneApi();
    const bool chunked = sceneApi && HdPunkRay_Getenv("CHUNKS", "1") != "0" &&
                         HdPunkRay_Getenv("WORLD_IN_PLACE", "1") != "0";
    std::vector<std::pair<std::string, std::string>> lightChunks;  // key, text
    std::string lightText;
    bool hasEnvironment = false;
    std::ostringstream recordLights, recordLinks;  // PERFPLAN P14: names, link bits
    {
        std::lock_guard<std::mutex> l(_registryMutex);
        std::ostringstream ls;
        ls.imbue(std::locale::classic());
        size_t numLights = 0;
        std::vector<HdPunkRayLight *> lights(_lights.begin(), _lights.end());
        std::sort(lights.begin(), lights.end(), [](HdPunkRayLight *a, HdPunkRayLight *b) {
            return a->GetId() < b->GetId();
        });
        for (HdPunkRayLight *light : lights) {
            std::ostringstream one;
            one.imbue(std::locale::classic());
            light->Write(one);
            if (one.str().find("Light") != std::string::npos) {  // skip invisible lights
                ++numLights;
                // (A dome hidden from the camera leaves escaped camera rays black.)
                if (light->IsDome() && one.str().find("\"bool punkraycamera\" false") == std::string::npos)
                    hasEnvironment = true;
                recordLights << " " << HdPunkRay_Quote(light->GetId().GetString());
                recordLinks << " " << light->LightLink();
            }
            ls << one.str();
            if (chunked && !one.str().empty())
                lightChunks.push_back({"light:" + light->GetId().GetString(), one.str()});
        }
        if (numLights == 0) {
            const char *fallback = "# no lights in the scene: add a uniform white environment\n"
                                   "LightSource \"infinite\" \"rgb L\" [1 1 1]\n";
            ls << fallback;
            lightChunks.push_back({"light:/__punkray_default", fallback});
            hasEnvironment = true;
        }
        lightText = ls.str();
    }

    // GPUPLAN L10: texture baking (the Karma Bake LOP's karma:global:bake_*
    // settings) replaces the projective camera by pbrt's punkraybake camera
    // over the bake mesh (written below; the screen window still sets dicing).
    const std::string bakeCamera = _BakeCamera(index);

    std::ostringstream os;
    os.imbue(std::locale::classic());
    os << "# pbrt-v4 scene written by hdPunkRay\n";
    // RGB numbers in the scene and the film's pixels are in the working space;
    // the PFM keeps it (pbrt would convert it to sRGB).
    os << "ColorSpace " << HdPunkRay_Quote(GetWorkingSpace().pbrtName) << "\n";
    os << "Film \"rgb\" \"string filename\" " << HdPunkRay_Quote(pfm)
       << " \"integer xresolution\" " << width << " \"integer yresolution\" " << height
       << " \"bool punkraydepth\" true \"bool punkrayids\" true"
       << " \"bool punkraykeepcolorspace\" true" << lens.sensor;
    // GPUPLAN L6.5: a real lens images onto a film of the camera's size.
    if (!lens.lensFile.empty() && lens.filmDiagonalMm > 0.f) {
        char d[64];
        snprintf(d, sizeof(d), " \"float diagonal\" %.9g", lens.filmDiagonalMm);
        os << d;
    }
    // pbrt scales the image by (shutterclose - shutteropen) * iso / 100. The
    // motion-blur shutter must not change the brightness, so cancel it, and
    // apply the camera's exposure scale instead.
    {
        const double shutterLength =
            _shutter[0] < _shutter[1] ? double(_shutter[1]) - double(_shutter[0]) : 1.0;
        const double iso = 100.0 * double(exposureScale) * std::exp2(double(lens.filmExposure)) /
                           shutterLength;
        if (iso != 100.0) {
            char buf[64];
            snprintf(buf, sizeof(buf), " \"float iso\" %.9g", iso);
            os << buf;
        }
    }
    // A bake's coverage is its texels' share covered by the uv layout
    // (Karma's "Af"; the camera rays all hit the mesh), whatever the lights.
    // With a visible environment the colour isn't premultiplied by coverage, so
    // its alpha stays 1; the coverage is still recorded when a host binds "Af".
    _colorHasCoverage = !hasEnvironment || !bakeCamera.empty();
    if (_colorHasCoverage || _wantCoverage)
        os << " \"bool punkrayalpha\" true";
    // PERFPLAN P14: a path recording writes its cache instead of an image (the
    // colour is black; the first-hit AOVs are there). Batch renders only.
    static const TfToken renderModeTok("renderMode"), frameTok("houdini:frame");
    const bool batch = GetSetting<std::string>(renderModeTok, "") == "batch";
    const float frame = GetSetting<float>(frameTok, 1.f);
    std::string recordPaths =
        batch ? GetSetting<std::string>(HdPunkRaySettingsTokens->recordPaths, "") : "";
    if (!recordPaths.empty()) {
        std::error_code ec;
        recordPaths =
            std::filesystem::absolute(HdPunkRay_ExpandFrame(recordPaths, frame), ec).string();
        std::filesystem::create_directories(std::filesystem::path(recordPaths).parent_path(), ec);
        if (recordPaths == _recordPath && frame != _recordFrame)
            PUNKRAY_WARN("hdPunkRay: frame %g's path cache replaces frame %g's: put $F in "
                         "pbrt:recordPaths (%s).", frame, _recordFrame, recordPaths.c_str());
        _recordFrame = frame;
    }
    _recordPath = recordPaths;
    // GPUPLAN L3: OpenImageDenoise on the finished image (albedo and normal
    // guides from the first hit); the viewport shows it once pbrt is done.
    if (GetSetting<bool>(HdPunkRaySettingsTokens->denoise, false) && recordPaths.empty())
        os << " \"bool punkraydenoise\" true";
    // GPUPLAN L15.1: first-hit AOVs the render vars ask for.
    if (!aovs.empty()) {
        os << " \"string punkrayaovs\" [";
        std::string lpes;  // the expressions of "punkray:lpe:<number>=<expression>", in order
        for (const std::string &a : aovs) {
            const size_t eq = a.compare(0, 12, "punkray:lpe:") == 0 ? a.find('=') : std::string::npos;
            os << " " << HdPunkRay_Quote(a.substr(0, eq));
            if (eq != std::string::npos)
                lpes += " " + HdPunkRay_Quote(a.substr(eq + 1));
        }
        os << " ]";
        if (!lpes.empty())
            os << " \"string punkraylpes\" [" << lpes << " ]";
        if (GetSetting<bool>(HdPunkRaySettingsTokens->throughMirrors, false))  // CLOSUREPLAN 2c.1
            os << " \"bool punkraythroughmirrors\" true";
        // GPUPLAN L10.2: occlusion rays as the Karma Bake LOP sets them.
        if (std::find(aovs.begin(), aovs.end(), "punkray:occlusion") != aovs.end()) {
            static const TfToken samplesTok("karma:global:bake_oc_samples"),
                maxDistTok("karma:global:bake_oc_maxdist"), biasTok("karma:global:bake_oc_raybias");
            char oc[160];
            snprintf(oc, sizeof(oc),
                     " \"integer punkrayocsamples\" %d \"float punkrayocmaxdist\" %.9g"
                     " \"float punkrayocbias\" %.9g",
                     std::max(1, GetSetting<int>(samplesTok, 16)),
                     GetSetting<float>(maxDistTok, -1.f),
                     std::max(0.f, GetSetting<float>(biasTok, 1e-3f)));
            os << oc;
        }
    }
    // GPUPLAN L16: the limits and checkpoint parameters go here once the
    // scene's hash is known (batch renders only; the viewport never stops early).
    static const std::string limitsMark = " @punkray-limits@";
    std::string checkpoint =
        batch ? GetSetting<std::string>(HdPunkRaySettingsTokens->checkpoint, "") : "";
    if (!checkpoint.empty() && !recordPaths.empty()) {
        PUNKRAY_WARN("hdPunkRay: path recordings can't continue from a checkpoint: "
                     "pbrt:checkpoint is ignored.");
        checkpoint.clear();
    }
    if (!checkpoint.empty())
        checkpoint = HdPunkRay_ExpandFrame(checkpoint, frame);
    const float timeLimit =
        batch ? std::max(0.f, GetSetting<float>(HdPunkRaySettingsTokens->timeLimit, 0.f)) : 0.f;
    const float cpuHours =
        batch ? std::max(0.f, GetSetting<float>(HdPunkRaySettingsTokens->cpuHoursLimit, 0.f))
              : 0.f;
    os << limitsMark << "\n";
    // With a checkpoint the sampler's sequence is fixed (65536 samples, or the
    // next power of two above Pixel Samples) and Pixel Samples is where the
    // render stops: samples 0..n-1 are the same whatever the target, so a
    // render continued to more samples equals one rendered there at once.
    int samplerSpp = GetSpp();
    // PERFPLAN P4: adaptive sampling. The sampler's samples are the most one pixel
    // can get: 4x the average, up to a power of two (each half of them is then a
    // stratified block). pbrt warns where it can't adapt (guiding, other integrators).
    bool adaptive = GetSetting<bool>(HdPunkRaySettingsTokens->adaptiveSampling, false);
    if (adaptive && (!recordPaths.empty() || !bakeCamera.empty())) {
        PUNKRAY_WARN("hdPunkRay: pbrt:adaptiveSampling doesn't work with %s: sampling "
                     "uniformly.", recordPaths.empty() ? "texture baking" : "path recordings");
        adaptive = false;
    }
    if (adaptive) {
        int most = 1;
        while (most < 65536 && most < 4 * int64_t(samplerSpp))
            most *= 2;
        samplerSpp = std::max(samplerSpp, most);
    }
    if (!checkpoint.empty()) {
        int seq = 65536;
        while (seq < samplerSpp)
            seq *= 2;
        samplerSpp = seq;
    }
    os << "Sampler " << HdPunkRay_Quote(GetSetting<std::string>(HdPunkRaySettingsTokens->sampler,
                                                             "zsobol"))
       << " \"integer pixelsamples\" " << samplerSpp << "\n";
    // GPUPLAN L10.2: a bake's texel is its own uv area (Karma: a 1-texel box).
    if (!bakeCamera.empty())
        os << "PixelFilter \"box\" \"float xradius\" 0.5 \"float yradius\" 0.5\n";
    std::string integrator =
        GetSetting<std::string>(HdPunkRaySettingsTokens->integrator, "volpath");
    if (!recordPaths.empty() && integrator != "volpath") {
        PUNKRAY_WARN("hdPunkRay: path recordings use the volpath integrator, not %s.",
                     integrator.c_str());
        integrator = "volpath";
    }
    os << "Integrator " << HdPunkRay_Quote(integrator)
       << _DepthParameters();
    if (!recordPaths.empty()) {
        os << " \"bool punkrayrecordpaths\" true \"string punkrayrecordfile\" "
           << HdPunkRay_Quote(recordPaths);
        if (!recordLights.str().empty())
            os << " \"string punkrayrecordlights\" [" << recordLights.str()
               << " ] \"integer punkrayrecordlightlinks\" [" << recordLinks.str() << " ]";
    }
    if (GetSetting<bool>(HdPunkRaySettingsTokens->regularize, false))
        os << " \"bool regularize\" true";
    // PERFPLAN P5.3: path guiding. Only pbrt's CPU volpath guides; the GPU and
    // the wavefront integrator ignore these parameters (warned when started).
    const std::string guiding = GetSetting<std::string>(HdPunkRaySettingsTokens->guiding, "off");
    if (guiding != "off") {
        if (guiding != "surface" && guiding != "volume" && guiding != "both")
            PUNKRAY_WARN("hdPunkRay: pbrt:guiding \"%s\" isn't off, surface, volume or both: "
                         "rendering unguided.", guiding.c_str());
        else if (GetSetting<std::string>(HdPunkRaySettingsTokens->integrator, "volpath") !=
                 "volpath")
            PUNKRAY_WARN("hdPunkRay: path guiding needs the volpath integrator: rendering "
                         "unguided.");
        else {
            char g[192];
            snprintf(g, sizeof(g),
                     " \"bool punkrayguiding\" true \"string punkrayguidingvertices\" \"%s\""
                     " \"integer punkrayguidingtraining\" %d"
                     " \"float punkrayguidingprobability\" %.9g",
                     guiding.c_str(),
                     std::max(0, GetSetting<int>(HdPunkRaySettingsTokens->guidingTrainingSamples,
                                                 128)),
                     std::clamp(GetSetting<float>(HdPunkRaySettingsTokens->guidingProbability,
                                                  0.5f), 0.f, 1.f));
            os << g;
        }
    }
    os << "\n";

    // PERFPLAN P3: Embree as the CPU aggregate (pbrt ignores it on the GPU), the
    // default. bvh writes nothing (pbrt's own default).
    {
        const std::string accel =
            GetSetting<std::string>(HdPunkRaySettingsTokens->accelerator, "embree");
        const bool round = GetSetting<bool>(HdPunkRaySettingsTokens->roundCurves, false);
        if (accel == "embree")
            os << "Accelerator \"embree\"" << (round ? " \"string curves\" \"round\"" : "")
               << "\n";
        else if (round)
            PUNKRAY_WARN("hdPunkRay: pbrt:roundCurves needs pbrt:accelerator embree.");
        if (accel != "bvh" && accel != "embree") {
            PUNKRAY_WARN("hdPunkRay: pbrt:accelerator \"%s\" isn't embree or bvh: using embree.",
                         accel.c_str());
            os << "Accelerator \"embree\"\n";
        }
    }

    // Camera. USD camera space looks down -Z (right-handed); pbrt's looks
    // down +Z, so flip Z. The projection matrix (which already includes
    // the viewport's conform/window policy) gives the screen window.
    GfMatrix4d flip(1.0);
    flip.SetScale(GfVec3d(1, 1, -1));
    // Motion blur: TransformTimes must precede the camera (pbrt reads them when
    // it creates the camera's animated transform). A moving camera gets
    // pbrt's two keys, at shutter open and close.
    const GfVec2f shutter = _shutter;
    if (shutter[0] < shutter[1]) {
        char tt[96];
        snprintf(tt, sizeof(tt), "TransformTimes %.9g %.9g\n", shutter[0], shutter[1]);
        os << tt;
    }
    if (shutter[0] < shutter[1] && viewClose && *viewClose != view)
        os << "ActiveTransform StartTime\nTransform " << HdPunkRay_Matrix(view * flip)
           << "\nActiveTransform EndTime\nTransform " << HdPunkRay_Matrix(*viewClose * flip)
           << "\nActiveTransform All\n";
    else
        os << "Transform " << HdPunkRay_Matrix(view * flip) << "\n";
    std::ostringstream projectiveUnused;
    std::ostream &camOs = bakeCamera.empty() ? os : projectiveUnused;
    const bool ortho = std::fabs(proj[3][3] - 1.0) < 1e-6;
    double sx0, sx1, sy0, sy1;
    if (ortho) {
        sx0 = (-1 - proj[3][0]) / proj[0][0];
        sx1 = (1 - proj[3][0]) / proj[0][0];
        sy0 = (-1 - proj[3][1]) / proj[1][1];
        sy1 = (1 - proj[3][1]) / proj[1][1];
        camOs << "Camera \"orthographic\"";
    } else {
        sx0 = (-1 + proj[2][0]) / proj[0][0];
        sx1 = (1 + proj[2][0]) / proj[0][0];
        sy0 = (-1 + proj[2][1]) / proj[1][1];
        sy1 = (1 + proj[2][1]) / proj[1][1];
        if (!lens.lensFile.empty()) {
            // GPUPLAN L6.5: pbrt's realistic camera through the lens file; pbrt
            // sets the stop for the f-number (punkrayfstop) and warns when the
            // lens's focal length differs from USD's by more than 5%.
            char l[256];
            snprintf(l, sizeof(l),
                     "Camera \"realistic\" \"string lensfile\" %s \"float focusdistance\" %.9g"
                     " \"bool punkraynormalizeexposure\" true",
                     HdPunkRay_Quote(lens.lensFile).c_str(), lens.focusDistance);
            camOs << l;
            if (lens.fStop > 0.f) {
                snprintf(l, sizeof(l), " \"float punkrayfstop\" %.9g", lens.fStop);
                camOs << l;
            }
            if (lens.focalLengthMm > 0.f) {
                snprintf(l, sizeof(l), " \"float punkrayfocallength\" %.9g", lens.focalLengthMm);
                camOs << l;
            }
            if (!lens.aperture.empty())
                camOs << " \"string aperture\" " << HdPunkRay_Quote(lens.aperture);
        } else
        camOs << "Camera \"perspective\" \"float fov\" 90";
        if (lens.lensFile.empty() && lens.lensRadius > 0.f && lens.focusDistance > 0.f) {
            char l[128];
            snprintf(l, sizeof(l), " \"float lensradius\" %.9g \"float focaldistance\" %.9g",
                     lens.lensRadius, lens.focusDistance);
            camOs << l;
        }
    }
    char sw[256];
    snprintf(sw, sizeof(sw), " \"float screenwindow\" [%.9g %.9g %.9g %.9g]", sx0, sx1, sy0,
             sy1);
    if (lens.lensFile.empty() || ortho)  // a real lens frames by its own optics
        camOs << sw;
    if (!bakeCamera.empty())
        os << bakeCamera;
    // Motion blur: pbrt samples ray times over the camera shutter, and the
    // prims' animated transforms span the same interval (TransformTimes).
    if (shutter[0] < shutter[1]) {
        char sh[128];
        snprintf(sh, sizeof(sh), " \"float shutteropen\" %.9g \"float shutterclose\" %.9g",
                 shutter[0], shutter[1]);
        os << sh;
    }
    os << "\n";

    os << "WorldBegin\n";
    // Files rewritten under the same name (COP images) so far: part of the
    // world a persistent pbrt compares (GPUPLAN L4 B).
    if (_fileEpoch > 0)
        os << "# punkray rewritten files " << _fileEpoch.load() << "\n";
    HdPunkRayWriteContext ctx;
    // Screen-space dicing: the screen window is in tan units (fov 90) or
    // camera-space units (orthographic), so its width over xres is a pixel.
    ctx.dice.pixel = float((sx1 - sx0) / width);
    ctx.dice.ortho = ortho;
    ctx.dice.pos = view.GetInverse().ExtractTranslation();
    ctx.dice.view = view;
    ctx.dice.window[0] = sx0;
    ctx.dice.window[1] = sx1;
    ctx.dice.window[2] = sy0;
    ctx.dice.window[3] = sy1;
    // A dicing camera (pbrt:dicingCamera, else Karma's
    // karma:global:dicingcamera): its view dices displaced meshes, whatever
    // the render camera does. Its screen window is expanded to the render's
    // aspect ratio, a pixel is that window's width over the render's.
    {
        static const TfToken karmaDiceTok("karma:global:dicingcamera");
        std::string dicePath = GetSetting<std::string>(HdPunkRaySettingsTokens->dicingCamera, "");
        if (dicePath.empty())
            dicePath = GetSetting<std::string>(karmaDiceTok, "");
        if (!dicePath.empty() && SdfPath::IsValidPathString(dicePath)) {
            auto *cam = static_cast<HdCamera *>(
                index->GetSprim(HdPrimTypeTokens->camera, SdfPath(dicePath)));
            if (!cam) {
                PUNKRAY_WARN("Punk Ray: dicing camera %s not found; dicing with the render "
                             "camera.",
                             dicePath.c_str());
            } else {
                const GfMatrix4d dview = cam->GetTransform().GetInverse();
                const GfMatrix4d dproj = cam->ComputeProjectionMatrix();
                const bool dortho = std::fabs(dproj[3][3] - 1.0) < 1e-6;
                double w0, w1, h0, h1;
                if (dortho) {
                    w0 = (-1 - dproj[3][0]) / dproj[0][0];
                    w1 = (1 - dproj[3][0]) / dproj[0][0];
                    h0 = (-1 - dproj[3][1]) / dproj[1][1];
                    h1 = (1 - dproj[3][1]) / dproj[1][1];
                } else {
                    w0 = (-1 + dproj[2][0]) / dproj[0][0];
                    w1 = (1 + dproj[2][0]) / dproj[0][0];
                    h0 = (-1 + dproj[2][1]) / dproj[1][1];
                    h1 = (1 + dproj[2][1]) / dproj[1][1];
                }
                const double aspect = double(width) / double(height);
                const double cw = w1 - w0, ch = h1 - h0;
                if (cw > 0 && ch > 0) {
                    if (cw / ch < aspect) {
                        const double grow = (ch * aspect - cw) / 2;
                        w0 -= grow;
                        w1 += grow;
                    } else {
                        const double grow = (cw / aspect - ch) / 2;
                        h0 -= grow;
                        h1 += grow;
                    }
                    ctx.dice.pixel = float((w1 - w0) / width);
                    ctx.dice.ortho = dortho;
                    ctx.dice.pos = cam->GetTransform().ExtractTranslation();
                    ctx.dice.view = dview;
                    ctx.dice.window[0] = w0;
                    ctx.dice.window[1] = w1;
                    ctx.dice.window[2] = h0;
                    ctx.dice.window[3] = h1;
                }
            }
        }
    }
    {
        // World-space dicing (pbrt): camera from world, its window and its
        // world position, so the render-space origin (kept at the first
        // camera position in a persistent session) doesn't matter.
        char w[256];
        snprintf(w, sizeof(w),
                 " \"float punkraydicewindow\" [%.9g %.9g %.9g %.9g]"
                 " \"float punkraydiceposition\" [%.17g %.17g %.17g]",
                 ctx.dice.window[0], ctx.dice.window[1], ctx.dice.window[2], ctx.dice.window[3],
                 ctx.dice.pos[0], ctx.dice.pos[1], ctx.dice.pos[2]);
        ctx.dice.text = " \"float punkraydiceview\" " + HdPunkRay_Matrix(ctx.dice.view) + w;
    }
    punkray::TimingNote("header and lights written");
    // The world's chunks (chunked): lights, materials' textures, geoms.
    std::vector<punkray::SessionChunk> chunks;
    {
        os << lightText;
        std::lock_guard<std::mutex> l(_registryMutex);
        std::vector<HdPunkRayGeom *> geoms(_geoms.begin(), _geoms.end());
        std::sort(geoms.begin(), geoms.end(), [](HdPunkRayGeom *a, HdPunkRayGeom *b) {
            return a->PrimPath() < b->PrimPath();
        });
        if (!chunked) {
            for (HdPunkRayGeom *geom : geoms)
                geom->Write(os, *index, renderTags, ctx);
        } else {
            std::map<std::string, std::string> shared;
            std::vector<punkray::SessionChunk> geomChunks;
            // Each geom's text is kept and written again only when what it
            // depends on changed (HdPunkRayGeom::TextKey, plus what all
            // geoms share). PUNKRAY_VERIFY_CHUNKS=1 writes every geom and
            // warns where the kept text differs (a dependency TextKey misses).
            const bool verify = HdPunkRay_Getenv("VERIFY_CHUNKS", "0") == "1";
            // Meshes' data goes as buffers (SCENEAPI step 14), except when the
            // text must stand alone: an export, or a checkpoint (whose scene
            // hash reads the files the text names).
            const bool fileForm =
                !checkpoint.empty() ||
                !GetSetting<std::string>(HdPunkRaySettingsTokens->exportPath, "").empty();
            std::string common = std::string(fileForm ? "f|" : "b|") +
                                 std::to_string(GetRenderSettingsVersion()) + "|" +
                                 std::to_string(linkVersion.load()) + "|" +
                                 std::to_string(fieldVersion.load()) + "|";
            {
                char b[64];
                const GfVec2f sh = GetShutter();
                snprintf(b, sizeof(b), "%.9g %.9g %d|", sh[0], sh[1], int(GetBlurDefault()));
                common += b + _limitSetText + "|";
                for (TfToken const &t : renderTags)
                    common += t.GetString() + ",";
                common += "|";
            }
            std::set<SdfPath> seen;
            size_t written = 0, stale = 0;
            for (HdPunkRayGeom *geom : geoms) {
                const SdfPath &id = geom->PrimPath();
                seen.insert(id);
                _GeomText &cached = _geomText[id];
                const bool same = cached.key == common + geom->TextKey(*index, ctx);
                if (!same || verify) {
                    std::ostringstream one;
                    one.imbue(std::locale::classic());
                    std::map<std::string, std::string> mine;
                    std::vector<punkray::SessionBuffer> bufs;
                    ctx.sharedChunks = &mine;
                    ctx.buffers = fileForm ? nullptr : &bufs;
                    ctx.objectCounter = ctx.volumeCounter = 0;
                    ctx.namePrefix = id.GetString() + ":";
                    geom->Write(one, *index, renderTags, ctx);
                    ++written;
                    auto sameBufs = [&] {
                        if (bufs.size() != cached.buffers.size())
                            return false;
                        for (size_t i = 0; i < bufs.size(); ++i)
                            if (bufs[i].name != cached.buffers[i].name ||
                                bufs[i].type != cached.buffers[i].type ||
                                bufs[i].count != cached.buffers[i].count ||
                                bufs[i].data != cached.buffers[i].data)
                                return false;
                        return true;
                    };
                    if (same && (one.str() != cached.text || mine != cached.shared || !sameBufs())) {
                        ++stale;
                        PUNKRAY_WARN("hdPunkRay: PUNKRAY_VERIFY_CHUNKS: %s's kept text is stale",
                                     id.GetText());
                    }
                    cached.text = one.str();
                    cached.shared = std::move(mine);
                    cached.buffers = std::move(bufs);
                    cached.key = common + geom->TextKey(*index, ctx);
                }
                for (const auto &kv : cached.shared)
                    shared.emplace(kv);
                if (!cached.text.empty())
                    geomChunks.push_back({"geom:" + id.GetString(), cached.text, cached.buffers});
            }
            ctx.sharedChunks = nullptr;
            ctx.buffers = nullptr;
            for (auto it = _geomText.begin(); it != _geomText.end();)
                it = seen.count(it->first) ? std::next(it) : _geomText.erase(it);
            punkray::TimingNote("geoms written (" + std::to_string(written) + " of " +
                                std::to_string(geoms.size()) +
                                (verify ? ", " + std::to_string(stale) + " stale" : "") + ")");
            // Files rewritten under the same name (COP images): each chunk
            // says how many, so a chunk naming one is sent again.
            const std::string epoch =
                _fileEpoch > 0
                    ? "# punkray rewritten files " + std::to_string(_fileEpoch.load()) + "\n"
                    : std::string();
            for (auto &[key, text] : lightChunks)
                chunks.push_back({key, epoch + text});
            // The session takes the view from the text and the world from the
            // chunks. The world goes into the text only for an export or a
            // checkpoint's hash (a big scene: 100 MB joined and copied again at
            // every camera move).
            const bool worldText =
                !sceneApi || !checkpoint.empty() ||
                !GetSetting<std::string>(HdPunkRaySettingsTokens->exportPath, "").empty();
            for (auto &[key, text] : shared) {
                if (worldText)
                    os << text;
                chunks.push_back({key, epoch + text});
            }
            for (auto &c : geomChunks) {
                if (worldText)
                    os << c.text;
                chunks.push_back({c.key, epoch + std::move(c.text), std::move(c.buffers)});
            }
        }
    }

    std::string text = os.str();
    {
        // GPUPLAN L16: limits and checkpoint on the Film line.
        std::string params;
        if (adaptive || !checkpoint.empty() || timeLimit > 0 || cpuHours > 0) {
            char b[256];
            snprintf(b, sizeof(b), " \"integer punkrayspptarget\" %d", GetSpp());
            params += b;
            if (adaptive) {
                snprintf(b, sizeof(b),
                         " \"bool punkrayadaptive\" true \"integer punkrayadaptivemin\" %d",
                         std::max(8, GetSetting<int>(
                                         HdPunkRaySettingsTokens->adaptiveMinSamples, 32)));
                params += b;
            }
            if (timeLimit > 0) {
                snprintf(b, sizeof(b), " \"float punkraytimelimit\" %.9g", timeLimit);
                params += b;
            }
            if (cpuHours > 0) {
                snprintf(b, sizeof(b), " \"float punkraycputimelimit\" %.9g", 3600.0 * cpuHours);
                params += b;
            }
            if (!checkpoint.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(
                    std::filesystem::path(checkpoint).parent_path(), ec);
                snprintf(b, sizeof(b),
                         " \"bool punkrayresume\" %s \"float punkraycheckpointinterval\" %.9g",
                         GetSetting<bool>(HdPunkRaySettingsTokens->resume, true) ? "true" : "false",
                         std::max(0.f, GetSetting<float>(
                                           HdPunkRaySettingsTokens->checkpointInterval, 300.f)));
                params += " \"string punkraycheckpoint\" " + HdPunkRay_Quote(checkpoint) + b +
                          " \"string punkrayscenehash\" " +
                          HdPunkRay_Quote(HdPunkRay_SceneHash(text, pfm, _tempDir));
            }
        }
        text.replace(text.find(limitsMark), limitsMark.size(), params);
    }
    // SCENEAPI.md step 4: the scene goes through the scene API (`punkray --serve
    // --api`, the text read on this side by punkray::TextScene) instead of a file.
    // PUNKRAY_SCENE_API=0 writes the file as before; so does a build without the
    // client (no -DPBRT_SOURCE) and PUNKRAY_PERSISTENT=0 (a new pbrt per render
    // reading its file).
    if (!sceneApi) {
        std::ofstream f(sceneFile);
        f << text;
        if (!f) {
            TF_RUNTIME_ERROR("hdPunkRay: cannot write %s", sceneFile.c_str());
            return false;
        }
    }
    std::string exportPath = GetSetting<std::string>(HdPunkRaySettingsTokens->exportPath, "");
    if (!exportPath.empty()) {
        std::ofstream f(exportPath);
        f << text;
    }

    int threads = GetSetting<int>(HdPunkRaySettingsTokens->threads, 0);
    if (threads <= 0)
        threads = std::max(1, (int)std::thread::hardware_concurrency() - 2);
    // Hidden setting (GPUPLAN W9): "wavefront" runs pbrt's wavefront
    // integrator on the CPU (the GPU path's integrator), to test it.
    std::vector<std::string> extra;
    // PUNKRAY_INTEGRATOR_MODE is the default when the setting isn't given (tests).
    if (GetSetting<std::string>(HdPunkRaySettingsTokens->integratorMode,
                                HdPunkRay_Getenv("INTEGRATOR_MODE", "volpath")) == "wavefront")
        extra.push_back("--wavefront");
    // GPUPLAN H4: pbrt:device gpu runs punkray-cuda or punkray-hip (next to punkray) on the GPU, with
    // the wavefront integrator (pbrt:integrator doesn't apply; threads only
    // load the scene).
    std::string exe = _PbrtExecutable();
    _renderDevice = "cpu";
    // PUNKRAY_DEVICE=cpu|gpu overrides the setting (tests; Houdini's viewport
    // sends every setting, so a default from the environment wouldn't apply).
    std::string device = HdPunkRay_Getenv("DEVICE");
    if (device.empty())
        device = GetSetting<std::string>(HdPunkRaySettingsTokens->device, "cpu");
    if (device == "gpu") {
        // HWPLAN C: punkray-cuda (OptiX) where NVIDIA's driver is, else punkray-hip
        // on an AMD GPU. PUNKRAY_GPU_BACKEND=cuda|hip allows only that one.
        const std::filesystem::path dir = std::filesystem::path(exe).parent_path();
        const std::string only = HdPunkRay_Getenv("GPU_BACKEND");
        const std::string cuda =
            only == "hip" ? std::string() : _FindTool(dir, "punkray-cuda", "pbrt-cuda");
        const std::string hip =
            only == "cuda" ? std::string() : _FindTool(dir, "punkray-hip", "pbrt-hip");
        const bool haveNvidia = access("/dev/nvidiactl", R_OK | W_OK) == 0;
        const bool haveAmd = access("/dev/kfd", R_OK | W_OK) == 0;
        std::string gpuExe;
        if (!cuda.empty() && haveNvidia)
            gpuExe = cuda;
        else if (!hip.empty() && haveAmd)
            gpuExe = hip;
        if (!gpuExe.empty()) {
            exe = gpuExe;
            _renderDevice = "gpu";
            extra.push_back("--gpu");
            // HIPRT's builder: "fast" traces a big scene 1.4 times slower,
            // "quality" no faster than this one. PUNKRAY_BVH_QUALITY: another.
            extra.push_back("--bvh-quality");
            extra.push_back(HdPunkRay_Getenv("BVH_QUALITY", "balanced"));
            const int gpuDevice = GetSetting<int>(HdPunkRaySettingsTokens->gpuDevice, -1);
            if (gpuDevice >= 0) {
                extra.push_back("--gpu-device");
                extra.push_back(std::to_string(gpuDevice));
            }
        } else if (!_warnedGpuFallback) {
            _warnedGpuFallback = true;
            std::string why;
            if (cuda.empty() && hip.empty())
                why = only == "cuda"   ? "no punkray-cuda next to punkray"
                      : only == "hip" ? "no punkray-hip next to punkray"
                                      : "no punkray-cuda or punkray-hip next to punkray";
            else
                why = std::string(!cuda.empty() ? "punkray-cuda needs an NVIDIA GPU (/dev/nvidiactl)" : "") +
                      (!cuda.empty() && !hip.empty() ? ", " : "") +
                      (!hip.empty() ? "punkray-hip needs an AMD GPU (/dev/kfd)" : "");
            PUNKRAY_WARN("hdPunkRay: pbrt:device gpu: %s; rendering on the CPU.", why.c_str());
        }
    }
    if (GetSetting<std::string>(HdPunkRaySettingsTokens->guiding, "off") != "off" &&
        (_renderDevice == "gpu" ||
         std::find(extra.begin(), extra.end(), "--wavefront") != extra.end()))
        PUNKRAY_WARN("hdPunkRay: path guiding is CPU volpath only: the %s renders unguided.",
                     _renderDevice == "gpu" ? "GPU" : "wavefront integrator");
    // The GPU line is in the log of the render that started pbrt; a persistent
    // pbrt's later renders don't print it again, so keep the name while the
    // command line (executable, device) stays the same.
    std::string gpuKey = exe;
    for (const std::string &a : extra)
        gpuKey += " " + a;
    if (gpuKey != _gpuNameKey) {
        _gpuName.clear();
        _gpuNameKey = gpuKey;
    }
    // GPUPLAN L4 B: pbrt stays between renders and keeps the built world when
    // only the camera (film, sampler) changed; PUNKRAY_PERSISTENT=0 starts a
    // new pbrt for every render. L4 A: on the GPU a new pbrt comes from a warm
    // spare (process and HIP start-up done ahead, ~0.25 s); on the CPU start-up
    // is a few ms, so no spare. PUNKRAY_WARM_SPARE=0 turns it off.
    const bool persistent = HdPunkRay_Getenv("PERSISTENT", "1") != "0";
    const bool warmSpare =
        _renderDevice == "gpu" && HdPunkRay_Getenv("WARM_SPARE", "1") != "0";
    {
        // GPUPLAN L11.2: the render's camera, size, engine and pbrt:* settings.
        std::lock_guard<std::mutex> lock(_statsMutex);
        _statsView = view;
        _statsProj = proj;
        _statsWidth = width;
        _statsHeight = height;
        const bool wf = std::find(extra.begin(), extra.end(), "--wavefront") != extra.end();
        _statsEngine = _renderDevice == "gpu" ? "gpu" : wf ? "cpu wavefront" : "cpu";
        _statsSettings.clear();
        for (auto const &kv : _settingsMap)
            if (TfStringStartsWith(kv.first.GetString(), "pbrt:"))
                _statsSettings[kv.first.GetString()] = kv.second;
    }
    punkray::TimingNote("scene text (" + std::to_string(text.size() >> 10) + " KiB)");
    if (sceneApi)
        return _session.StartApi(exe, text, GetWorkingSpace().pbrtName, pfm, log, width, height,
                                 threads, extra, warmSpare, chunked ? &chunks : nullptr);
    return _session.Start(exe, sceneFile, pfm, log, width, height, threads, extra,
                          persistent, warmSpare);
}

PXR_NAMESPACE_CLOSE_SCOPE
