// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Points -> pbrt spheres (diameter = width; fallback width 1, as in Storm).
// Emissive ones (PERFPLAN P7) -> one "punkrayparticles" cloud (pbrt patch 158),
// a light per point, with motion blur over the shutter.
#include "hdPunkRay.h"

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"

#include <cstdio>

PXR_NAMESPACE_OPEN_SCOPE

HdPunkRayPoints::HdPunkRayPoints(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdPoints(id), HdPunkRayGeom(delegate)
{
}

HdPunkRayPoints::~HdPunkRayPoints() = default;

void HdPunkRayPoints::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

HdDirtyBits HdPunkRayPoints::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr |
           HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTransform |
           HdChangeTracker::DirtyVisibility | HdChangeTracker::DirtyPrimvar |
           HdChangeTracker::DirtyWidths | HdChangeTracker::DirtyInstancer |
           HdChangeTracker::DirtyCategories | HdChangeTracker::DirtyMaterialId;
}

void HdPunkRayPoints::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
                        HdDirtyBits *dirtyBits, TfToken const &reprToken)
{
    SdfPath const &id = GetId();
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    _TextChanged(*dirtyBits);  // SCENEAPI step 13: the cached text is stale

    if (*dirtyBits & HdChangeTracker::DirtyMaterialId)
        SetMaterialId(sceneDelegate->GetMaterialId(id));
    if (HdChangeTracker::IsTransformDirty(*dirtyBits, id))
        _SyncTransform(sceneDelegate);
    if (*dirtyBits & HdChangeTracker::DirtyCategories)
        _SyncCategories(sceneDelegate);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (HdChangeTracker::IsVisibilityDirty(*dirtyBits, id))
            _UpdateVisibility(sceneDelegate, dirtyBits);
        _visible = IsVisible();
    }
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        (*dirtyBits & HdChangeTracker::DirtyWidths)) {
        _SyncDisplayColor(sceneDelegate);
        VtVec3fArray points;
        VtValue pv = sceneDelegate->Get(id, HdTokens->points);
        if (pv.IsHolding<VtVec3fArray>())
            points = pv.UncheckedGet<VtVec3fArray>();
        HdPunkRayPrimvar wPv = HdPunkRay_FindPrimvar(sceneDelegate, id, {HdTokens->widths});
        VtFloatArray widths;
        if (wPv.valid && wPv.value.IsHolding<VtFloatArray>())
            widths = wPv.value.UncheckedGet<VtFloatArray>();
        else if (wPv.valid && wPv.value.IsHolding<float>())
            widths = VtFloatArray(1, wPv.value.UncheckedGet<float>());
        // One width per point, or one for all (else the first).
        auto radii = std::make_shared<std::vector<float>>(points.size());
        std::vector<int> pointIndex;
        for (size_t i = 0; i < points.size(); ++i) {
            const float w = widths.empty() ? 1.f
                            : widths.size() == points.size() ? widths[i] : widths[0];
            (*radii)[i] = w > 0.f ? 0.5f * w : 0.f;
            if (w > 0.f)
                pointIndex.push_back(int(i));
        }
        // Motion (authored samples, or velocities resolved into samples), kept
        // when the points really move and keep their count.
        HdTimeSampleArray<VtVec3fArray, 4> samples;
        {
            HdTimeSampleArray<VtValue, 4> sa;
            sceneDelegate->SamplePrimvar(id, HdTokens->points, -HdPunkRay_SampleWindow,
                                         HdPunkRay_SampleWindow, &sa);
            bool moving = false, ok = sa.count > 1;
            for (size_t k = 0; ok && k < sa.count; ++k) {
                ok = sa.values[k].IsHolding<VtVec3fArray>() &&
                     sa.values[k].UncheckedGet<VtVec3fArray>().size() == points.size();
                if (ok && k > 0)
                    moving |= sa.values[k].UncheckedGet<VtVec3fArray>() !=
                              sa.values[0].UncheckedGet<VtVec3fArray>();
            }
            if (ok && moving) {
                samples.Resize(sa.count);
                for (size_t k = 0; k < sa.count; ++k) {
                    samples.times[k] = sa.times[k];
                    samples.values[k] = sa.values[k].UncheckedGet<VtVec3fArray>();
                }
            }
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _points = points;
        _radii = std::move(radii);
        _samples = samples;
        _accelerated = HdPunkRay_Accelerated(sceneDelegate, id, samples);
        _pointIndex = std::move(pointIndex);
        _pvValues.clear();
        _ForgetPrimvarFiles();
    }

    _UpdateInstancer(sceneDelegate, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(sceneDelegate->GetRenderIndex(), GetInstancerId());
    _SyncInstancing(sceneDelegate);

    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

std::string HdPunkRayPoints::_Shapes(std::string const &extra) const
{
    if (_cloud)
        return _CloudShape(extra);
    std::string out;
    char buf[160];
    for (size_t i = 0; i < _pointIndex.size(); ++i) {
        const GfVec3f &p = _points[_pointIndex[i]];
        snprintf(buf, sizeof(buf),
                 "AttributeBegin Translate %.7g %.7g %.7g Shape \"sphere\" \"float radius\" %.7g",
                 p[0], p[1], p[2], (*_radii)[_pointIndex[i]]);
        out += buf + extra + _ShapePv(i) + " AttributeEnd\n";
    }
    return out;
}

void HdPunkRayPoints::_PrepareEmitter(bool emissive) const
{
    // (Moving points too: spheres of their own stand still.)
    const bool cloud =
        emissive || (_samples.count > 1 &&
                     _MotionTimes(HdPunkRaySettingsTokens->geoSamples, _ownGeoSamples).size() > 1);
    if (_cloud != cloud)
        _ForgetPrimvarFiles();  // (spheres have none: "" was kept for them)
    _cloud = cloud;
}

// Emissive points: all of them as one shape, the first pose at the first
// shutter time, the others as "punkraymotionP".
std::string HdPunkRayPoints::_CloudShape(std::string const &extra) const
{
    if (_pointIndex.empty())
        return {};
    std::vector<float> times = _MotionTimes(HdPunkRaySettingsTokens->geoSamples, _ownGeoSamples);
    std::vector<VtVec3fArray> poses;
    if (times.size() > 1 && _samples.count > 1) {
        for (float t : times)
            poses.push_back(HdPunkRay_PointsAt(_samples, t, _accelerated));
    } else
        poses.push_back(_points);
    auto first = std::make_shared<const std::vector<GfVec3f>>(poses[0].begin(), poses[0].end());
    auto rest = std::make_shared<std::vector<GfVec3f>>();
    for (size_t k = 1; k < poses.size(); ++k)
        rest->insert(rest->end(), poses[k].begin(), poses[k].end());

    std::string s = "Shape \"punkrayparticles\"";
    using B = punkray::SessionBuffer;
    const bool buffers = _Buffers();
    auto add = [&](const char *type, const char *param, const char *name, B::Type t,
                   const float *data, size_t floats, size_t count,
                   std::shared_ptr<const void> keep) {
        if (buffers) {
            s += _Buffer(param, name, t, count, std::move(keep));
            return;
        }
        s += std::string(" \"") + type + " " + param + "\" [";
        char buf[32];
        for (size_t i = 0; i < floats; ++i) {
            snprintf(buf, sizeof(buf), " %.9g", data[i]);
            s += buf;
        }
        s += " ]";
    };
    add("point3", "P", "P", B::Point3, first->data()->data(), 3 * first->size(), first->size(),
        std::shared_ptr<const void>(first, first->data()));
    add("float", "radius", "radius", B::Float, _radii->data(), _radii->size(), _radii->size(),
        std::shared_ptr<const void>(_radii, _radii->data()));
    if (!rest->empty()) {
        add("point3", "punkraymotionP", "motionP", B::Point3, rest->data()->data(),
            3 * rest->size(), rest->size(), std::shared_ptr<const void>(rest, rest->data()));
        s += " \"float motiontimes\" [";
        char buf[32];
        for (float t : times) {
            snprintf(buf, sizeof(buf), " %.9g", t);
            s += buf;
        }
        s += " ]";
    }
    return s + extra + "\n";
}

// Per point values for the cloud (constant ones repeated).
HdPunkRayGeom::FloatsPtr HdPunkRayPoints::_PrimvarValues(std::string const &name, int width) const
{
    if (!_cloud)
        return {};
    auto [it, isNew] = _pvValues.try_emplace(name + "#" + std::to_string(width));
    if (!isNew)
        return it->second;
    HdInterpolation interp;
    std::vector<float> v;
    if (!_sd || !HdPunkRay_FetchPrimvar(_sd, GetId(), name, width, &interp, &v))
        return {};
    const size_t count = v.size() / width;
    if (count < 1)
        return {};
    if (count != _points.size()) {  // constant
        v.resize(width);
        v.reserve(_points.size() * width);
        for (size_t i = 1; i < _points.size(); ++i)
            for (int k = 0; k < width; ++k)
                v.push_back(v[k]);
    }
    it->second = std::make_shared<const std::vector<float>>(std::move(v));
    return it->second;
}

// Per point: vertex / varying (and uniform, one per point) values; constant
// ones go on every sphere.
std::vector<std::string> HdPunkRayPoints::_ShapePrimvars(PrimvarList const &pvs,
                                                      std::set<std::string> *found) const
{
    PrimvarList names, perPoint;
    std::vector<std::vector<float>> constant, varying;
    for (const auto &pv : pvs) {
        HdInterpolation interp;
        std::vector<float> v;
        if (!HdPunkRay_FetchPrimvar(_sd, GetId(), pv.first, pv.second, &interp, &v))
            continue;
        const size_t count = v.size() / pv.second;
        if (count == _points.size() && _points.size() > 1) {
            perPoint.push_back(pv);
            varying.push_back(std::move(v));
        } else if (count >= 1) {
            v.resize(pv.second);
            names.push_back(pv);
            constant.push_back(std::move(v));
        } else {
            continue;
        }
        found->insert(pv.first);
    }
    if (names.empty() && perPoint.empty())
        return {};
    if (perPoint.empty())
        return {HdPunkRay_ShapePrimvarParams(names, constant, 1)};
    PrimvarList all = names;
    all.insert(all.end(), perPoint.begin(), perPoint.end());
    std::vector<std::string> out;
    out.reserve(_pointIndex.size());
    std::vector<std::vector<float>> values = constant;
    values.resize(all.size());
    for (size_t i = 0; i < _pointIndex.size(); ++i) {
        const size_t p = size_t(_pointIndex[i]);
        for (size_t k = 0; k < perPoint.size(); ++k) {
            const int w = perPoint[k].second;
            values[names.size() + k].assign(varying[k].begin() + p * w,
                                            varying[k].begin() + (p + 1) * w);
        }
        out.push_back(HdPunkRay_ShapePrimvarParams(all, values, 1));
    }
    return out;
}

PXR_NAMESPACE_CLOSE_SCOPE
