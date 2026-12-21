// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// hdPunkRay: UsdVolParticleField3DGaussianSplat (Hydra prim type particleField)
// as a pbrt "punkraygaussians" shape (GPUPLAN L5). The splat arrays (float or
// half, as UsdVol authors them) go to a binary file in the render's temp
// directory; pbrt treats splats as semi-transparent emitters (shapes.h).
#include "hdPunkRay.h"
#include "env.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/vt/array.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include <cstdint>
#include <cstdio>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

// UsdVol's attribute names (pxr/usd/usdVol/tokens.h), without linking usdVol.
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (positions)(orientations)(scales)(opacities)
    ((shCoefficients, "radiance:sphericalHarmonicsCoefficients"))
    ((shDegree, "radiance:sphericalHarmonicsDegree")));

bool _Vec3(VtValue const &v, std::vector<float> *out)
{
    out->clear();
    if (v.IsHolding<VtVec3fArray>()) {
        for (const GfVec3f &p : v.UncheckedGet<VtVec3fArray>())
            out->insert(out->end(), {p[0], p[1], p[2]});
        return true;
    }
    if (v.IsHolding<VtVec3hArray>()) {
        for (const GfVec3h &p : v.UncheckedGet<VtVec3hArray>())
            out->insert(out->end(), {float(p[0]), float(p[1]), float(p[2])});
        return true;
    }
    return false;
}

bool _Quat(VtValue const &v, std::vector<float> *out)  // x y z w
{
    out->clear();
    if (v.IsHolding<VtQuatfArray>()) {
        for (const GfQuatf &q : v.UncheckedGet<VtQuatfArray>()) {
            const GfVec3f &im = q.GetImaginary();
            out->insert(out->end(), {im[0], im[1], im[2], q.GetReal()});
        }
        return true;
    }
    if (v.IsHolding<VtQuathArray>()) {
        for (const GfQuath &q : v.UncheckedGet<VtQuathArray>()) {
            const GfVec3h &im = q.GetImaginary();
            out->insert(out->end(),
                        {float(im[0]), float(im[1]), float(im[2]), float(q.GetReal())});
        }
        return true;
    }
    return false;
}

bool _Floats(VtValue const &v, std::vector<float> *out)
{
    out->clear();
    if (v.IsHolding<VtFloatArray>()) {
        const VtFloatArray &a = v.UncheckedGet<VtFloatArray>();
        out->assign(a.begin(), a.end());
        return true;
    }
    if (v.IsHolding<VtHalfArray>()) {
        for (const GfHalf &h : v.UncheckedGet<VtHalfArray>())
            out->push_back(float(h));
        return true;
    }
    return false;
}

}  // namespace

HdPunkRayParticleField::HdPunkRayParticleField(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdRprim(id), HdPunkRayGeom(delegate)
{
}

HdPunkRayParticleField::~HdPunkRayParticleField() { _ForgetFile(); }

void HdPunkRayParticleField::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

TfTokenVector const &HdPunkRayParticleField::GetBuiltinPrimvarNames() const
{
    static const TfTokenVector names;
    return names;
}

HdDirtyBits HdPunkRayParticleField::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr | HdChangeTracker::DirtyPoints |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility |
           HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyInstancer |
           HdChangeTracker::DirtyCategories | HdChangeTracker::DirtyMaterialId;
}

