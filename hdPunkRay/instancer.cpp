// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Adapted from OpenUSD's hdEmbree (Copyright 2016 Pixar),
// modified for Punk Ray. That part is under the Tomorrow Open Source Technology
// License 1.0 (third_party/openusd/LICENSE.txt, https://openusd.org/license).
// Instance transforms, following USD's hdEmbree instancer.
#include "hdPunkRay.h"

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/gf/vec4f.h"

PXR_NAMESPACE_OPEN_SCOPE

HdPunkRayInstancer::HdPunkRayInstancer(HdSceneDelegate *delegate, SdfPath const &id)
    : HdInstancer(delegate, id) {}

HdPunkRayInstancer::~HdPunkRayInstancer() = default;

static VtValue _ValueAt(const HdTimeSampleArray<VtValue, 4> &sa, float t);

// The samples as points (shared, not copied); none when one holds something else.
static HdTimeSampleArray<VtVec3fArray, 4> _Points(const HdTimeSampleArray<VtValue, 4> &sa)
{
    HdTimeSampleArray<VtVec3fArray, 4> out;
    out.Resize(sa.count);
    for (size_t k = 0; k < sa.count; ++k) {
        out.times[k] = sa.times[k];
        if (!sa.values[k].IsHolding<VtVec3fArray>()) {
            out.Resize(0);
            break;
        }
        out.values[k] = sa.values[k].UncheckedGet<VtVec3fArray>();
    }
    return out;
}

void HdPunkRayInstancer::Sync(HdSceneDelegate *delegate, HdRenderParam *renderParam,
                           HdDirtyBits *dirtyBits)
{
    ++_textVersion;  // SCENEAPI step 13: geoms' cached text is stale
    _UpdateInstancer(delegate, dirtyBits);
    std::lock_guard<std::mutex> lock(_mutex);
    const float w = HdPunkRay_SampleWindow;
    if (*dirtyBits & HdChangeTracker::DirtyVisibility)
        _visible = delegate->GetVisible(GetId());
    if (*dirtyBits & HdChangeTracker::DirtyTransform)
        HdPunkRay_SampleXform(
            [&](float a, float b, HdTimeSampleArray<GfMatrix4d, 4> *sa) {
                delegate->SampleInstancerTransform(GetId(), a, b, sa);
            },
            &_xform);
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, GetId())) {
        for (const HdPrimvarDescriptor &pv :
             delegate->GetPrimvarDescriptors(GetId(), HdInterpolationInstance)) {
            if (HdChangeTracker::IsPrimvarDirty(*dirtyBits, GetId(), pv.name)) {
                HdTimeSampleArray<VtValue, 4> sa;
                delegate->SamplePrimvar(GetId(), pv.name, -w, w, &sa);
                // Transforms that swing around something: at 1/16 frames, as HdPunkRay_SampleXform
                // (not for very many instances: 33 matrices each).
                if (pv.name == HdInstancerTokens->instanceTransforms && sa.count > 1 &&
                    sa.values[0].GetArraySize() <= 4096) {
                    bool varies = false;
                    for (size_t k = 1; k < sa.count; ++k)
                        varies |= sa.values[k] != sa.values[0];
                    HdTimeSampleArray<VtValue, 4> dense;
                    dense.Resize(varies ? 33 : 0);
                    for (size_t k = 0; k < dense.count; ++k) {
                        const float t = -w + 2.f * w * float(k) / 32.f;
                        HdTimeSampleArray<VtValue, 4> one;
                        delegate->SamplePrimvar(GetId(), pv.name, t, t + 1e-3f, &one);
                        dense.times[k] = t;
                        for (size_t j = 0; j < one.count && dense.values[k].IsEmpty(); ++j)
                            if (std::fabs(one.times[j] - t) < 1e-4f)
                                dense.values[k] = one.values[j];
                        if (dense.values[k].IsEmpty())
                            dense.values[k] = _ValueAt(sa, t);
                    }
                    if (varies)
                        sa = dense;
                }
                if (pv.name == HdInstancerTokens->instanceTranslations)
                    _accelerated = HdPunkRay_Accelerated(delegate, GetId(), _Points(sa));
                if (sa.count > 0 && !sa.values[0].IsEmpty())
                    _primvars[pv.name] = sa;
            }
        }
    }
}

