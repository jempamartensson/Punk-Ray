// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0

#include "hdPunkRay.h"
#include "env.h"
#include "renderBuffer.h"

#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/renderPassState.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"

#include "pxr/base/tf/stringUtils.h"
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <regex>

PXR_NAMESPACE_OPEN_SCOPE

static double _Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

HdPunkRayRenderPass::HdPunkRayRenderPass(HdRenderIndex *index, HdRprimCollection const &collection,
                                   HdPunkRayRenderDelegate *delegate)
    : HdRenderPass(index, collection), _delegate(delegate) {}

HdPunkRayRenderPass::~HdPunkRayRenderPass() { _delegate->StopRender(); }

bool HdPunkRayRenderPass::IsConverged() const { return _converged; }

// Houdini's Vulkan viewport composites with reversed depth (1 = near, 0 = far;
// with standard depth its grid and handles vanish entirely).
// PUNKRAY_REVERSED_DEPTH=0/1 overrides the build default.
bool HdPunkRay_ReversedDepth()
{
#ifdef PUNKRAY_HOUDINI
    const bool def = true;
#else
    const bool def = false;
#endif
    static const char *env = HdPunkRay_GetenvRaw("REVERSED_DEPTH");
    static const bool reversed = env ? atoi(env) != 0 : def;
    return reversed;
}

float HdPunkRay_FarDepth() { return HdPunkRay_ReversedDepth() ? 0.f : 1.f; }

// pbrt camera-space z (looking down +Z; +inf = no hit) -> NDC depth in [0, 1].
// USD view space looks down -Z, and Gf matrices multiply row vectors.
// GPUPLAN L15.1: what a binding asks for. A render var (husk, Houdini's
// Render Settings LOP) comes with aovSettings and is named by the user (e.g.
// "C"); its meaning is its sourceName/sourceType. Without settings, Hydra's
// own AOV names apply (the viewport's color, depth, primId, instanceId).
// First-hit AOVs come from pbrt's film ("string punkrayaovs", world space);
// CamDepth is pbrt's camera-space z (render vars "Pz"/"depth"; Hydra's own
// depth AOV is NDC).
// Diag: pbrt's diagnostic AOVs (GPUPLAN L15.2), one channel each, named as
// the render var's sourceName.
// Lpe: light-path AOVs (GPUPLAN L15.3), pbrt names punkray:<category>[Direct|
// Indirect], from the raw name or a common light path expression.
// GPUPLAN L10.2, texture baking (Karma Bake LOP names): Occlusion ("Oc",
// pbrt's punkray:occlusion), Coverage ("Af", the film's alpha); "__bake_P" is P.
enum class _AovKind {
    Color, Depth, PrimId, InstanceId, P, N, Ng, Albedo, UV, CamDepth, Diag, Lpe, Occlusion,
    Coverage, BakeMap, Through, Other
};

// GPUPLAN L10.3: the Karma Bake LOP's tangent-space and displacement maps,
// pbrt's AOVs against the low mesh's frames (zeros outside a bake).
static const char *_BakeMapAov(std::string const &source, int *n)
{
    *n = 3;
    if (source == "Nt") return "punkray:bakeNt";
    if (source == "Vd") return "punkray:bakeVd";
    if (source == "Vdt") return "punkray:bakeVdt";
    if (source == "Ds") { *n = 1; return "punkray:bakeDs"; }
    return nullptr;
}

// CLOSUREPLAN 2c.1: a pass of what is behind glass, and its channels, or 0.
static int _ThroughAov(const std::string &source)
{
    static const std::regex re("punkray:through(?:Weighted)?:(?:(P|N|Ng|albedo)|(uv)|(depth))");
    std::smatch m;
    return !std::regex_match(source, m, re) ? 0 : m[1].matched ? 3 : m[2].matched ? 2 : 1;
}

static const char *const _diagAovs[] = {"punkray:pathDepth", "punkray:nan",
                                        "punkray:variance", "punkray:sampleCount",
                                        "punkray:time"};

