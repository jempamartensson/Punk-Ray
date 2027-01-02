// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Shared by the geometry rprims (mesh, curves, points).
#include "hdPunkRay.h"
#include "env.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/base/gf/transform.h"
#include "pxr/base/gf/rotation.h"
#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/bbox3d.h"

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens, (displayColor)(displayOpacity)
                         ((pbrtIrReflectance, "pbrt:irReflectance"))
                         ((pbrtIrReflectanceSop, "pbrt_irReflectance"))
                         ((pbrtReflSpectrum, "pbrt:reflectanceSpectrum"))
                         ((pbrtReflSpectrumSop, "pbrt_reflectanceSpectrum"))
                         ((pbrtLightGroup, "pbrt:lightGroup"))
                         ((pbrtLightGroupSop, "pbrt_lightGroup"))
                         ((pbrtDicingRate, "pbrt:dicingRate"))
                         ((pbrtDicingRateSop, "pbrt_dicingRate"))
                         ((pbrtDicingMaxTriangles, "pbrt:dicingMaxTriangles"))
                         ((pbrtDicingMaxTrianglesSop, "pbrt_dicingMaxTriangles"))
                         ((karmaDicingQuality, "karma:object:dicingquality"))
                         ((karmaDielectricPriority, "karma:object:dielectricpriority"))
                         ((karmaRenderVisibility, "karma:object:rendervisibility"))
                         ((pbrtDielectricPriority, "pbrt:dielectricPriority"))
                         ((pbrtDielectricPrioritySop, "pbrt_dielectricPriority")));

namespace {

template <typename T>
bool _Flatten(VtValue *v, VtIntArray const &indices)
{
    if (!v->IsHolding<VtArray<T>>())
        return false;
    const VtArray<T> &src = v->UncheckedGet<VtArray<T>>();
    VtArray<T> out(indices.size());
    for (size_t i = 0; i < indices.size(); ++i) {
        int k = indices[i];
        out[i] = (k >= 0 && size_t(k) < src.size()) ? src[k] : T();
    }
    *v = VtValue(out);
    return true;
}

// Get a primvar, expanding indexed primvars to one value per element.
VtValue _GetFlat(HdSceneDelegate *sd, SdfPath const &id, TfToken const &name)
{
    VtIntArray indices;
    VtValue v = sd->GetIndexedPrimvar(id, name, &indices);
    if (v.IsEmpty())
        return sd->Get(id, name);
    if (!indices.empty()) {
        _Flatten<GfVec3f>(&v, indices) || _Flatten<GfVec2f>(&v, indices) ||
            _Flatten<float>(&v, indices);
    }
    return v;
}

// The first value of a text primvar.
std::string _Text(VtValue const &v)
{
    if (v.IsHolding<std::string>())
        return v.UncheckedGet<std::string>();
    if (v.IsHolding<TfToken>())
        return v.UncheckedGet<TfToken>().GetString();
    if (v.IsHolding<VtStringArray>() && !v.UncheckedGet<VtStringArray>().empty())
        return v.UncheckedGet<VtStringArray>()[0];
    return {};
}

// The first value of a scalar primvar, `fallback` if it has none.
float _Scalar(VtValue const &v, float fallback)
{
    if (v.IsHolding<float>())
        return v.UncheckedGet<float>();
    if (v.IsHolding<double>())
        return (float)v.UncheckedGet<double>();
    if (v.IsHolding<int>())
        return (float)v.UncheckedGet<int>();
    if (v.IsHolding<bool>())
        return v.UncheckedGet<bool>() ? 1.f : 0.f;
    if (v.IsHolding<VtBoolArray>() && !v.UncheckedGet<VtBoolArray>().empty())
        return v.UncheckedGet<VtBoolArray>()[0] ? 1.f : 0.f;
    if (v.IsHolding<VtFloatArray>() && !v.UncheckedGet<VtFloatArray>().empty())
        return v.UncheckedGet<VtFloatArray>()[0];
    if (v.IsHolding<VtDoubleArray>() && !v.UncheckedGet<VtDoubleArray>().empty())
        return (float)v.UncheckedGet<VtDoubleArray>()[0];
    if (v.IsHolding<VtIntArray>() && !v.UncheckedGet<VtIntArray>().empty())
        return (float)v.UncheckedGet<VtIntArray>()[0];
    return fallback;
}

}  // namespace

HdPunkRayPrimvar HdPunkRay_FindPrimvar(HdSceneDelegate *sd, SdfPath const &id,
                                 const std::vector<TfToken> &names, bool anyVec2)
{
    static const HdInterpolation interps[] = {
        HdInterpolationFaceVarying, HdInterpolationVertex, HdInterpolationVarying,
        HdInterpolationUniform, HdInterpolationConstant};
    for (const TfToken &name : names)
        for (HdInterpolation interp : interps)
            for (const HdPrimvarDescriptor &pv : sd->GetPrimvarDescriptors(id, interp))
                if (pv.name == name)
                    return {_GetFlat(sd, id, pv.name), interp, true};
    if (anyVec2) {
        for (HdInterpolation interp : {HdInterpolationFaceVarying, HdInterpolationVertex,
                                       HdInterpolationVarying})
            for (const HdPrimvarDescriptor &pv : sd->GetPrimvarDescriptors(id, interp)) {
                VtValue v = _GetFlat(sd, id, pv.name);
                if (v.IsHolding<VtVec2fArray>())
                    return {v, interp, true};
            }
    }
    return {};
}

// A primvar value as `width` floats per element (fewer components are
// broadcast from one, else padded with zeros).
bool HdPunkRay_FlattenPrimvar(const VtValue &v, int width, std::vector<float> *out)
{
    out->clear();
    auto put = [&](const float *c, int n) {
        for (int k = 0; k < width; ++k)
            out->push_back(k < n ? c[k] : n == 1 ? c[0] : 0.f);
    };
    auto putArray = [&](auto const &arr, int n) {
        for (const auto &e : arr) {
            float c[4] = {0, 0, 0, 0};
            if constexpr (std::is_arithmetic_v<std::decay_t<decltype(e)>>)
                c[0] = float(e);
            else
                for (int k = 0; k < n; ++k)
                    c[k] = float(e[k]);
            put(c, n);
        }
    };
    if (v.IsHolding<VtFloatArray>()) putArray(v.UncheckedGet<VtFloatArray>(), 1);
    else if (v.IsHolding<VtDoubleArray>()) putArray(v.UncheckedGet<VtDoubleArray>(), 1);
    else if (v.IsHolding<VtIntArray>()) putArray(v.UncheckedGet<VtIntArray>(), 1);
    else if (v.IsHolding<VtVec2fArray>()) putArray(v.UncheckedGet<VtVec2fArray>(), 2);
    else if (v.IsHolding<VtVec3fArray>()) putArray(v.UncheckedGet<VtVec3fArray>(), 3);
    else if (v.IsHolding<VtVec4fArray>()) putArray(v.UncheckedGet<VtVec4fArray>(), 4);
    else if (v.IsHolding<VtVec3dArray>()) putArray(v.UncheckedGet<VtVec3dArray>(), 3);
    else if (v.IsHolding<float>()) { float c = v.UncheckedGet<float>(); put(&c, 1); }
    else if (v.IsHolding<double>()) { float c = float(v.UncheckedGet<double>()); put(&c, 1); }
    else if (v.IsHolding<int>()) { float c = float(v.UncheckedGet<int>()); put(&c, 1); }
    else if (v.IsHolding<GfVec2f>()) put(v.UncheckedGet<GfVec2f>().data(), 2);
    else if (v.IsHolding<GfVec3f>()) put(v.UncheckedGet<GfVec3f>().data(), 3);
    else if (v.IsHolding<GfVec4f>()) put(v.UncheckedGet<GfVec4f>().data(), 4);
    else return false;
    return !out->empty();
}