// A time-sampled value at time t: interpolated between the neighboring
// samples, or the nearest sample when they can't be blended (different
// types or array sizes, e.g. a changing instance count).
static VtValue _ValueAt(const HdTimeSampleArray<VtValue, 4> &sa, float t)
{
    if (sa.count == 0)
        return VtValue();
    if (sa.count == 1 || t <= sa.times[0])
        return sa.values[0];
    if (t >= sa.times[sa.count - 1])
        return sa.values[sa.count - 1];
    size_t i = 0;
    while (i + 1 < sa.count && sa.times[i + 1] < t)
        ++i;
    const VtValue &v0 = sa.values[i], &v1 = sa.values[i + 1];
    const float t0 = sa.times[i], t1 = sa.times[i + 1];
    const float a = t1 > t0 ? (t - t0) / (t1 - t0) : 0.f;
    // Orientations: slerp per instance (linear blending would shrink and
    // skew the rotations between samples).
    if (v0.IsHolding<VtQuathArray>() && v1.IsHolding<VtQuathArray>() &&
        v0.GetArraySize() == v1.GetArraySize()) {
        const VtQuathArray &q0 = v0.UncheckedGet<VtQuathArray>();
        const VtQuathArray &q1 = v1.UncheckedGet<VtQuathArray>();
        VtQuathArray r(q0.size());
        for (size_t k = 0; k < q0.size(); ++k)
            r[k] = GfQuath(GfSlerp(double(a), GfQuatd(q0[k]), GfQuatd(q1[k])));
        return VtValue(r);
    }
    if (v0.IsHolding<VtQuatfArray>() && v1.IsHolding<VtQuatfArray>() &&
        v0.GetArraySize() == v1.GetArraySize()) {
        const VtQuatfArray &q0 = v0.UncheckedGet<VtQuatfArray>();
        const VtQuatfArray &q1 = v1.UncheckedGet<VtQuatfArray>();
        VtQuatfArray r(q0.size());
        for (size_t k = 0; k < q0.size(); ++k)
            r[k] = GfQuatf(GfSlerp(double(a), GfQuatd(q0[k]), GfQuatd(q1[k])));
        return VtValue(r);
    }
    // Matrices (USD's native instances): moved, turned and scaled separately.
    if (v0.IsHolding<VtMatrix4dArray>() && v1.IsHolding<VtMatrix4dArray>() &&
        v0.GetArraySize() == v1.GetArraySize()) {
        const VtMatrix4dArray &m0 = v0.UncheckedGet<VtMatrix4dArray>();
        const VtMatrix4dArray &m1 = v1.UncheckedGet<VtMatrix4dArray>();
        VtMatrix4dArray r(m0.size());
        for (size_t k = 0; k < m0.size(); ++k)
            r[k] = m0[k] == m1[k] ? m0[k] : HdPunkRay_InterpolateXform(m0[k], m1[k], a);
        return VtValue(r);
    }
    if (v0.GetType() == v1.GetType() && v0.GetArraySize() == v1.GetArraySize()) {
        VtValue r = HdResampleNeighbors(a, v0, v1);
        if (!r.IsEmpty())
            return r;
    }
    return a < 0.5f ? v0 : v1;
}

template <typename T>
static bool _Sample(const VtValue &v, int index, T *out)
{
    if (!v.IsHolding<VtArray<T>>())
        return false;
    const VtArray<T> &a = v.UncheckedGet<VtArray<T>>();
    if (index < 0 || size_t(index) >= a.size())
        return false;
    *out = a[index];
    return true;
}