static const char *const _lpeAovs[] = {
    "punkray:emission", "punkray:background", "punkray:directEmission",
    "punkray:diffuse", "punkray:diffuseDirect", "punkray:diffuseIndirect",
    "punkray:specular", "punkray:specularDirect", "punkray:specularIndirect",
    // Parts of specular (CLOSUREPLAN C7).
    "punkray:coat", "punkray:coatDirect", "punkray:coatIndirect",
    "punkray:sheen", "punkray:sheenDirect", "punkray:sheenIndirect",
    "punkray:baseSpecular", "punkray:baseSpecularDirect", "punkray:baseSpecularIndirect",
    "punkray:diffuseTransmission", "punkray:diffuseTransmissionDirect",
    "punkray:diffuseTransmissionIndirect",
    "punkray:transmission", "punkray:transmissionDirect", "punkray:transmissionIndirect",
    "punkray:volume", "punkray:volumeDirect", "punkray:volumeIndirect",
    "punkray:anyDiffuse", "punkray:anyDiffuseDirect", "punkray:anyDiffuseIndirect",
    "punkray:anySpecular", "punkray:anySpecularDirect", "punkray:anySpecularIndirect",
    "punkray:limitLoss",  // PERFPLAN P13.4: no LPE means it
    // The image as rendered (never denoised), and what the light-path AOVs leave of it.
    "punkray:rawBeauty", "punkray:residual"};

// The pbrt light-path AOV for an LPE (spaces removed), or nullptr. Punk Ray
// splits paths by their first scattering event only, so these are the
// expressions it can answer: C<RD>, C<R[GS]>, C<TD>, C<T[GS]>, CD and C[GS]
// (either way, also written C<.D>, C<.[GS]>), CV followed by
// nothing (direct), .+ (indirect) or .* (both), then L or [LO]; CO (emitters
// seen by the camera), C[LO] (those and the background).
// A G alone means mirror-like lobes too here, as in Karma's own render vars; an S alone, and every other
// expression, is pbrt's (_ExpressionAov), where G and S are apart.
static const char *_LpeAov(const std::string &e)
{
    if (e == "CO" || e == "C<O>")
        return "punkray:emission";
    if (e == "C[LO]" || e == "C[OL]" || e == "CL")
        return "punkray:directEmission";
    static const std::regex re(
        R"(C(?:<([RT.])(D|G|\[GS\]|\[SG\])>|(V)|(D|G|\[GS\]|\[SG\]))(\.\*|\.\+|)(?:L|\[LO\]|\[OL\]))");
    std::smatch m;
    if (!std::regex_match(e, m, re))
        return nullptr;
    std::string name = "punkray:";
    if (m[3].matched)
        name += "volume";
    else if (m[4].matched || m[1] == ".")
        name += m[2] == "D" || m[4] == "D" ? "anyDiffuse" : "anySpecular";
    else if (m[2] == "D")
        name += m[1] == "R" ? "diffuse" : "diffuseTransmission";
    else
        name += m[1] == "R" ? "specular" : "transmission";
    name += m[5] == ".+" ? "Indirect" : m[5] == "" ? "Direct" : "";
    for (const char *a : _lpeAovs)
        if (name == a)
            return a;
    return nullptr;
}

// The beauty as a light path expression: "C.*L", "C.*[LO]", "CO*[LO]"...
static bool _BeautyLpe(const std::string &e)
{
    return e == "C.*L" || e == "C.*[LO]" || e == "C.*[OL]" || e == "C.*" || e == "CO*L" ||
           e == "C<.*>*L";
}