bool HdPunkRay_FetchPrimvar(HdSceneDelegate *sd, SdfPath const &id, std::string const &name,
                         int width, HdInterpolation *interp, std::vector<float> *vals,
                         bool *unsupported)
{
    if (unsupported)
        *unsupported = false;
    if (!sd)
        return false;
    // Object-space P (HdPunkRay_ObjectPPrimvar) is the rest position where the
    // prim has one ("rest", Houdini's, then "Pref"): it stays put when the
    // points deform. Otherwise the points themselves (GPUPLAN L12.2).
    std::vector<TfToken> tokens;
    if (name == HdPunkRay_ObjectPPrimvar)
        tokens = {TfToken("rest"), TfToken("Pref"), HdTokens->points};
    else if (name == HdPunkRay_ObjectNPrimvar)
        tokens = {HdTokens->normals};
    else if (name == "Cd")
        tokens = {TfToken(name), HdTokens->displayColor};
    else
        tokens = {TfToken(name)};
    TfToken token = tokens.front();
    *interp = HdInterpolationCount;
    for (const TfToken &t : tokens) {
        for (int i = 0; i < HdInterpolationCount && *interp == HdInterpolationCount; ++i)
            for (const HdPrimvarDescriptor &d : sd->GetPrimvarDescriptors(id, HdInterpolation(i)))
                if (d.name == t)
                    *interp = HdInterpolation(i);
        if (*interp != HdInterpolationCount) {
            token = t;
            break;
        }
    }
    if (*interp == HdInterpolationCount)
        return false;
    if (!HdPunkRay_FlattenPrimvar(sd->Get(id, token), width, vals)) {
        if (unsupported)
            *unsupported = true;
        return false;
    }
    return true;
}

std::string HdPunkRay_ShapePrimvarParams(std::vector<std::pair<std::string, int>> const &names,
                                      std::vector<std::vector<float>> const &values, int count)
{
    std::ostringstream os;
    os << " \"string punkrayshapeprimvars\" [";
    for (const auto &n : names)
        os << " " << HdPunkRay_Quote(n.first) << " \"" << n.second << "\"";
    os << " ]";
    if (count != 1)
        os << " \"integer punkrayshapeprimvarcount\" " << count;
    os << " \"float punkrayshapeprimvarvalues\" [";
    char buf[32];
    for (const auto &v : values)
        for (float f : v) {
            snprintf(buf, sizeof(buf), " %.7g", f);
            os << buf;
        }
    os << " ]";
    return os.str();
}

std::vector<std::string> HdPunkRayGeom::_ConstantShapePrimvars(PrimvarList const &pvs,
                                                            std::set<std::string> *found) const
{
    PrimvarList names;
    std::vector<std::vector<float>> values;
    for (const auto &pv : pvs) {
        HdInterpolation interp;
        std::vector<float> v;
        // A prim without points (a sphere, a cylinder): the rows of its object
        // from world transform, from which a graph makes the object position.
        if (TfStringStartsWith(pv.first, HdPunkRay_ObjectRowPrimvar) && pv.second == 4 &&
            _xform.count > 0) {
            const int k = pv.first.back() - '0';
            if (k < 0 || k > 2)
                continue;
            const GfMatrix4d inv = _xform.values[0].GetInverse();
            names.push_back(pv);
            values.push_back({float(inv[0][k]), float(inv[1][k]), float(inv[2][k]), float(inv[3][k])});
            found->insert(pv.first);
            continue;
        }
        if (!HdPunkRay_FetchPrimvar(_sd, _Prim().GetId(), pv.first, pv.second, &interp, &v) ||
            v.size() < size_t(pv.second))
            continue;
        v.resize(pv.second);  // constant (or the first element of another)
        names.push_back(pv);
        values.push_back(std::move(v));
        found->insert(pv.first);
    }
    if (names.empty())
        return {};
    return {HdPunkRay_ShapePrimvarParams(names, values, 1)};
}

std::string const &HdPunkRayGeom::_ShapePv(size_t i) const
{
    static const std::string none;
    if (_shapePv.size() == 1)
        return _shapePv[0];
    return i < _shapePv.size() ? _shapePv[i] : none;
}

GfVec3f HdPunkRay_AverageColor(VtValue const &v, bool *ok)
{
    *ok = false;
    if (v.IsHolding<VtVec3fArray>()) {
        const VtVec3fArray &a = v.UncheckedGet<VtVec3fArray>();
        if (a.empty())
            return GfVec3f(0.18f);
        GfVec3d sum(0);
        for (const GfVec3f &c : a)
            sum += GfVec3d(c);
        *ok = true;
        return GfVec3f(sum / double(a.size()));
    }
    if (v.IsHolding<GfVec3f>()) {
        *ok = true;
        return v.UncheckedGet<GfVec3f>();
    }
    return GfVec3f(0.18f);
}


HdPunkRayGeom::HdPunkRayGeom(HdPunkRayRenderDelegate *delegate) : _delegate(delegate)
{
    _delegate->Register(this);
}

HdPunkRayGeom::~HdPunkRayGeom()
{
    _delegate->Unregister(this);
    if (_ownBlur > 0)
        _delegate->CountOwnBlur(-1);
    _ForgetPrimvarFiles();
}

bool HdPunkRay_WritePlyData(const std::string &path, const std::string &comment,
                            const HdPunkRayPlyData &d)
{
    static const std::vector<GfVec3f> noN;
    static const std::vector<GfVec2f> noUV;
    return d.P && d.indices &&
           HdPunkRay_WritePlyFile(path, comment, *d.P, d.N ? *d.N : noN, d.uv ? *d.uv : noUV,
                                  *d.indices);
}

bool HdPunkRayGeom::_Buffers() const
{
    static const bool on = HdPunkRay_Getenv("MESH_BUFFERS", "1") != "0";
    return on && _writeCtx && _writeCtx->buffers;
}

std::string HdPunkRayGeom::_Buffer(const std::string &param, const std::string &name,
                                   punkray::SessionBuffer::Type type, size_t count,
                                   std::shared_ptr<const void> data) const
{
    const std::string full = _writeCtx->namePrefix + name;
    _writeCtx->buffers->push_back({full, type, count, std::move(data)});
    return " \"buffer " + param + "\" " + HdPunkRay_Quote(full);
}

template <typename T>
static std::shared_ptr<const void> HdPunkRay_Data(const std::shared_ptr<const std::vector<T>> &v)
{
    return std::shared_ptr<const void>(v, v->data());
}