void HdPunkRayInstancer::UpdateInstanceIndices(SdfPath const &prototypeId)
{
    VtIntArray indices = GetDelegate()->GetInstanceIndices(GetId(), prototypeId);
    // Instancers have no categories dirty bit; refresh them with the indices.
    // Native instancers get categories per instance; a point instancer's
    // membership is published as the instancer prim's own categories and
    // applies to all its instances (HdsiLightLinkingSceneIndex).
    std::vector<VtArray<TfToken>> categories = GetDelegate()->GetInstanceCategories(GetId());
    VtArray<TfToken> own = GetDelegate()->GetCategories(GetId());
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _indices[prototypeId] = indices;
        _categories = std::move(categories);
        _ownCategories = std::move(own);
    }
    if (GetParentId().IsEmpty())
        return;
    if (HdInstancer *parent = GetDelegate()->GetRenderIndex().GetInstancer(GetParentId()))
        static_cast<HdPunkRayInstancer *>(parent)->UpdateInstanceIndices(GetId());
}

VtMatrix4dArray HdPunkRayInstancer::ComputeInstanceTransforms(SdfPath const &prototypeId,
                                                           float time)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_visible)
        return {};
    auto it = _indices.find(prototypeId);
    if (it == _indices.end())
        return {};
    const VtIntArray &indices = it->second;
    GfMatrix4d instancerXf = HdPunkRay_XformAt(_xform, time);
    VtMatrix4dArray xfs(indices.size());
    for (size_t i = 0; i < indices.size(); ++i)
        xfs[i] = instancerXf;

    std::map<TfToken, VtValue> values;
    for (auto const &kv : _primvars)
        values[kv.first] = _accelerated && kv.first == HdInstancerTokens->instanceTranslations
                               ? VtValue(HdPunkRay_PointsAt(_Points(kv.second), time, true))
                               : _ValueAt(kv.second, time);
    auto find = [&](TfToken const &t) -> const VtValue * {
        auto it = values.find(t);
        return it == values.end() ? nullptr : &it->second;
    };
    if (const VtValue *v = find(HdInstancerTokens->instanceTranslations)) {
        for (size_t i = 0; i < indices.size(); ++i) {
            GfVec3f t; GfVec3d td;
            GfMatrix4d m(1);
            if (_Sample(*v, indices[i], &t)) m.SetTranslate(GfVec3d(t));
            else if (_Sample(*v, indices[i], &td)) m.SetTranslate(td);
            else continue;
            xfs[i] = m * xfs[i];
        }
    }
    if (const VtValue *v = find(HdInstancerTokens->instanceRotations)) {
        for (size_t i = 0; i < indices.size(); ++i) {
            GfQuatd q; GfQuatf qf; GfQuath qh; GfVec4f q4;
            if (_Sample(*v, indices[i], &qh)) q = GfQuatd(qh);
            else if (_Sample(*v, indices[i], &qf)) q = GfQuatd(qf);
            else if (_Sample(*v, indices[i], &q4)) q = GfQuatd(q4[0], q4[1], q4[2], q4[3]);
            else if (!_Sample(*v, indices[i], &q)) continue;
            GfMatrix4d m(1);
            m.SetRotate(q);
            xfs[i] = m * xfs[i];
        }
    }
    if (const VtValue *v = find(HdInstancerTokens->instanceScales)) {
        for (size_t i = 0; i < indices.size(); ++i) {
            GfVec3f s; GfVec3d sd;
            GfMatrix4d m(1);
            if (_Sample(*v, indices[i], &s)) m.SetScale(GfVec3d(s));
            else if (_Sample(*v, indices[i], &sd)) m.SetScale(sd);
            else continue;
            xfs[i] = m * xfs[i];
        }
    }
    if (const VtValue *v = find(HdInstancerTokens->instanceTransforms)) {
        for (size_t i = 0; i < indices.size(); ++i) {
            GfMatrix4d m;
            if (_Sample(*v, indices[i], &m))
                xfs[i] = m * xfs[i];
        }
    }

    if (GetParentId().IsEmpty())
        return xfs;
    HdInstancer *parent = GetDelegate()->GetRenderIndex().GetInstancer(GetParentId());
    if (!parent)
        return xfs;
    VtMatrix4dArray parentXfs =
        static_cast<HdPunkRayInstancer *>(parent)->ComputeInstanceTransforms(GetId(), time);
    VtMatrix4dArray result(parentXfs.size() * xfs.size());
    for (size_t i = 0; i < parentXfs.size(); ++i)
        for (size_t j = 0; j < xfs.size(); ++j)
            result[i * xfs.size() + j] = xfs[j] * parentXfs[i];
    return result;
}