void HdPunkRayParticleField::Sync(HdSceneDelegate *sd, HdRenderParam *renderParam,
                               HdDirtyBits *dirtyBits, TfToken const &reprToken)
{
    SdfPath const &id = GetId();
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    _TextChanged(*dirtyBits);  // SCENEAPI step 13: the cached text is stale

    if (HdChangeTracker::IsTransformDirty(*dirtyBits, id))
        _SyncTransform(sd);
    if (*dirtyBits & HdChangeTracker::DirtyCategories)
        _SyncCategories(sd);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (HdChangeTracker::IsVisibilityDirty(*dirtyBits, id))
            _UpdateVisibility(sd, dirtyBits);
        _visible = IsVisible();
    }
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        (*dirtyBits & HdChangeTracker::DirtyPoints)) {
        _SyncOverrides(sd);
        _SyncSplats(sd);
    }

    _UpdateInstancer(sd, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(sd->GetRenderIndex(), GetInstancerId());
    _SyncInstancing(sd);

    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

void HdPunkRayParticleField::_SyncSplats(HdSceneDelegate *sd)
{
    SdfPath const &id = GetId();
    std::vector<float> pos, quat, scl, opa, sh;
    if (!_Vec3(sd->Get(id, _tokens->positions), &pos) || pos.empty()) {
        std::lock_guard<std::mutex> lock(_mutex);
        _ForgetFile();
        _splats = _Splats();
        _count = 0;
        return;
    }
    const size_t n = pos.size() / 3;
    if (!_Quat(sd->Get(id, _tokens->orientations), &quat) || quat.size() != 4 * n) {
        quat.assign(4 * n, 0.f);
        for (size_t i = 0; i < n; ++i)
            quat[4 * i + 3] = 1.f;
    }
    if (!_Vec3(sd->Get(id, _tokens->scales), &scl) || scl.size() != 3 * n)
        scl.assign(3 * n, 1.f);
    if (!_Floats(sd->Get(id, _tokens->opacities), &opa) || opa.size() != n)
        opa.assign(n, 1.f);
    int degree = 0;
    VtValue dv = sd->Get(id, _tokens->shDegree);
    if (dv.IsHolding<int>())
        degree = dv.UncheckedGet<int>();
    if (degree < 0 || degree > 3) {
        PUNKRAY_WARN("hdPunkRay: %s: SH degree %d (0-3 supported); using its first 16 coefficients",
                id.GetText(), degree);
        degree = std::min(std::max(degree, 0), 3);
    }
    size_t nc = size_t(degree + 1) * (degree + 1);
    std::vector<float> all;
    if (_Vec3(sd->Get(id, _tokens->shCoefficients), &all) && all.size() >= 3 * nc * n &&
        all.size() % (3 * n) == 0) {
        const size_t stride = all.size() / (3 * n);  // coefficients per splat
        sh.resize(3 * nc * n);
        for (size_t i = 0; i < n; ++i)
            std::copy(all.begin() + 3 * stride * i, all.begin() + 3 * (stride * i + nc),
                      sh.begin() + 3 * nc * i);
    } else {
        degree = 0;  // no radiance: display grey (0.5)
        nc = 1;
        sh.assign(3 * n, 0.f);
    }

    auto keep = [](std::vector<float> &v) {
        return std::make_shared<const std::vector<float>>(std::move(v));
    };
    std::lock_guard<std::mutex> lock(_mutex);
    _ForgetFile();
    _splats.pos = keep(pos);
    _splats.quat = keep(quat);
    _splats.scl = keep(scl);
    _splats.opa = keep(opa);
    _splats.sh = keep(sh);
    _splats.degree = degree;
    _count = n;
}

void HdPunkRayParticleField::_ForgetFile() const
{
    if (!_file.empty() && !HdPunkRay_HasEnv("KEEP_TMP"))
        unlink(_file.c_str());
    _file.clear();
}

std::string HdPunkRayParticleField::_File() const
{
    if (!_file.empty() || !_splats.pos)
        return _file;
    const std::string path = _delegate->NewTempPath("splats", ".bin");
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) {
        PUNKRAY_WARN("hdPunkRay: can't write %s", path.c_str());
        return "";
    }
    const uint32_t header[3] = {1u, uint32_t(_count), uint32_t(_splats.degree)};
    bool ok = fwrite("HDPBRTGS", 1, 8, f) == 8 && fwrite(header, 4, 3, f) == 3;
    for (const auto *a : {&_splats.pos, &_splats.quat, &_splats.scl, &_splats.opa, &_splats.sh})
        ok = ok && fwrite((*a)->data(), sizeof(float), (*a)->size(), f) == (*a)->size();
    ok = (fclose(f) == 0) && ok;
    if (!ok) {
        PUNKRAY_WARN("hdPunkRay: writing %s failed", path.c_str());
        unlink(path.c_str());
        return "";
    }
    _file = path;
    return _file;
}

std::string HdPunkRayParticleField::_Shapes(std::string const &extra) const
{
    if (!_splats.pos)
        return {};
    const float scale =
        _delegate->GetSetting<float>(HdPunkRaySettingsTokens->splatIntensity, 1.f);
    char buf[96];
    snprintf(buf, sizeof(buf), " \"float scale\" %.9g", scale);
    if (_Buffers()) {
        using B = punkray::SessionBuffer;
        auto add = [&](const char *param, const std::shared_ptr<const std::vector<float>> &v) {
            return _Buffer(param, param, B::Float, v->size(),
                           std::shared_ptr<const void>(v, v->data()));
        };
        char deg[48];
        snprintf(deg, sizeof(deg), " \"integer shdegree\" %d", _splats.degree);
        return "Shape \"punkraygaussians\"" + add("positions", _splats.pos) +
               add("orientations", _splats.quat) + add("scales", _splats.scl) +
               add("opacities", _splats.opa) + add("shcoefficients", _splats.sh) + deg + buf +
               extra + "\n";
    }
    const std::string file = _File();
    if (file.empty())
        return {};
    return "Shape \"punkraygaussians\" \"string filename\" " + HdPunkRay_Quote(file) + buf +
           extra + "\n";
}

PXR_NAMESPACE_CLOSE_SCOPE