std::string HdPunkRayGeom::_PlyBufferShape(const HdPunkRayPlyData &d, const std::string &tag) const
{
    using B = punkray::SessionBuffer;
    std::string s = "Shape \"plymesh\"";
    s += _Buffer("P", tag + "P", B::Point3, d.P->size(), HdPunkRay_Data(d.P));
    s += _Buffer("indices", tag + "indices", B::Int, d.indices->size(), HdPunkRay_Data(d.indices));
    if (d.N)
        s += _Buffer("N", tag + "N", B::Normal3, d.N->size(), HdPunkRay_Data(d.N));
    if (d.uv)
        s += _Buffer("uv", tag + "uv", B::Point2, d.uv->size(), HdPunkRay_Data(d.uv));
    return s;
}

std::string HdPunkRayGeom::_PrimvarFile(std::string const &name, int width) const
{
    const std::string key = name + "#" + std::to_string(width);
    if (auto it = _pvPaths.find(key); it != _pvPaths.end())
        return it->second;
    std::string &file = _pvPaths[key];
    FloatsPtr v = _PrimvarValues(name, width);
    if (!v)
        return file;
    std::string path = _delegate->NewTempPath("primvar", ".raw");
    FILE *f = fopen(path.c_str(), "wb");
    if (!f || fwrite(v->data(), sizeof(float), v->size(), f) != v->size()) {
        if (f)
            fclose(f);
        PUNKRAY_WARN("hdPunkRay: cannot write %s", path.c_str());
        return file;
    }
    fclose(f);
    file = path;
    return file;
}

void HdPunkRayGeom::_ForgetPrimvarFiles() const
{
    if (!HdPunkRay_HasEnv("KEEP_TMP"))
        for (const auto &f : _pvPaths)
            if (!f.second.empty())
                unlink(f.second.c_str());
    _pvPaths.clear();
}

void HdPunkRayGeom::_SyncTransform(HdSceneDelegate *sd)
{
    SdfPath const &id = _Prim().GetId();
    std::lock_guard<std::mutex> lock(_mutex);
    // Motion blur: sample over a window around the current time and
    // resample at the shutter when the scene is written.
    HdPunkRay_SampleXform(
        [&](float a, float b, HdTimeSampleArray<GfMatrix4d, 4> *sa) {
            sd->SampleTransform(id, a, b, sa);
        },
        &_xform);
    if (_xform.count == 0) {
        _xform.Resize(1);
        _xform.times[0] = 0.f;
        _xform.values[0] = sd->GetTransform(id);
    }
    static const bool debug = HdPunkRay_HasEnv("DEBUG");
    if (debug && _xform.count > 1)
        fprintf(stderr, "hdPunkRay %s: %zu transform samples (%g..%g)\n", id.GetText(),
                _xform.count, _xform.times[0], _xform.times[_xform.count - 1]);
}