bool HdPunkRayInstancer::ComputeInstancePrimvar(SdfPath const &prototypeId,
                                             std::string const &name, int width,
                                             std::vector<float> *values, std::vector<char> *has)
{
    size_t n = 0;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_visible)
            return false;
        auto it = _indices.find(prototypeId);
        if (it == _indices.end())
            return false;
        const VtIntArray &indices = it->second;
        n = indices.size();
        values->assign(n * width, 0.f);
        has->assign(n, 0);
        auto pv = _primvars.find(TfToken(name));
        if (pv == _primvars.end() && name == "Cd")
            pv = _primvars.find(HdTokens->displayColor);
        std::vector<float> flat;
        if (pv != _primvars.end() && HdPunkRay_FlattenPrimvar(_ValueAt(pv->second, 0.f), width, &flat)) {
            const size_t count = flat.size() / width;
            for (size_t i = 0; i < n; ++i) {
                const int e = indices[i];
                if (e < 0 || size_t(e) >= count)
                    continue;
                std::copy(flat.begin() + size_t(e) * width, flat.begin() + size_t(e + 1) * width,
                          values->begin() + i * width);
                (*has)[i] = 1;
                found = true;
            }
        }
    }
    if (GetParentId().IsEmpty())
        return found;
    HdInstancer *parent = GetDelegate()->GetRenderIndex().GetInstancer(GetParentId());
    if (!parent)
        return found;
    std::vector<float> pvals;
    std::vector<char> phas;
    const bool pfound = static_cast<HdPunkRayInstancer *>(parent)->ComputeInstancePrimvar(
        GetId(), name, width, &pvals, &phas);
    const size_t np = phas.size();
    if (np == 0)
        return found;
    std::vector<float> rv(np * n * width, 0.f);
    std::vector<char> rh(np * n, 0);
    for (size_t i = 0; i < np; ++i)
        for (size_t j = 0; j < n; ++j) {
            const size_t r = i * n + j;
            if ((*has)[j]) {
                std::copy(values->begin() + j * width, values->begin() + (j + 1) * width,
                          rv.begin() + r * width);
                rh[r] = 1;
            } else if (phas[i]) {
                std::copy(pvals.begin() + i * width, pvals.begin() + (i + 1) * width,
                          rv.begin() + r * width);
                rh[r] = 1;
            }
        }
    *values = std::move(rv);
    *has = std::move(rh);
    return found || pfound;
}

std::vector<VtArray<TfToken>> HdPunkRayInstancer::ComputeInstanceCategories(
    SdfPath const &prototypeId)
{
    std::vector<VtArray<TfToken>> cats;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_visible)
            return {};
        auto it = _indices.find(prototypeId);
        if (it == _indices.end())
            return {};
        for (int idx : it->second) {
            cats.push_back(idx >= 0 && size_t(idx) < _categories.size() ? _categories[idx]
                                                                       : VtArray<TfToken>());
            for (TfToken const &t : _ownCategories)
                cats.back().push_back(t);
        }
    }
    if (GetParentId().IsEmpty())
        return cats;
    HdInstancer *parent = GetDelegate()->GetRenderIndex().GetInstancer(GetParentId());
    if (!parent)
        return cats;
    std::vector<VtArray<TfToken>> parentCats =
        static_cast<HdPunkRayInstancer *>(parent)->ComputeInstanceCategories(GetId());
    std::vector<VtArray<TfToken>> result(parentCats.size() * cats.size());
    for (size_t i = 0; i < parentCats.size(); ++i)
        for (size_t j = 0; j < cats.size(); ++j) {
            VtArray<TfToken> &r = result[i * cats.size() + j];
            r = cats[j];
            for (TfToken const &t : parentCats[i])
                r.push_back(t);
        }
    return result;
}

PXR_NAMESPACE_CLOSE_SCOPE