// PERFPLAN P11: light-group AOVs. pbrt's names ("punkray:lightgroup:<group>",
// "punkray:lightgroupOther", either with ":<light-path AOV>", e.g. ":diffuse")
// as they are, or an LPE whose light event is a light group, as Karma writes
// them: C.*<L.'key'> (the group's whole light), C<RD>.*<L.'key'> (its share
// of a light-path AOV above). Groups come from a light's pbrt:lightGroup or
// karma:light:lpetag. Empty when the expression isn't one of these.
static std::string _LightGroupAov(const std::string &e)
{
    if (TfStringStartsWith(e, "punkray:lightgroup:") ||
        TfStringStartsWith(e, "punkray:lightgroupOther"))
        return e;
    static const std::regex re(R"((.*)<L\.['"]([^'"]+)['"]>)");
    std::smatch m;
    if (!std::regex_match(e, m, re))
        return std::string();
    const std::string rest = m[1].str() + "L", group = m[2].str();
    if (_BeautyLpe(rest))
        return "punkray:lightgroup:" + group;
    if (const char *a = _LpeAov(rest))
        return "punkray:lightgroup:" + group + ":" + std::string(a + strlen("punkray:"));
    return std::string();
}

// Any other light path expression goes to pbrt as it is (CLOSUREPLAN 2c.2): "lpe:<expression>", or empty when it
// isn't one, with the reason in the log.
static std::string _ExpressionAov(std::string e)
{
    std::replace(e.begin(), e.end(), '"', '\'');
    std::string why = "this build has no expressions";
#ifdef PUNKRAY_CLOSURE_CHECK
    if (HdPunkRay_LpeValid(e, &why))
        return "lpe:" + e;
#endif
    PUNKRAY_WARN("light path expression %s: %s", e.c_str(), why.c_str());
    return std::string();
}

static std::string _AovSetting(HdRenderPassAovBinding const &b, const char *key)
{
    auto it = b.aovSettings.find(TfToken(key));
    if (it == b.aovSettings.end())
        return std::string();
    if (it->second.IsHolding<TfToken>())
        return it->second.UncheckedGet<TfToken>().GetString();
    if (it->second.IsHolding<std::string>())
        return it->second.UncheckedGet<std::string>();
    return std::string();
}

// The pbrt film AOV and its component count, or "".
static std::string _PbrtAov(_AovKind k, HdRenderPassAovBinding const &b, int *n)
{
    *n = 3;
    switch (k) {
    case _AovKind::P: return "P";
    case _AovKind::N: return "N";
    case _AovKind::Ng: return "Ng";
    case _AovKind::Albedo: return "albedo";
    case _AovKind::UV: *n = 2; return "uv";
    case _AovKind::Through: {
        const std::string source = _AovSetting(b, "sourceName");
        *n = _ThroughAov(source);
        return source;
    }
    case _AovKind::Occlusion: *n = 1; return "punkray:occlusion";
    case _AovKind::BakeMap: {
        const char *a = _BakeMapAov(_AovSetting(b, "sourceName"), n);
        return a ? a : "";
    }
    case _AovKind::Diag: {
        *n = 1;
        const std::string source = _AovSetting(b, "sourceName");
        for (const char *d : _diagAovs)
            if (source == d)
                return d;
        break;
    }
    case _AovKind::Lpe: {
        std::string source;
        for (char c : _AovSetting(b, "sourceName"))
            if (!isspace((unsigned char)c))
                source += c;
        for (const char *a : _lpeAovs)
            if (source == a)
                return a;
        if (const char *a = _LpeAov(source))
            return a;
        const std::string group = _LightGroupAov(source);
        return group.empty() ? _ExpressionAov(source) : group;
    }
    default: break;
    }
    *n = 0;
    return "";
}

static _AovKind _ClassifyAov(HdRenderPassAovBinding const &b)
{
    const std::string source = _AovSetting(b, "sourceName");
    const std::string type = _AovSetting(b, "sourceType");
    if (source.empty()) {
        if (b.aovName == HdAovTokens->color)
            return _AovKind::Color;
        if (b.aovName == HdAovTokens->depth)
            return _AovKind::Depth;
        if (b.aovName == HdAovTokens->primId)
            return _AovKind::PrimId;
        if (b.aovName == HdAovTokens->instanceId)
            return _AovKind::InstanceId;
        return _AovKind::Other;
    }
    if (type == "lpe") {
        // The beauty as a light path expression: "C.*L", "C.*[LO]", "CO*[LO]"...
        std::string e;
        for (char c : source)
            if (!isspace((unsigned char)c))
                e += c;
        if (_BeautyLpe(e))
            return _AovKind::Color;
        return _LpeAov(e) || !_LightGroupAov(e).empty() || !_ExpressionAov(e).empty() ? _AovKind::Lpe : _AovKind::Other;
    }
    if (source == "C" || source == "Ci" || source == "color" || source == "beauty" ||
        source == HdAovTokens->color.GetString())
        return _AovKind::Color;
    if (source == "P" || source == "__bake_P")
        return _AovKind::P;
    if (source == "Oc" || source == "punkray:occlusion")
        return _AovKind::Occlusion;
    if (source == "Af")
        return _AovKind::Coverage;
    int bakeN;
    if (_BakeMapAov(source, &bakeN))
        return _AovKind::BakeMap;
    if (source == "N")
        return _AovKind::N;
    if (source == "Ng")
        return _AovKind::Ng;
    if (source == "albedo")
        return _AovKind::Albedo;
    if (source == "uv" || source == "st")
        return _AovKind::UV;
    if (_ThroughAov(source))
        return _AovKind::Through;
    if (source == "Pz" || source == "depth")
        return _AovKind::CamDepth;
    for (const char *d : _diagAovs)
        if (source == d)
            return _AovKind::Diag;
    for (const char *a : _lpeAovs)
        if (source == a)
            return _AovKind::Lpe;
    if (!_LightGroupAov(source).empty())
        return _AovKind::Lpe;
    if (source == HdAovTokens->primId.GetString())
        return _AovKind::PrimId;
    if (source == HdAovTokens->instanceId.GetString())
        return _AovKind::InstanceId;
    return _AovKind::Other;
}

// GPUPLAN L10.2: the name a bake's image filters know a render var by
// (driver:parameters:aov:name, else the binding's name).
static std::string _BakeVarName(HdRenderPassAovBinding const &b)
{
    std::string n = _AovSetting(b, "driver:parameters:aov:name");
    return n.empty() ? b.aovName.GetString() : n;
}

// The image filters of a texture bake (Karma's karma:global:imagefilter), or
// "" when not baking.
std::string HdPunkRayRenderPass::_BakeFilters() const
{
    static const TfToken modeTok("karma:global:bake_mode"),
        filterTok("karma:global:imagefilter");
    if (_delegate->GetSetting<std::string>(modeTok, "").empty())
        return {};
    return _delegate->GetSetting<std::string>(filterTok, "");
}

void HdPunkRayRenderPass::_ToNdcDepth(std::vector<float> *zs, GfMatrix4d const &proj)
{
    const double a = proj[2][2], b = proj[3][2], c = proj[2][3], d = proj[3][3];
    for (float &z : *zs) {
        if (!std::isfinite(z)) {
            z = 1.f;
            continue;
        }
        const double zv = -double(z);
        const double w = zv * c + d;
        const double ndc = w != 0 ? (zv * a + b) / w : 1.0;
        z = float(std::min(1.0, std::max(0.0, 0.5 * ndc + 0.5)));
    }
    if (HdPunkRay_ReversedDepth())
        for (float &z : *zs)
            z = 1.f - z;
}

void HdPunkRayRenderPass::_Execute(HdRenderPassStateSharedPtr const &state,
                                TfTokenVector const &renderTags)
{
    // Houdini op: images whose COP changed are rewritten in place; then the
    // scene version moves and pbrt restarts below.
    _delegate->PollHoudiniImages();

    // Find the color AOV.
    HdPunkRayRenderBuffer *color = nullptr, *depth = nullptr;
    std::string colorVar;
    // GPUPLAN L15.1: buffers filled from pbrt's AOVs (and camera depth), with
    // the value where nothing was hit for camera depth.
    struct AovOut {
        HdPunkRayRenderBuffer *pb;
        _AovKind kind;
        float noHit;
        std::string name;  // pbrt's AOV
        int n;
        std::string var;  // the render var (bake filters name these)
    };
    std::vector<AovOut> aovOuts;
    std::vector<std::string> lpes;
    std::vector<std::string> aovNames;
    bool wantCoverage = false;
    HdPunkRayRenderBuffer *primId = nullptr, *instanceId = nullptr;
    HdRenderPassAovBindingVector bindings = state->GetAovBindings();
    static const bool debug = HdPunkRay_HasEnv("DEBUG");
    if (debug) {
        const CameraUtilFraming &fr = state->GetFraming();
        fprintf(stderr, "hdPunkRay execute: %zu bindings, framing valid %d dw %d,%d %dx%d\n",
                bindings.size(), int(fr.IsValid()), fr.dataWindow.GetMinX(),
                fr.dataWindow.GetMinY(), fr.dataWindow.GetWidth(), fr.dataWindow.GetHeight());
        for (auto &b : bindings) {
            HdRenderBuffer *rb = b.renderBuffer;
            if (!rb && !b.renderBufferId.IsEmpty())
                rb = static_cast<HdRenderBuffer *>(GetRenderIndex()->GetBprim(
                    HdPrimTypeTokens->renderBuffer, b.renderBufferId));
            fprintf(stderr, "  aov %s id %s rb %p ours %d fmt %d %ux%u clear %s\n",
                    b.aovName.GetText(), b.renderBufferId.GetText(), (void *)rb,
                    int(dynamic_cast<HdPunkRayRenderBuffer *>(rb) != nullptr),
                    rb ? int(rb->GetFormat()) : -1, rb ? rb->GetWidth() : 0,
                    rb ? rb->GetHeight() : 0, TfStringify(b.clearValue).c_str());
            for (auto const &kv : b.aovSettings)
                fprintf(stderr, "    %s = %s\n", kv.first.GetText(),
                        TfStringify(kv.second).c_str());
        }
    }
    for (auto &b : bindings) {
        HdRenderBuffer *rb = b.renderBuffer;
        if (!rb && !b.renderBufferId.IsEmpty())
            rb = static_cast<HdRenderBuffer *>(GetRenderIndex()->GetBprim(
                HdPrimTypeTokens->renderBuffer, b.renderBufferId));
        auto *pb = dynamic_cast<HdPunkRayRenderBuffer *>(rb);
        if (!pb)
            continue;
        const _AovKind kind = _ClassifyAov(b);
        int nComp = 0;
        if (std::string name = _PbrtAov(kind, b, &nComp); !name.empty()) {
            // An expression: pbrt's name for it is its number; aovNames has "punkray:lpe:<number>=<expression>".
            if (name.compare(0, 4, "lpe:") == 0) {
                const std::string e = name.substr(4);
                size_t i = std::find(lpes.begin(), lpes.end(), e) - lpes.begin();
                name = "punkray:lpe:" + std::to_string(i);
                aovOuts.push_back({pb, kind, 0.f, name, nComp, _BakeVarName(b)});
                if (i == lpes.size()) {
                    lpes.push_back(e);
                    aovNames.push_back(name + "=" + e);
                }
                continue;
            }
            aovOuts.push_back({pb, kind, 0.f, name, nComp, _BakeVarName(b)});
            if (std::find(aovNames.begin(), aovNames.end(), name) == aovNames.end())
                aovNames.push_back(name);
            continue;
        }
        if (kind == _AovKind::CamDepth && HdGetComponentCount(pb->GetFormat()) == 1) {
            float noHit = std::numeric_limits<float>::infinity();
            if (b.clearValue.IsHolding<float>())
                noHit = b.clearValue.UncheckedGet<float>();
            aovOuts.push_back({pb, kind, noHit, std::string(), 1, _BakeVarName(b)});
            continue;
        }
        if (kind == _AovKind::Coverage) {
            wantCoverage = true;
            aovOuts.push_back({pb, kind, 0.f, std::string(), 1, _BakeVarName(b)});
            continue;
        }
        if (kind == _AovKind::Color && !color) {
            color = pb;
            colorVar = _BakeVarName(b);
        }
        else if (kind == _AovKind::Depth && !depth &&
                 HdGetComponentCount(pb->GetFormat()) == 1 &&
                 HdGetComponentFormat(pb->GetFormat()) == HdFormatFloat32) {
            depth = pb;
            if (!pb->IsConverged()) {
                float far = HdPunkRay_FarDepth();
                pb->Clear(&far, 1);
                pb->SetConverged(true);
            }
        } else if ((kind == _AovKind::PrimId || kind == _AovKind::InstanceId) &&
                   HdGetComponentCount(pb->GetFormat()) == 1 &&
                   HdGetComponentFormat(pb->GetFormat()) == HdFormatInt32) {
            // Selection: the ids of the nearest hit, streamed back by pbrt.
            (kind == _AovKind::PrimId ? primId : instanceId) = pb;
            if (!pb->IsConverged()) {
                float none = -1.f;
                pb->Clear(&none, 1);
                pb->SetConverged(true);
            }
        } else if (!pb->IsConverged()) {
            // Unsupported AOV: fill it with its clear value once.
            // Only render vars (husk, render settings) are reported; Hydra's own
            // buffers without a sourceName (elementId, edgeId... for picking) aren't.
            auto src = b.aovSettings.find(TfToken("sourceName"));
            if (kind == _AovKind::Other && src != b.aovSettings.end()) {
                const std::string source = TfStringify(src->second);
                PUNKRAY_WARN("hdPunkRay: render var %s (%s) isn't supported yet; it keeps "
                             "its clear value", b.aovName.GetText(), source.c_str());
            }
            if (b.clearValue.IsHolding<int>()) {
                float v = float(b.clearValue.UncheckedGet<int>());
                pb->Clear(&v, 1);
            } else if (b.clearValue.IsHolding<float>()) {
                float v = b.clearValue.UncheckedGet<float>();
                pb->Clear(&v, 1);
            } else if (b.clearValue.IsHolding<GfVec4f>()) {
                GfVec4f v = b.clearValue.UncheckedGet<GfVec4f>();
                pb->Clear(v.data(), 4);
            } else {
                float z[4] = {0, 0, 0, 0};
                pb->Clear(z, 4);
            }
            pb->SetConverged(true);
        }
    }
    // Render vars without a beauty (a Karma bake's utility maps, one product
    // each) still render; the first one sets the size.
    HdPunkRayRenderBuffer *ref = color ? color : aovOuts.empty() ? nullptr : aovOuts[0].pb;
    if (!ref) {
        _converged = true;
        return;
    }

    GfRect2i dw;
    const CameraUtilFraming &framing = state->GetFraming();
    if (framing.IsValid())
        dw = framing.dataWindow;
    else
        dw = GfRect2i(GfVec2i(0), int(ref->GetWidth()), int(ref->GetHeight()));
    const int w = dw.GetWidth(), h = dw.GetHeight();

    const GfMatrix4d view = state->GetWorldToViewMatrix();
    const GfMatrix4d proj = state->GetProjectionMatrix();
    const int sceneVersion = _delegate->GetRenderParam()
                                 ? static_cast<HdPunkRayRenderParam *>(_delegate->GetRenderParam())
                                       ->sceneVersion.load()
                                 : 0;
    const int settingsVersion = _delegate->GetRenderSettingsVersion();

    // Depth of field from the active camera (USD: fStop 0 = off). HdCamera
    // already converts focal length to world units; pbrt's thin lens wants
    // the aperture radius, focalLength / (2 fStop).
    HdPunkRayLens lens;
    GfVec2f shutter(0.f, 0.f);
    bool blurDefault = false;
    if (HdCamera const *cam = state->GetCamera()) {
        // Motion blur over the camera shutter (frames relative to now).
        const bool allowed =
            !_delegate->GetSetting<bool>(HdRenderSettingsPrimTokens->disableMotionBlur, false);
        blurDefault =
            allowed && _delegate->GetSetting<bool>(HdPunkRaySettingsTokens->motionBlur, true);
        const bool blur = blurDefault || (allowed && _delegate->AnyOwnBlur());
        if (blur && cam->GetShutterOpen() < cam->GetShutterClose())
            shutter = GfVec2f(float(cam->GetShutterOpen()), float(cam->GetShutterClose()));
        const bool ortho = std::fabs(proj[3][3] - 1.0) < 1e-6;
        const bool enabled =
            _delegate->GetSetting<bool>(HdPunkRaySettingsTokens->depthOfField, true) &&
            !_delegate->GetSetting<bool>(HdRenderSettingsPrimTokens->disableDepthOfField, false);
        if (enabled && !ortho && cam->GetFStop() > 0.f && cam->GetFocusDistance() > 0.f &&
            cam->GetFocalLength() > 0.f) {
            lens.lensRadius = cam->GetFocalLength() / (2.f * cam->GetFStop());
            lens.focusDistance = cam->GetFocusDistance();
        }
        if (auto *pcam = dynamic_cast<HdPunkRayCamera const *>(cam)) {
            lens.sensor = pcam->GetSensorParams();
            lens.filmExposure = pcam->GetFilmExposure();
            // GPUPLAN L6.5: a real lens. Per the USD spec, focal length and
            // apertures are tenths of a scene unit (Hydra hands them over in
            // scene units); lens files and pbrt's realistic camera are metric and
            // need a meters scene, so 1 scene unit = 1000 mm. The film is the
            // camera's horizontal aperture at the image's aspect.
            if (!ortho && !(lens.lensFile = pcam->GetLensFile()).empty()) {
                lens.aperture = pcam->GetApertureShape();
                lens.fStop = cam->GetFStop();
                lens.focalLengthMm = 1000.f * cam->GetFocalLength();
                lens.focusDistance = cam->GetFocusDistance() > 0.f ? cam->GetFocusDistance() : 10.f;
                const float hAp = 1000.f * cam->GetHorizontalAperture();
                const float aspect = float(dw.GetHeight()) / std::max(1, dw.GetWidth());
                lens.filmDiagonalMm = hAp * std::sqrt(1.f + aspect * aspect);
                lens.lensRadius = 0.f;  // the lens file replaces the thin lens
            }
        }
        if (debug)
            fprintf(stderr, "hdPunkRay camera %s: fStop %g focusDistance %g focalLength %g -> "
                            "lensradius %g\n",
                    cam->GetId().GetText(), cam->GetFStop(), cam->GetFocusDistance(),
                    cam->GetFocalLength(), lens.lensRadius);
        if (debug)
            fprintf(stderr, "hdPunkRay camera shutter %g..%g -> %g..%g\n", cam->GetShutterOpen(),
                    cam->GetShutterClose(), shutter[0], shutter[1]);
    }
    // Camera exposure (UsdGeomCamera exposure, exposure:iso/time/fStop/
    // responsivity): the image is multiplied by the camera's linear exposure
    // scale when Hydra enables exposure compensation for the pass (the
    // default) and the enableExposureCompensation render setting is on, as
    // in USD's reference renderer.
    float exposureScale = 1.f;
    if (HdCamera const *cam = state->GetCamera())
        if (state->GetEnableExposureCompensation() &&
            _delegate->GetSetting<bool>(HdRenderSettingsTokens->enableExposureCompensation,
                                        true))
            exposureScale = cam->GetLinearExposureScale();
    if (!(exposureScale > 0.f) || !std::isfinite(exposureScale))
        exposureScale = 1.f;
    if (debug)
        fprintf(stderr, "hdPunkRay camera exposure scale %g\n", exposureScale);

    // Camera motion: the views at shutter open and close from the camera's
    // transform samples C(t): view(t) = C(t)^-1 * C(0) * view (= C(t)^-1 when
    // the view is the camera's own; keeps any extra viewport transform).
    GfMatrix4d viewOpen = view, viewClose = view;
    if (blurDefault && shutter[0] < shutter[1]) {
        if (auto *pc = dynamic_cast<HdPunkRayCamera const *>(state->GetCamera())) {
            const HdTimeSampleArray<GfMatrix4d, 4> sa = pc->GetTransformSamples();
            if (sa.count > 1) {
                const GfMatrix4d c0 = HdPunkRay_XformAt(sa, 0.f);
                viewOpen = HdPunkRay_XformAt(sa, shutter[0]).GetInverse() * c0 * view;
                viewClose = HdPunkRay_XformAt(sa, shutter[1]).GetInverse() * c0 * view;
            }
        }
    }
    // The prims keep time samples around the current frame; a new shutter
    // only means writing the scene again.
    const bool shutterChanged =
        shutter != _delegate->GetShutter() || blurDefault != _delegate->GetBlurDefault();
    _delegate->SetShutter(shutter);
    _delegate->SetBlurDefault(blurDefault);

    const bool changed = sceneVersion != _lastSceneVersion ||
                         settingsVersion != _lastSettingsVersion || view != _view ||
                         proj != _proj || lens != _lens || shutterChanged ||
                         viewClose != _viewClose || exposureScale != _exposureScale ||
                         dw != _dataWindow ||
                         renderTags != _renderTags || aovNames != _aovNames ||
                         wantCoverage != _wantCoverage;
    if (changed) {
        _pending = true;
        _lastSceneVersion = sceneVersion;
        _lastSettingsVersion = settingsVersion;
        _view = view;
        _proj = proj;
        _lens = lens;
        _viewClose = viewClose;
        _exposureScale = exposureScale;
        _viewOpen = viewOpen;
        _dataWindow = dw;
        _renderTags = renderTags;
        _aovNames = aovNames;
        _wantCoverage = wantCoverage;
        _changeTime = _Now();
        ref->SetConverged(false);
    }
    // Debounce: while the camera is moving every frame, don't restart pbrt
    // more often than every 100 ms.
    if (_pending && (!_started || _Now() - _lastStart > 0.1)) {
        _pending = false;
        _delegate->SetWantCoverage(_wantCoverage);
        _started = _delegate->StartRender(GetRenderIndex(), _viewOpen, _proj, w, h,
                                          _renderTags, _lens, &_viewClose, _exposureScale,
                                          _aovNames);
        _lastStart = _Now();
        _imageVersion = 0;
    }

    punkray::PbrtSession &session = _delegate->GetSession();
    // Read before the snapshot: the session loads pbrt's final image (a new
    // version) and only then marks the render finished, so "finished" seen here
    // means the snapshot below has the final image. Read after it, a render
    // ending in between was reported converged with its last progressive
    // image (a final render then kept that: Blender's text path, 2026-12-04).
    const bool finished = session.IsFinished();
    int iw = 0, ih = 0;
    const bool wantIds = primId || instanceId;
    bool wantCamDepth = false;
    for (const AovOut &o : aovOuts)
        wantCamDepth |= o.kind == _AovKind::CamDepth;
    if (session.Snapshot(&_image, &iw, &ih, &_imageVersion,
                         depth || wantCamDepth ? &_depth : nullptr,
                         wantIds ? &_primIds : nullptr, wantIds ? &_instanceIds : nullptr,
                         &_alpha)) {
        if (debug)
            fprintf(stderr, "hdPunkRay snapshot %dx%d (want %dx%d) v%llu\n", iw, ih, w, h,
                    (unsigned long long)_imageVersion);
        if (iw == w && ih == h) {
            // Coverage is sent when the scene has no environment the camera sees
            // (pbrt's color is then already premultiplied: escaped rays are black),
            // or when a coverage AOV is bound.
            const bool hasAlpha = _alpha.size() == size_t(iw) * ih;
            // (With a visible environment the coverage is only for the "Af" AOV.)
            const bool colorAlpha = hasAlpha && _delegate->ColorHasCoverage();
            const size_t np = size_t(iw) * ih;
            // GPUPLAN L15.1: render vars from pbrt's AOVs, and camera depth
            // (before the viewport's depth turns _depth into NDC). Gathered
            // first: a texture bake's image filters (GPUPLAN L10.2, Karma's
            // padding and range shifts) work on all of them.
            std::vector<std::vector<float>> outData(aovOuts.size());
            std::vector<int> outN(aovOuts.size(), 0);
            if (!aovOuts.empty() && !_aovNames.empty())
                session.SnapshotAovs(&_aovData);
            for (size_t j = 0; j < aovOuts.size(); ++j) {
                const AovOut &o = aovOuts[j];
                std::vector<float> &d = outData[j];
                int n = 1;
                if (o.kind == _AovKind::CamDepth) {
                    if (_depth.size() != np)
                        continue;
                    d.resize(np);
                    for (size_t i = 0; i < np; ++i)
                        d[i] = std::isfinite(_depth[i]) ? _depth[i] : o.noHit;
                } else if (o.kind == _AovKind::Coverage) {
                    d.assign(np, 1.f);
                    if (hasAlpha)
                        d = _alpha;
                } else {
                    const std::string &name = o.name;
                    n = o.n;
                    d.assign(np * n, 0.f);
                    bool have = true;
                    for (int c = 0; c < n && have; ++c) {
                        auto it = _aovData.find(name + "." + std::to_string(c));
                        have = it != _aovData.end() && it->second.size() == np;
                        if (have)
                            for (size_t i = 0; i < np; ++i)
                                d[i * n + c] = it->second[i];
                    }
                    if (!have) {
                        d.clear();
                        continue;
                    }
                }
                outN[j] = n;
            }
            std::vector<float> rgb = _image;
            const std::string filters = _BakeFilters();
            if (!filters.empty()) {
                std::vector<HdPunkRayBakeImage> images;
                images.push_back({colorVar, &rgb, 3, false});
                for (size_t j = 0; j < aovOuts.size(); ++j)
                    if (outN[j] > 0 && aovOuts[j].kind != _AovKind::CamDepth)
                        images.push_back({aovOuts[j].var, &outData[j], outN[j],
                                          aovOuts[j].kind == _AovKind::Coverage});
                HdPunkRay_ApplyBakeFilters(filters, iw, ih,
                                           hasAlpha ? _alpha : std::vector<float>(), images);
            }
            if (color)
                color->WriteRGB(rgb.data(), iw, ih, dw.GetMinX(), dw.GetMinY(),
                                colorAlpha ? _alpha.data() : nullptr);
            for (size_t j = 0; j < aovOuts.size(); ++j) {
                const AovOut &o = aovOuts[j];
                int n = outN[j];
                if (n == 0)
                    continue;
                std::vector<float> *d = &outData[j];
                // A scalar map (occlusion, coverage) fills a color buffer's RGB.
                const int comps = int(HdGetComponentCount(o.pb->GetFormat()));
                if (n == 1 && comps > 1 &&
                    (o.kind == _AovKind::Occlusion || o.kind == _AovKind::Coverage ||
                     o.kind == _AovKind::BakeMap)) {
                    const int m = std::min(comps, 3);
                    _aovScratch.resize(np * m);
                    for (size_t i = 0; i < np; ++i)
                        for (int c = 0; c < m; ++c)
                            _aovScratch[i * m + c] = (*d)[i];
                    d = &_aovScratch;
                    n = m;
                }
                o.pb->WriteChannels(d->data(), n, iw, ih, dw.GetMinX(), dw.GetMinY());
            }
            if (depth && _depth.size() == size_t(iw) * ih) {
                if (debug) {
                    float lo = 1e30f, hi = -1e30f; size_t hits = 0;
                    for (float z : _depth) if (std::isfinite(z)) { lo = std::min(lo, z); hi = std::max(hi, z); ++hits; }
                    fprintf(stderr, "hdPunkRay depth: %zu hits, cam z %g..%g\n", hits, lo, hi);
                }
                _ToNdcDepth(&_depth, _proj);
                if (debug) {
                    float lo = 2, hi = -1;
                    for (float z : _depth) { lo = std::min(lo, z); hi = std::max(hi, z); }
                    fprintf(stderr, "hdPunkRay depth: ndc01 %g..%g\n", lo, hi);
                }
                depth->WriteFloat(_depth.data(), iw, ih, dw.GetMinX(), dw.GetMinY());
            }
            // Ids are exact integers in float (pbrt sends them that way).
            if (primId && _primIds.size() == size_t(iw) * ih)
                primId->WriteFloat(_primIds.data(), iw, ih, dw.GetMinX(), dw.GetMinY());
            if (instanceId && _instanceIds.size() == size_t(iw) * ih)
                instanceId->WriteFloat(_instanceIds.data(), iw, ih, dw.GetMinX(),
                                       dw.GetMinY());
            if (debug && wantIds) {
                std::set<int> ids;
                for (float f : _primIds) ids.insert(int(f));
                fprintf(stderr, "hdPunkRay ids: %zu primIds:", _primIds.size());
                for (int id : ids) fprintf(stderr, " %d", id);
                fprintf(stderr, "\n");
            }
        }
    }

    _converged = !_pending && (!_started || finished);
    if (color)
        color->SetConverged(_converged);
    for (const AovOut &o : aovOuts)
        o.pb->SetConverged(_converged);
}

PXR_NAMESPACE_CLOSE_SCOPE