void HdPunkRayGeom::_SyncInstancing(HdSceneDelegate *sd)
{
    HdRprim const &prim = _Prim();
    bool instanced = !prim.GetInstancerId().IsEmpty();
    if (instanced) {
        if (HdInstancer *instancer = sd->GetRenderIndex().GetInstancer(prim.GetInstancerId()))
            static_cast<HdPunkRayInstancer *>(instancer)->UpdateInstanceIndices(prim.GetId());
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _instanced = instanced;
}

void HdPunkRayGeom::_SyncCategories(HdSceneDelegate *sd)
{
    VtArray<TfToken> c = sd->GetCategories(_Prim().GetId());
    if (HdPunkRay_HasEnv("DEBUG")) {
        fprintf(stderr, "hdPunkRay %s categories:", _Prim().GetId().GetText());
        for (auto const &t : c)
            fprintf(stderr, " %s", t.GetText());
        fprintf(stderr, "\n");
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _categories = c;
}

// Motion blur of this object (on or off whatever the render setting says, and its
// own samples over the shutter, 1: none of that kind) and its limits per bounce
// type (PERFPLAN P13.5). One pass over the descriptors: most prims have none.
void HdPunkRayGeom::_SyncOverrides(HdSceneDelegate *sd)
{
    SdfPath const &id = _Prim().GetId();
    // Ours, as a SOP attribute (no colon there), Karma's.
    static const TfToken names[][3] = {
        {TfToken("pbrt:motionBlur"), TfToken("pbrt_motionBlur"), TfToken("karma:object:mblur")},
        {TfToken("pbrt:xformSamples"), TfToken("pbrt_xformSamples"),
         TfToken("karma:object:xformsamples")},
        {TfToken("pbrt:geoSamples"), TfToken("pbrt_geoSamples"),
         TfToken("karma:object:geosamples")},
        {TfToken("pbrt:maxDiffuse"), TfToken("pbrt_maxDiffuse"),
         TfToken("karma:object:diffuselimit")},
        {TfToken("pbrt:maxReflection"), TfToken("pbrt_maxReflection"),
         TfToken("karma:object:reflectlimit")},
        {TfToken("pbrt:maxRefraction"), TfToken("pbrt_maxRefraction"),
         TfToken("karma:object:refractlimit")},
        {TfToken("pbrt:maxVolume"), TfToken("pbrt_maxVolume"),
         TfToken("karma:object:volumelimit")},
        {TfToken("pbrt:maxSSS"), TfToken("pbrt_maxSSS"), TfToken("karma:object:ssslimit")},
        {TfToken("pbrt:insideDielectrics"), TfToken("pbrt_insideDielectrics"), TfToken()}};
    constexpr int n = sizeof(names) / sizeof(names[0]);
    float v[n][3];
    for (auto &row : v)
        row[0] = row[1] = row[2] = -1.f;
    static const TfToken ownName("pbrt:aov"), ownNameSop("pbrt_aov");
    std::string name;
    // A volume's phase function and particles (CLOSUREPLAN V2), as pbrt's medium
    // parameters.
    static const char *const phaseNames[][3] = {
        {"phaseFunction", "string", "phase"},
        {"anisotropy", "float", "g"},
        {"anisotropy2", "float", "g2"},
        {"anisotropy2Weight", "float", "phaseweight"},
        {"particle", "string", "particle"},
        {"particleDiameter", "float", "particlediameter"},
        {"particleSpread", "float", "particlespread"},
        {"particleIndex", "float", "particleindex"},
        {"particleAbsorption", "float", "particleabsorption"},
        {"foamLiquid", "float", "foamliquid"},
        {"fireBrightness", "float", "firebrightness"},
        {"fireTemperatureScale", "float", "temperaturescale"},
        {"fireTemperatureOffset", "float", "temperatureoffset"},
        {"particleAmount", "string", "particleamount"},
        {"particleAmountScale", "float", "particleamountscale"}};
    static const TfToken sizeField("pbrt:particleSizeField"), sizeFieldSop("pbrt_particleSizeField"),
        meters("pbrt:particleMetersPerUnit"), metersSop("pbrt_particleMetersPerUnit");
    std::string phase, sizes;
    bool amount = false, bubbles = false;
    float perUnit = 1;
    for (HdInterpolation interp :
         {HdInterpolationConstant, HdInterpolationUniform, HdInterpolationVarying,
          HdInterpolationVertex, HdInterpolationFaceVarying})
        for (const HdPrimvarDescriptor &pv : sd->GetPrimvarDescriptors(id, interp)) {
            const std::string &s = pv.name.GetString();
            if (s.compare(0, 4, "pbrt") != 0 && s.compare(0, 13, "karma:object:") != 0)
                continue;
            if (pv.name == ownName || pv.name == ownNameSop) {
                name = _Text(_GetFlat(sd, id, pv.name));
                continue;
            }
            if (pv.name == sizeField || pv.name == sizeFieldSop) {
                sizes = _Text(_GetFlat(sd, id, pv.name));
                continue;
            }
            if (pv.name == meters || pv.name == metersSop) {
                const float m = _Scalar(_GetFlat(sd, id, pv.name), 1.f);
                perUnit = m > 0 ? m : 1;
                continue;
            }
            if (s[4] == ':' || s[4] == '_')
                for (const auto &p : phaseNames)
                    if (s.compare(5, std::string::npos, p[0]) == 0 &&
                        phase.find(std::string(" ") + p[2] + "\"") == std::string::npos) {
                        const VtValue v = _GetFlat(sd, id, pv.name);
                        std::ostringstream os;
                        os << " \"" << p[1] << " " << p[2] << "\" ";
                        if (p[1][0] == 's')
                        {
                            const std::string text = _Text(v);
                            os << HdPunkRay_Quote(text);
                            if (std::string(p[2]) == "particleamount")
                                amount = !text.empty() && text != "none";
                            else if (std::string(p[2]) == "particle")
                                bubbles = text == "bubble";
                        }
                        else
                            os << _Scalar(v, 0.f);
                        phase += os.str();
                    }
            for (int i = 0; i < n; ++i)
                for (int k = 0; k < 3; ++k)
                    if (pv.name == names[i][k] && v[i][k] < 0)
                        v[i][k] = _Scalar(_GetFlat(sd, id, pv.name), -1.f);
        }
    auto own = [&](int i) { return v[i][0] >= 0 ? v[i][0] : v[i][1]; };
    auto any = [&](int i) { return own(i) >= 0 ? own(i) : v[i][2]; };
    std::lock_guard<std::mutex> lock(_mutex);
    _delegate->CountOwnBlur((any(0) > 0) - (_ownBlur > 0));
    _ownBlur = any(0);
    _ownXformSamples = any(1);
    _ownGeoSamples = any(2);
    _ownName = name;
    // Bubbles in water are in the water.
    _insideDielectrics = own(8) > 0 || (own(8) < 0 && amount && bubbles);
    _insideDielectricsSet = own(8) >= 0;
    _phase = phase;
    _particleAmount = amount;
    _sizeField = sizes;
    _particleMeters = perUnit;
    for (int t = 0; t < 5; ++t) {
        _ownLimits[t] = own(3 + t);
        _ownKarmaLimits[t] = v[3 + t][2];
    }
}

void HdPunkRayGeom::OwnLimits(HdPunkRayLimits *own, HdPunkRayLimits *karma) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    *own = _ownLimits;
    *karma = _ownKarmaLimits;
}

void HdPunkRayGeom::_SyncDisplayColor(HdSceneDelegate *sd)
{
    _SyncOverrides(sd);
    SdfPath const &id = _Prim().GetId();
    HdPunkRayPrimvar c = HdPunkRay_FindPrimvar(sd, id, {_tokens->displayColor});
    bool ok = false;
    GfVec3f col = c.valid ? HdPunkRay_AverageColor(c.value, &ok) : GfVec3f(0.18f);
    HdPunkRayPrimvar o = HdPunkRay_FindPrimvar(sd, id, {_tokens->displayOpacity});
    float op = 1.f;
    if (o.valid) {
        if (o.value.IsHolding<VtFloatArray>() && !o.value.UncheckedGet<VtFloatArray>().empty())
            op = o.value.UncheckedGet<VtFloatArray>()[0];
        else if (o.value.IsHolding<float>())
            op = o.value.UncheckedGet<float>();
    }
    // Infrared reflectance per object (pbrt_irReflectance: SOP attributes
    // and Blender can't have a colon in the name).
    HdPunkRayPrimvar ir = HdPunkRay_FindPrimvar(
        sd, id, {_tokens->pbrtIrReflectance, _tokens->pbrtIrReflectanceSop});
    const float irRefl = ir.valid ? _Scalar(ir.value, -1.f) : -1.f;
    // GPUPLAN L9.2: measured reflectance per object (a constant string or asset primvar).
    std::string reflSpec;
    HdPunkRayPrimvar rs = HdPunkRay_FindPrimvar(sd, id, {_tokens->pbrtReflSpectrum, _tokens->pbrtReflSpectrumSop});
    if (rs.valid) {
        VtValue v = rs.value;
        if (v.IsHolding<VtStringArray>() && !v.UncheckedGet<VtStringArray>().empty())
            reflSpec = v.UncheckedGet<VtStringArray>()[0];
        else if (v.IsHolding<std::string>())
            reflSpec = v.UncheckedGet<std::string>();
        else if (v.IsHolding<SdfAssetPath>())
            reflSpec = v.UncheckedGet<SdfAssetPath>().GetResolvedPath().empty()
                           ? v.UncheckedGet<SdfAssetPath>().GetAssetPath()
                           : v.UncheckedGet<SdfAssetPath>().GetResolvedPath();
        else if (v.IsHolding<VtArray<SdfAssetPath>>() && !v.UncheckedGet<VtArray<SdfAssetPath>>().empty())
            reflSpec = v.UncheckedGet<VtArray<SdfAssetPath>>()[0].GetResolvedPath();
    }
    // PERFPLAN P11: an emissive object's light group (constant string).
    std::string lightGroup;
    HdPunkRayPrimvar lg =
        HdPunkRay_FindPrimvar(sd, id, {_tokens->pbrtLightGroup, _tokens->pbrtLightGroupSop});
    if (lg.valid)
        lightGroup = _Text(lg.value);
    // Per-object dicing for displacement: pbrt:dicingRate (pixels) overrides
    // the render setting; Karma's dicing quality divides it (2 = twice as fine).
    auto scalar = [&](std::vector<TfToken> const &names) {
        HdPunkRayPrimvar pv = HdPunkRay_FindPrimvar(sd, id, names);
        return pv.valid ? _Scalar(pv.value, -1.f) : -1.f;
    };
    const float diceRate = scalar({_tokens->pbrtDicingRate, _tokens->pbrtDicingRateSop});
    const float diceQuality = scalar({_tokens->karmaDicingQuality});
    const float diceMaxTris =
        scalar({_tokens->pbrtDicingMaxTriangles, _tokens->pbrtDicingMaxTrianglesSop});
    // GPUPLAN L13: nested dielectrics. Karma's dielectric priority (0 =
    // highest, up to 16 in its UI), else pbrt:dielectricPriority.
    const float priority = scalar({_tokens->karmaDielectricPriority,
                                   _tokens->pbrtDielectricPriority,
                                   _tokens->pbrtDielectricPrioritySop});
    // GPUPLAN L10.3: Karma's render visibility; "" (no ray type sees it, as the
    // Karma Bake LOP hides the low and cage meshes) leaves the prim out.
    bool hidden = false;
    HdPunkRayPrimvar rv = HdPunkRay_FindPrimvar(sd, id, {_tokens->karmaRenderVisibility});
    if (rv.valid) {
        std::string v;
        if (rv.value.IsHolding<std::string>())
            v = rv.value.UncheckedGet<std::string>();
        else if (rv.value.IsHolding<TfToken>())
            v = rv.value.UncheckedGet<TfToken>().GetString();
        else if (rv.value.IsHolding<VtStringArray>() && !rv.value.UncheckedGet<VtStringArray>().empty())
            v = rv.value.UncheckedGet<VtStringArray>()[0];
        v.erase(std::remove_if(v.begin(), v.end(), ::isspace), v.end());
        hidden = v.empty() || v == "-*";
        if (!hidden && v != "*")
            PUNKRAY_WARN("%s: karma:object:rendervisibility \"%s\" isn't supported (only all or "
                         "nothing); visible", id.GetText(), v.c_str());
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _renderHidden = hidden;
    _dielectricPriority = priority >= 0 ? (int)std::min(priority + 0.5f, 255.f) : -1;
    _irReflectance = irRefl;
    _reflectanceSpectrum = reflSpec;
    _lightGroup = lightGroup;
    _dicingRate = diceRate;
    _dicingQuality = diceQuality;
    _dicingMaxTriangles = diceMaxTris > 0 ? (int)std::min(diceMaxTris, 2e9f) : -1;
    _displayColor = col;
    _hasDisplayColor = ok;
    _displayColorVarying = ok && c.interp != HdInterpolationConstant;
    _sd = sd;
    _displayOpacity = op;
}

GfMatrix4d HdPunkRay_InterpolateXform(const GfMatrix4d &a, const GfMatrix4d &b, double u)
{
    if (a == b || u <= 0)
        return a;
    if (u >= 1)
        return b;
    GfTransform ta(a), tb(b);
    GfTransform r;
    r.SetScale(ta.GetScale() + u * (tb.GetScale() - ta.GetScale()));
    r.SetTranslation(ta.GetTranslation() + u * (tb.GetTranslation() - ta.GetTranslation()));
    r.SetPivotPosition(ta.GetPivotPosition() +
                       u * (tb.GetPivotPosition() - ta.GetPivotPosition()));
    r.SetPivotOrientation(ta.GetPivotOrientation());
    r.SetScaleOrientation(ta.GetScaleOrientation());
    const GfQuatd qa = ta.GetRotation().GetQuat(), qb = tb.GetRotation().GetQuat();
    r.SetRotation(GfRotation(GfSlerp(u, qa, qb)));
    return r.GetMatrix();
}

GfMatrix4d HdPunkRay_XformAt(const HdTimeSampleArray<GfMatrix4d, 4> &sa, float t)
{
    if (sa.count == 0)
        return GfMatrix4d(1.0);
    if (sa.count == 1 || t <= sa.times[0])
        return sa.values[0];
    if (t >= sa.times[sa.count - 1])
        return sa.values[sa.count - 1];
    size_t i = 0;
    while (i + 1 < sa.count && sa.times[i + 1] < t)
        ++i;
    const float t0 = sa.times[i], t1 = sa.times[i + 1];
    const double u = t1 > t0 ? double(t - t0) / double(t1 - t0) : 0.0;
    return HdPunkRay_InterpolateXform(sa.values[i], sa.values[i + 1], u);
}

// pbrt transform text for keys at the shutter times: a plain Transform when
// they're all equal, pbrt's own two-key ActiveTransform pair for two keys.
// For more keys it returns "" and *motionAttr gets the Attribute line for
// pbrt patch 6 (N-key instance motion; it must precede an ObjectInstance).
std::string HdPunkRay_MotionTransform(const std::vector<GfMatrix4d> &keys,
                                      const std::vector<float> &times, std::string *motionAttr)
{
    if (!HdPunkRay_Moving(keys))
        return "Transform " + HdPunkRay_Matrix(keys[0]);
    if (keys.size() == 2)
        return "ActiveTransform StartTime Transform " + HdPunkRay_Matrix(keys[0]) +
               " ActiveTransform EndTime Transform " + HdPunkRay_Matrix(keys[1]) +
               " ActiveTransform All";
    *motionAttr = "Attribute \"shape\" " + HdPunkRay_MotionKeys(keys, times);
    return "";
}

bool HdPunkRay_Moving(const std::vector<GfMatrix4d> &keys)
{
    for (size_t k = 1; k < keys.size(); ++k)
        if (keys[k] != keys[0])
            return true;
    return false;
}

std::string HdPunkRay_MotionKeys(const std::vector<GfMatrix4d> &keys, const std::vector<float> &times)
{
    std::string m = "\"float punkraymotionxforms\" [";
    for (const GfMatrix4d &k : keys) {
        std::string one = HdPunkRay_Matrix(k);  // "[a b ...]"
        m += " " + one.substr(1, one.size() - 2);
    }
    m += " ] \"float punkraymotiontimes\" [";
    char buf[32];
    for (float t : times) {
        snprintf(buf, sizeof(buf), " %.9g", t);
        m += buf;
    }
    return m + " ]";
}

// N evenly spaced times over the shutter (N >= 2), or {open} without blur.
std::vector<float> HdPunkRay_ShutterTimes(GfVec2f shutter, int n)
{
    if (shutter[0] == shutter[1] || n < 2)
        return {shutter[0]};
    std::vector<float> t(n);
    for (int k = 0; k < n; ++k)
        t[k] = shutter[0] + (shutter[1] - shutter[0]) * float(k) / float(n - 1);
    return t;
}

GfVec2f HdPunkRayGeom::_Shutter() const
{
    const bool blur = _ownBlur < 0 ? _delegate->GetBlurDefault() : _ownBlur > 0;
    return blur ? _delegate->GetShutter() : GfVec2f(0.f);
}

std::vector<float> HdPunkRayGeom::_MotionTimes(TfToken const &setting, float own) const
{
    const int n = own >= 0 ? (int)std::min(own + 0.5f, 64.f)
                           : std::max(2, _delegate->GetSetting<int>(setting, 2));
    if (n < 2)
        return {0.f};
    return HdPunkRay_ShutterTimes(_Shutter(), n);
}

GfMatrix4d HdPunkRayGeom::WorldXformAt(float t) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return HdPunkRay_XformAt(_xform, t);
}

void HdPunkRayGeom::_SyncExtent(HdSceneDelegate *sd)
{
    SdfPath const &id = _Prim().GetId();
    GfRange3d extent = sd->GetExtent(id);
    if (extent.IsEmpty()) {  // (not authored)
        const VtValue v = sd->Get(id, HdTokens->points);
        if (v.IsHolding<VtVec3fArray>())
            for (const GfVec3f &p : v.UncheckedGet<VtVec3fArray>())
                extent.UnionWith(GfVec3d(p));
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _extent = extent;
}

namespace {

// The distance from p to box b (0 inside).
double DistanceTo(const GfVec3d &p, const GfRange3d &b)
{
    double s = 0;
    for (int i = 0; i < 3; ++i) {
        const double d = std::max({b.GetMin()[i] - p[i], 0.0, p[i] - b.GetMax()[i]});
        s += d * d;
    }
    return std::sqrt(s);
}

// Whether a mesh within bounds diced for camera a can stay diced so for
// camera b (tolerance tol > 0). pbrt dices edges by their size in pixels at
// their distance (finely inside the screen window plus a margin of 10% of
// its size, 4x coarser outside). Kept when, for the bounds' nearest point,
// b's pixel footprint is at least a's / (1 + tol) (and at most (1 + tol)^2
// times it: coarser would only waste triangles), and b's window, seen from a
// (rotated, plus the parallax of the move at that distance), stays within
// a's margin (diced as finely as the window). Orthographic cameras: only the
// same camera.
bool DiceClose(const HdPunkRayDiceCamera &a, const HdPunkRayDiceCamera &b,
               const GfRange3d &bounds, double tol)
{
    if (a.ortho || b.ortho)
        return a.ortho == b.ortho && a.pixel == b.pixel && a.view == b.view &&
               std::equal(a.window, a.window + 4, b.window);
    if (bounds.IsEmpty() || a.pixel <= 0 || b.pixel <= 0)
        return false;
    const double eps = 1e-3 * bounds.GetSize().GetLength() + 1e-9;
    const double da = std::max(DistanceTo(a.pos, bounds), eps);
    const double db = std::max(DistanceTo(b.pos, bounds), eps);
    const double ratio = (double(b.pixel) * db) / (double(a.pixel) * da);
    if (ratio < 1 / (1 + tol) || ratio > (1 + tol) * (1 + tol))
        return false;
    // Window corners of b as directions in a's camera space.
    const double mx = 0.1 * (a.window[1] - a.window[0]), my = 0.1 * (a.window[3] - a.window[2]);
    const double parallax = (b.pos - a.pos).GetLength() / std::min(da, db);
    const double slack = std::min(mx, my) - parallax;
    if (slack < 0)
        return false;
    const GfMatrix4d worldFromB = b.view.GetInverse();
    for (int cx = 0; cx < 2; ++cx)
        for (int cy = 0; cy < 2; ++cy) {
            const GfVec3d w = worldFromB.TransformDir(GfVec3d(b.window[cx], b.window[2 + cy], -1));
            const GfVec3d v = a.view.TransformDir(w);
            if (v[2] >= 0)
                return false;
            const double x = v[0] / -v[2], y = v[1] / -v[2];
            if (x < a.window[0] - slack || x > a.window[1] + slack || y < a.window[2] - slack ||
                y > a.window[3] + slack)
                return false;
        }
    return true;
}

}  // namespace

HdPunkRayDiceCamera const &HdPunkRayGeom::_DiceCamera(HdPunkRayWriteContext const &ctx) const
{
    const float tol =
        _delegate->GetSetting<float>(HdPunkRaySettingsTokens->dicingCameraTolerance, 0.25f);
    if (_diceValid && _delegate->GetSetting<bool>(HdPunkRaySettingsTokens->freezeDicing, false))
        return _dice;
    if (_diceValid && tol > 0 && DiceClose(_dice, ctx.dice, _diceBounds, tol))
        return _dice;
    return ctx.dice;
}

std::string HdPunkRayGeom::TextKey(HdRenderIndex &index, HdPunkRayWriteContext const &ctx) const
{
    HdRprim const &prim = _Prim();
    std::string k = std::to_string(_textVersion.load());
    SdfPath const &matId = prim.GetMaterialId();
    k += '|';
    k += matId.GetString();
    if (!matId.IsEmpty())
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, matId)))
            k += '@' + std::to_string(m->TextVersion());
    for (SdfPath id = prim.GetInstancerId(); !id.IsEmpty();) {
        auto *pi = static_cast<HdPunkRayInstancer *>(index.GetInstancer(id));
        if (!pi)
            break;
        k += '|' + id.GetString() + '@' + std::to_string(pi->TextVersion());
        id = pi->GetParentId();
    }
    if (_wroteDisplaced) {
        const HdPunkRayDiceCamera &dc = _DiceCamera(ctx);
        char b[128];
        snprintf(b, sizeof(b), "|%.9g %d %.17g %.17g %.17g", dc.pixel, int(dc.ortho), dc.pos[0],
                 dc.pos[1], dc.pos[2]);
        k += b;
        k += dc.text;
    }
    return k;
}

void HdPunkRayGeom::Write(std::ostream &os, HdRenderIndex &index,
                       TfTokenVector const &renderTags, HdPunkRayWriteContext &ctx) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    HdRprim const &prim = _Prim();
    if (!_visible || _renderHidden)
        return;
    if (!renderTags.empty() &&
        std::find(renderTags.begin(), renderTags.end(), prim.GetRenderTag()) == renderTags.end())
        return;
    // Transform keys over the shutter (one without motion blur).
    const std::vector<float> xTimes =
        _MotionTimes(HdPunkRaySettingsTokens->xformSamples, _ownXformSamples);
    const size_t nx = xTimes.size();
    std::vector<GfMatrix4d> xf(nx);
    for (size_t k = 0; k < nx; ++k)
        xf[k] = HdPunkRay_XformAt(_xform, xTimes[k]);
    std::vector<VtMatrix4dArray> inst;
    std::vector<VtArray<TfToken>> instCats;  // light linking, per instance
    HdPunkRayInstancer *instancer = nullptr;      // (per-instance primvars below)
    if (_instanced) {
        if (auto *pi = static_cast<HdPunkRayInstancer *>(index.GetInstancer(prim.GetInstancerId()))) {
            instancer = pi;
            for (size_t k = 0; k < nx; ++k)
                inst.push_back(pi->ComputeInstanceTransforms(prim.GetId(), xTimes[k]));
            instCats = pi->ComputeInstanceCategories(prim.GetId());
        }
        if (inst.empty() || inst[0].empty())
            return;
        for (size_t k = 1; k < nx; ++k)
            if (inst[k].size() != inst[0].size())  // the instance count changes
                inst[k] = inst[0];
    }

    HdPunkRayMaterialDesc mat = HdPunkRay_DefaultMaterial();
    const SdfPath &matId = prim.GetMaterialId();
    if (!matId.IsEmpty()) {
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, matId))) {
            mat = m->GetDesc();
            if (!mat.textures.empty()) {
                if (ctx.sharedChunks)
                    ctx.sharedChunks->emplace("mtl:" + matId.GetString(), mat.textures);
                else if (ctx.texturesWritten.insert(matId).second)
                    os << mat.textures;
            }
        }
    }
    // True displacement (pbrt patch 39), diced in screen space. Curves become
    // tube meshes for it (GPUPLAN L14 A), before their primvars are asked for.
    const bool displaced = (!mat.displacementTexture.empty() || !mat.displacementGraph.empty()) &&
                           ctx.dice.pixel > 0 &&
                           _delegate->GetSetting<bool>(HdPunkRaySettingsTokens->displacement, true);
    _wroteDisplaced = displaced;
    if (displaced) {
        // PERFPLAN P1.6: the world bounds the dice camera is kept for.
        GfRange3d world;
        if (!_extent.IsEmpty()) {
            auto add = [&](const GfMatrix4d &m) {
                world.UnionWith(GfBBox3d(_extent, m).ComputeAlignedRange());
            };
            if (_instanced && !inst.empty())
                for (const GfMatrix4d &m : inst[0])
                    add(m * xf[0]);
            else
                add(xf[0]);
        }
        _diceBounds = world;
        _dice = _DiceCamera(ctx);
        _diceValid = true;
    }
    const HdPunkRayDiceCamera &dice = _dice;
    const bool emissive =
        _CanEmit() && (mat.emission[0] > 0 || mat.emission[1] > 0 || mat.emission[2] > 0 ||
                       !mat.emissionTexture.empty());
    _PrepareEmitter(emissive);
    _PrepareWrite(displaced);
    // Per-vertex primvars for "punkrayprimvar" textures (meshes and tubes;
    // other shapes give _PrimvarFile nothing and the textures their defaults).
    // name, width -> file (with buffers: no file, the values go as buffer
    // "punkrayprimvar:<name>", SCENEAPI step 16); the displacement graph's
    // are added below.
    _writeCtx = &ctx;
    const bool buffers = _Buffers();
    std::vector<std::pair<std::pair<std::string, int>, std::string>> pvFiles;
    std::vector<FloatsPtr> pvValues;
    auto addPrimvar = [&](const std::string &name, int width) -> bool {
        for (const auto &e : pvFiles)
            if (e.first.first == name && e.first.second == width)
                return true;
        if (buffers) {
            FloatsPtr v = _PrimvarValues(name, width);
            if (!v)
                return false;
            pvFiles.push_back({{name, width}, ""});
            pvValues.push_back(v);
            return true;
        }
        const std::string f = _PrimvarFile(name, width);
        if (f.empty())
            return false;
        pvFiles.push_back({{name, width}, f});
        return true;
    };
    for (const auto &pv : mat.surfacePrimvars)
        addPrimvar(pv.first, pv.second);
    // Varying displayColor on the base color: the shared texture over the file.
    const bool varyingCd =
        mat.baseColorFromPrimvar && _displayColorVarying && mat.baseColorTexture.empty();
    bool haveCd = varyingCd && addPrimvar("displayColor", 3);
    // Other shapes (curves, points, implicit prims): per-shape values.
    _shapePv.clear();
    {
        PrimvarList pvs = mat.surfacePrimvars;
        if (varyingCd)
            pvs.push_back({"displayColor", 3});
        std::set<std::string> found;
        if (!pvs.empty() && pvFiles.empty())
            _shapePv = _ShapePrimvars(pvs, &found);
        if (varyingCd && found.count("displayColor"))
            haveCd = true;
    }
    // Per-instance primvars (pbrt patch 48): the instancer's values of the
    // primvars the material reads, written on each ObjectInstance; they win
    // over the prototype's. displayColor on the base color through the
    // shared texture; instances without one keep the prototype's color.
    struct InstPv {
        std::string name;
        int width;
        std::vector<float> values;
        std::vector<char> has;
    };
    std::vector<InstPv> instPvs;
    const bool protoCdVaries = haveCd;  // the prototype's own varying displayColor
    if (instancer) {
        PrimvarList pvs = mat.surfacePrimvars;
        const bool cdBase = mat.baseColorFromPrimvar && mat.baseColorTexture.empty();
        if (cdBase)
            pvs.push_back({"displayColor", 3});
        for (const auto &pv : pvs) {
            InstPv ip{pv.first, pv.second, {}, {}};
            if (!instancer->ComputeInstancePrimvar(prim.GetId(), pv.first, pv.second, &ip.values,
                                                   &ip.has) ||
                ip.has.size() != inst[0].size())
                continue;
            if (cdBase && pv.first == "displayColor") {
                haveCd = true;
                // Without a per-vertex displayColor on the prototype,
                // instances lacking one get its constant (else the texture's
                // default would show).
                if (!protoCdVaries) {
                    const GfVec3f c = _hasDisplayColor ? _displayColor : mat.baseColor;
                    for (size_t i = 0; i < ip.has.size(); ++i)
                        if (!ip.has[i]) {
                            for (int k = 0; k < 3; ++k)
                                ip.values[i * 3 + k] = c[k];
                            ip.has[i] = 1;
                        }
                }
            }
            instPvs.push_back(std::move(ip));
        }
    }
    std::string displayColorTex;
    if (haveCd) {
        displayColorTex = HdPunkRay_DisplayColorTexture;
        const std::string cdText = "Texture " + HdPunkRay_Quote(displayColorTex) +
                                   " \"spectrum\" \"punkrayprimvar\" \"string primvar\" "
                                   "\"displayColor\"\n";
        if (ctx.sharedChunks)
            ctx.sharedChunks->emplace("mtl:/__punkray_displayColor", cdText);
        else if (ctx.texturesWritten.insert(SdfPath("/__punkray_displayColor")).second)
            os << cdText;
    }
    std::string matLine = HdPunkRay_MaterialLine(mat, _hasDisplayColor ? &_displayColor : nullptr,
                                              _irReflectance, displayColorTex, _reflectanceSpectrum);
    // Transmissive materials with an interior medium (pbrt's volpath).
    if (!mat.mediumName.empty())
        matLine += "  MediumInterface " + HdPunkRay_Quote(mat.mediumName) + " \"\"\n";
    if (mat.mediumReadsFields)
        PUNKRAY_WARN("hdPunkRay: %s: its volume material reads fields, but it is a mesh: their "
                     "defaults fill it evenly. Use a Volume prim.", prim.GetId().GetText());
    // punkrayprimid: Hydra's prim id, streamed back by pbrt for the primId AOV
    // (selection). Alpha cut-outs go on the shapes too.
    std::ostringstream extra;
    extra << " \"integer punkrayprimid\" " << prim.GetPrimId();
    if (const int set = _delegate->LimitSet(_ownLimits, _ownKarmaLimits))  // PERFPLAN P13.5
        extra << " \"integer punkraylimitset\" " << set;
    // GPUPLAN L13: nested dielectrics (pbrt patch 75).
    if (_dielectricPriority >= 0)
        extra << " \"integer punkraydielectricpriority\" " << _dielectricPriority;
    // Light linking: the collections this prim is in (pbrt patch 9).
    extra << _delegate->LinkParam(_categories);
    float alpha = mat.opacity * _displayOpacity;
    if (!mat.opacityTexture.empty())
        extra << " \"texture alpha\" " << HdPunkRay_Quote(mat.opacityTexture);
    else if (alpha < 0.999f)
        extra << " \"float alpha\" " << std::max(alpha, 0.f);
    if (displaced && !_CanDisplace()) {
        if (!_warnedNoUV) {
            _warnedNoUV = true;
            PUNKRAY_WARN("hdPunkRay: %s has no uvs; its displacement is ignored.",
                    prim.GetId().GetText());
        }
    } else if (displaced) {
        if (!mat.displacementGraph.empty()) {
            // (World space comes from the dicing parameters: world-space
            // dicing, below; no "punkraygraphcamera".)
            extra << " \"string punkraygraph\" " << HdPunkRay_Quote(mat.displacementGraph);
            if (!mat.displacementGraphImages.empty()) {
                extra << " \"string punkraygraphimages\" [";
                for (const std::string &f : mat.displacementGraphImages)
                    extra << " " << HdPunkRay_Quote(f);
                extra << " ]";
            }
            // Primvars the graph reads, as files per pbrt vertex.
            if (!mat.displacementGraphPrimvars.empty()) {
                std::ostringstream slots;
                for (const auto &pv : mat.displacementGraphPrimvars) {
                    slots << " " << HdPunkRay_Quote(pv.first) << " \"" << pv.second << "\"";
                    addPrimvar(pv.first, pv.second);
                }
                extra << " \"string punkraygraphprimvars\" [" << slots.str() << " ]";
            }
        } else {
            extra << " \"texture displacement\" " << HdPunkRay_Quote(mat.displacementTexture);
        }
        // Per-object primvars (see _SyncDisplayColor) over the render settings.
        float rate = _dicingRate > 0
                         ? _dicingRate
                         : _delegate->GetSetting<float>(HdPunkRaySettingsTokens->dicingRate, 2.f);
        if (_dicingQuality >= 0)
            rate /= std::max(_dicingQuality, 0.01f);
        const int maxTris =
            _dicingMaxTriangles > 0
                ? _dicingMaxTriangles
                : _delegate->GetSetting<int>(HdPunkRaySettingsTokens->dicingMaxTriangles, 20000000);
        extra << " \"float punkraydicepixel\" " << dice.pixel << " \"float punkraydicerate\" "
              << std::min(std::max(0.05f, rate), 1e4f) << " \"integer punkraydicemaxtris\" "
              << std::max(1000, maxTris);
        if (dice.ortho)
            extra << " \"bool punkraydiceortho\" true";
        extra << dice.text;
        if (mat.displacementVector) {
            const GfVec3f &vs = mat.displacementVectorScale, &vb = mat.displacementVectorBias;
            extra << " \"bool punkrayvectordisplacement\" true \"float punkrayvdispscale\" ["
                  << vs[0] << " " << vs[1] << " " << vs[2] << "] \"float punkrayvdispbias\" ["
                  << vb[0] << " " << vb[1] << " " << vb[2] << "]";
        }
        if (mat.displacementScale != 1.f)
            extra << " \"float punkraydisplacementscale\" " << mat.displacementScale;
        if (mat.displacementOffset != 0.f)
            extra << " \"float punkraydisplacementoffset\" " << mat.displacementOffset;
    }
    if (!pvFiles.empty()) {
        extra << " \"string punkrayprimvars\" [";
        for (const auto &e : pvFiles)
            extra << " " << HdPunkRay_Quote(e.first.first) << " \"" << e.first.second << "\" "
                  << HdPunkRay_Quote(e.second);
        extra << " ]";
        for (size_t i = 0; i < pvValues.size(); ++i) {
            const auto &e = pvFiles[i];
            const FloatsPtr &v = pvValues[i];
            extra << _Buffer("punkrayprimvar:" + e.first.first,
                             "pv:" + e.first.first + "#" + std::to_string(e.first.second),
                             punkray::SessionBuffer::Float, v->size(),
                             std::shared_ptr<const void>(v, v->data()));
        }
    }
    _writeCtx = &ctx;
    const std::string shapes = _Shapes(extra.str());
    _writeCtx = nullptr;
    if (shapes.empty())
        return;
    // World-space dicing: every displaced shape says where it is in the world
    // (inside ObjectBegin, where its own transform is the identity: the
    // nearest instance to the dicing camera).
    auto diceShapes = [&](const GfMatrix4d &worldFromObject) {
        if (!displaced || !_CanDisplace() || shapes.empty() || shapes.back() != '\n')
            return shapes;
        return shapes.substr(0, shapes.size() - 1) + " \"float punkraydicexform\" " +
               HdPunkRay_Matrix(worldFromObject) + "\n";
    };
    os << "# " << prim.GetId().GetString() << "\n";
    // The emitter (pbrt patch 46: a varying emission's texture replaces L,
    // which still sets the color space's normalization). Instanced and moving
    // emitters are object instances (pbrt patch 47).
    std::string areaLight;
    if (emissive) {
        const bool tex = !mat.emissionTexture.empty();
        areaLight = "AreaLightSource \"diffuse\" \"rgb L\" " +
                    HdPunkRay_Rgb(tex ? GfVec3f(1.f) : mat.emission);
        if (tex)
            areaLight += " \"string punkrayltexture\" " + HdPunkRay_Quote(mat.emissionTexture);
        if (!_lightGroup.empty())  // PERFPLAN P11
            areaLight += " \"string punkraylightgroup\" " + HdPunkRay_Quote(_lightGroup);
        areaLight += "\n  ";
    }
    if (!_instanced) {
        std::string motionAttr;
        const std::string xform = HdPunkRay_MotionTransform(xf, xTimes, &motionAttr);
        // pbrt has no animated area lights outside instances: a moving
        // emitter is a one-instance object (its light follows the instance).
        const bool animated = xform.rfind("ActiveTransform", 0) == 0;
        if (motionAttr.empty() && !(emissive && animated)) {
            os << "AttributeBegin\n  " << xform << "\n  " << matLine;
            if (emissive)
                os << "  " << areaLight;
            os << "  " << diceShapes(xf.front()) << "AttributeEnd\n";
        } else {
            // N-key transform motion only exists for object instances.
            std::string name = "punkray_obj_" + ctx.namePrefix + std::to_string(ctx.objectCounter++);
            os << "ObjectBegin " << HdPunkRay_Quote(name) << "\n  Identity\n  " << matLine << "  "
               << areaLight << diceShapes(xf.front()) << "ObjectEnd\nAttributeBegin "
               << (motionAttr.empty() ? xform : motionAttr) << " ObjectInstance "
               << HdPunkRay_Quote(name) << " AttributeEnd\n";
        }
        ++ctx.numMeshes;
    } else {
        std::string name = "punkray_obj_" + ctx.namePrefix + std::to_string(ctx.objectCounter++);
        GfMatrix4d nearest = xf[0] * inst[0][0];
        if (displaced) {
            double best = 1e300;
            for (size_t i = 0; i < inst[0].size(); ++i) {
                const GfMatrix4d m = xf[0] * inst[0][i];
                const double d = (m.ExtractTranslation() - dice.pos).GetLengthSq();
                if (d < best) {
                    best = d;
                    nearest = m;
                }
            }
        }
        os << "ObjectBegin " << HdPunkRay_Quote(name) << "\n  Identity\n  " << matLine << "  "
           << areaLight << diceShapes(nearest) << "ObjectEnd\n";
        // punkrayinstanceid: the instance index Hydra expects in the instanceId
        // AOV (flattened over nested instancers, see HdPunkRayInstancer).
        std::vector<GfMatrix4d> keys(nx);
        for (size_t i = 0; i < inst[0].size(); ++i) {
            for (size_t k = 0; k < nx; ++k)
                keys[k] = xf[k] * inst[k][i];
            std::string motionAttr;
            const std::string xform = HdPunkRay_MotionTransform(keys, xTimes, &motionAttr);
            os << "AttributeBegin " << xform << (xform.empty() ? "" : " ") << motionAttr
               << (motionAttr.empty() ? "" : " ")
               << "Attribute \"shape\" \"integer punkrayinstanceid\" " << i;
            // The instance's own collections (pbrt ORs them into the
            // prototype shapes' membership).
            const std::string links =
                _delegate->LinkParam(i < instCats.size() ? instCats[i] : VtArray<TfToken>());
            if (!links.empty())
                os << " Attribute \"shape\"" << links;
            // Per-instance primvars (pbrt patch 48).
            {
                std::ostringstream names, vals;
                for (const InstPv &ip : instPvs) {
                    if (!ip.has[i])
                        continue;
                    names << " " << HdPunkRay_Quote(ip.name) << " \"" << ip.width << "\"";
                    for (int k = 0; k < ip.width; ++k)
                        vals << " " << ip.values[i * ip.width + k];
                }
                if (!names.str().empty())
                    os << " Attribute \"shape\" \"string punkrayinstanceprimvars\" [" << names.str()
                       << " ] \"float punkrayinstanceprimvarvalues\" [" << vals.str() << " ]";
            }
            os << " ObjectInstance " << HdPunkRay_Quote(name) << " AttributeEnd\n";
        }
        ctx.numInstances += inst[0].size();
    }
}


PXR_NAMESPACE_CLOSE_SCOPE
