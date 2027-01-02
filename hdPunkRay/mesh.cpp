// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0

#include "hdPunkRay.h"
#include "env.h"
#include "pxr/base/gf/transform.h"
#include "pxr/base/gf/rotation.h"
#include "pxr/base/gf/quatd.h"

#include "pxr/imaging/hd/meshUtil.h"
#include "pxr/imaging/hd/smoothNormals.h"
#include "pxr/imaging/hd/vertexAdjacency.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/pxOsd/tokens.h"

#include <cstdio>
#include <map>
#include <unordered_map>
#include <cstdlib>
#include <unistd.h>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (st)(uv)(st0)(UVMap)(map1));

HdPunkRayMesh::HdPunkRayMesh(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdMesh(id), HdPunkRayGeom(delegate)
{
}

HdPunkRayMesh::~HdPunkRayMesh()
{
    if (HdPunkRay_HasEnv("KEEP_TMP"))
        return;
    if (!_plyPath.empty())
        unlink(_plyPath.c_str());
}

void HdPunkRayMesh::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

HdDirtyBits HdPunkRayMesh::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr |
           HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility |
           HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyNormals |
           HdChangeTracker::DirtyInstancer | HdChangeTracker::DirtyCategories | HdChangeTracker::DirtyMaterialId |
           HdChangeTracker::DirtySubdivTags | HdChangeTracker::DirtyDisplayStyle;
}

namespace {

// Hd_SmoothNormals follows the face winding as authored, but HdMeshUtil's
// triangles are already flipped for leftHanded meshes (and so is the geometric
// normal pbrt computes): flip the smooth normals to match, or they point
// inside and pbrt turns the surface inside out (a subsurface walk then treats
// every hit from outside as an exit).
static void HdPunkRay_OrientSmoothNormals(const HdMeshTopology &topology, VtVec3fArray *n)
{
    if (topology.GetOrientation() != PxOsdOpenSubdivTokens->leftHanded)
        return;
    for (GfVec3f &v : *n)
        v = -v;
}

template <typename T>
VtArray<T> _Triangulated(HdMeshUtil &util, VtArray<T> const &src, HdType type)
{
    VtValue out;
    HdMeshComputationResult r =
        util.ComputeTriangulatedFaceVaryingPrimvar(src.cdata(), (int)src.size(), type, &out);
    if (r == HdMeshComputationResult::Unchanged)  // already all triangles
        return src;
    if (r == HdMeshComputationResult::Success && out.IsHolding<VtArray<T>>())
        return out.UncheckedGet<VtArray<T>>();
    return {};
}

}  // namespace

void HdPunkRayMesh::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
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

    const bool geomDirty =
        HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points) ||
        HdChangeTracker::IsTopologyDirty(*dirtyBits, id) ||
        HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        (*dirtyBits & HdChangeTracker::DirtyNormals) ||
        HdChangeTracker::IsDisplayStyleDirty(*dirtyBits, id);
    if (geomDirty) {
        _WritePly(sceneDelegate, *dirtyBits);
        _SyncExtent(sceneDelegate);  // PERFPLAN P1.6 (dicing)
    }

    _UpdateInstancer(sceneDelegate, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(sceneDelegate->GetRenderIndex(),
                                          GetInstancerId());
    _SyncInstancing(sceneDelegate);

    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

// Write a binary PLY (positions, optional normals and uvs, triangles).
bool HdPunkRay_WritePlyFile(const std::string &path, const std::string &comment,
                          const std::vector<GfVec3f> &p, const std::vector<GfVec3f> &n,
                          const std::vector<GfVec2f> &uv, const std::vector<int32_t> &indices)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const bool hasN = !n.empty(), hasUV = !uv.empty();
    const size_t numTris = indices.size() / 3;
    fprintf(f, "ply\nformat binary_little_endian 1.0\n");
    fprintf(f, "comment hdPunkRay %s\n", comment.c_str());
    fprintf(f, "element vertex %zu\n", p.size());
    fprintf(f, "property float x\nproperty float y\nproperty float z\n");
    if (hasN)
        fprintf(f, "property float nx\nproperty float ny\nproperty float nz\n");
    if (hasUV)
        fprintf(f, "property float u\nproperty float v\n");
    fprintf(f, "element face %zu\n", numTris);
    fprintf(f, "property list uchar int vertex_indices\nend_header\n");
    std::vector<float> vbuf;
    vbuf.reserve(p.size() * (3 + (hasN ? 3 : 0) + (hasUV ? 2 : 0)));
    for (size_t i = 0; i < p.size(); ++i) {
        vbuf.insert(vbuf.end(), {p[i][0], p[i][1], p[i][2]});
        if (hasN)
            vbuf.insert(vbuf.end(), {n[i][0], n[i][1], n[i][2]});
        if (hasUV)
            vbuf.insert(vbuf.end(), {uv[i][0], uv[i][1]});
    }
    fwrite(vbuf.data(), sizeof(float), vbuf.size(), f);
    std::vector<uint8_t> fbuf(numTris * 13);
    for (size_t t = 0; t < numTris; ++t) {
        uint8_t *d = &fbuf[t * 13];
        d[0] = 3;
        memcpy(d + 1, &indices[t * 3], 12);
    }
    fwrite(fbuf.data(), 1, fbuf.size(), f);
    return fclose(f) == 0;
}

// GPUPLAN L10: the bake camera reads the mesh's own PLY (refined, object space).
std::string HdPunkRayMesh::BakePly(bool *hasUV) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (hasUV)
        *hasUV = _hasUV;
    return _PlyFile();
}

std::string HdPunkRayMesh::_PlyFile() const
{
    if (!_plyPath.empty() || !_ply.P)
        return _plyPath;
    std::string path = _delegate->NewTempPath("mesh", ".ply");
    if (!HdPunkRay_WritePlyData(path, GetId().GetString(), _ply)) {
        PUNKRAY_WARN("hdPunkRay: cannot write %s", path.c_str());
        return "";
    }
    _plyPath = path;
    return _plyPath;
}

// Points at time t from samples (linear between neighbors; nearest when the
// sizes differ).
VtVec3fArray HdPunkRay_PointsAt(const HdTimeSampleArray<VtVec3fArray, 4> &sa, float t,
                                bool accelerated)
{
    if (accelerated && sa.count >= 3) {
        size_t m = 1;  // the middle one of the three
        while (m + 2 < sa.count && sa.times[m] < t)
            ++m;
        const VtVec3fArray &a = sa.values[m - 1], &b = sa.values[m], &c = sa.values[m + 1];
        const double ta = sa.times[m - 1], tb = sa.times[m], tc = sa.times[m + 1];
        if (ta < tb && tb < tc && a.size() == b.size() && b.size() == c.size()) {
            const float wa = float((t - tb) * (t - tc) / ((ta - tb) * (ta - tc)));
            const float wc = float((t - ta) * (t - tb) / ((tc - ta) * (tc - tb)));
            VtVec3fArray r(b.size());
            for (size_t k = 0; k < b.size(); ++k)  // (from b: exact where nothing moves)
                r[k] = b[k] + wa * (a[k] - b[k]) + wc * (c[k] - b[k]);
            return r;
        }
    }
    if (sa.count == 1 || t <= sa.times[0])
        return sa.values[0];
    if (t >= sa.times[sa.count - 1])
        return sa.values[sa.count - 1];
    size_t i = 0;
    while (i + 1 < sa.count && sa.times[i + 1] < t)
        ++i;
    const VtVec3fArray &a = sa.values[i], &b = sa.values[i + 1];
    const float t0 = sa.times[i], t1 = sa.times[i + 1];
    const float u = t1 > t0 ? (t - t0) / (t1 - t0) : 0.f;
    if (a.size() != b.size())
        return u < 0.5f ? a : b;
    VtVec3fArray r(a.size());
    for (size_t k = 0; k < a.size(); ++k)
        r[k] = a[k] + u * (b[k] - a[k]);
    return r;
}

bool HdPunkRay_Accelerated(HdSceneDelegate *sd, SdfPath const &id,
                           const HdTimeSampleArray<VtVec3fArray, 4> &sa)
{
    if (sa.count < 3)
        return false;
    const VtValue av = sd->Get(id, HdTokens->accelerations);
    if (!av.IsHolding<VtVec3fArray>())
        return false;
    const VtVec3fArray &acc = av.UncheckedGet<VtVec3fArray>();
    const size_t n = sa.values[0].size();
    if (n == 0 || acc.size() < n)
        return false;
    for (size_t k = 0; k < sa.count; ++k)
        if (sa.values[k].size() != n)
            return false;
    size_t most = 0;
    for (size_t i = 1; i < n; ++i)
        if (acc[i].GetLengthSq() > acc[most].GetLengthSq())
            most = i;
    const GfVec3d a(acc[most]);
    if (a.GetLengthSq() == 0)
        return false;
    // (Points with samples of their own may have accelerations too, which USD then ignores:
    // theirs don't bend along a, by the same amount over equal times.)
    const size_t e = sa.count - 1, m = e / 2;
    const double d0 = sa.times[m] - sa.times[0], d1 = sa.times[e] - sa.times[m];
    if (d0 <= 0 || d1 <= 0)
        return false;
    const GfVec3d p0(sa.values[0][most]), p1(sa.values[m][most]), p2(sa.values[e][most]);
    const GfVec3d bend = ((p2 - p1) / d1 - (p1 - p0) / d0) * 2 / (d0 + d1);
    const double along = GfDot(bend, a) / a.GetLengthSq();
    return along > 0 && (bend - along * a).GetLength() < 0.01 * bend.GetLength();
}

void HdPunkRayMesh::_WritePly(HdSceneDelegate *sd, HdDirtyBits dirtyBits)
{
    SdfPath const &id = GetId();

    VtValue pointsValue = sd->Get(id, HdTokens->points);
    VtVec3fArray points;
    if (pointsValue.IsHolding<VtVec3fArray>())
        points = pointsValue.UncheckedGet<VtVec3fArray>();

    HdMeshTopology topology = GetMeshTopology(sd);
    const size_t numBasePoints = points.size();

    // Texture coordinates (fetched before subdivision, which refines them).
    HdPunkRayPrimvar uvPv = HdPunkRay_FindPrimvar(sd, id, {_tokens->st, _tokens->uv, _tokens->st0,
                                          _tokens->UVMap, _tokens->map1}, true);

    // Subdivision: catmullClark and loop meshes are refined uniformly and then
    // treated as plain polygons (smooth normals; authored normals are ignored,
    // as for any subdivision surface).
    std::shared_ptr<HdPunkRaySubdiv> subdiv;
    const int subdivLevel = std::min(
        6, _delegate->GetSetting<int>(HdPunkRaySettingsTokens->subdivLevel, 2));
    if (subdivLevel > 0 && !points.empty()) {
        // Face-varying uvs: weld equal values per vertex into OpenSubdiv's
        // value indices, so shared corners refine smoothly and seams stay.
        VtIntArray fvIndices;
        VtVec2fArray fvValues;
        const VtIntArray &fvi = topology.GetFaceVertexIndices();
        const bool uvFV = uvPv.valid && uvPv.interp == HdInterpolationFaceVarying &&
                          uvPv.value.IsHolding<VtVec2fArray>() &&
                          uvPv.value.UncheckedGet<VtVec2fArray>().size() == fvi.size();
        if (uvFV) {
            const VtVec2fArray &uv = uvPv.value.UncheckedGet<VtVec2fArray>();
            std::map<std::pair<int, std::pair<float, float>>, int> weld;
            fvIndices.resize(fvi.size());
            for (size_t c = 0; c < fvi.size(); ++c) {
                auto key = std::make_pair(fvi[c], std::make_pair(uv[c][0], uv[c][1]));
                auto it = weld.find(key);
                if (it == weld.end()) {
                    it = weld.emplace(key, int(fvValues.size())).first;
                    fvValues.push_back(uv[c]);
                }
                fvIndices[c] = it->second;
            }
        }
        // Creases, corners and interpolation rules come separately from the
        // topology.
        topology.SetSubdivTags(sd->GetSubdivTags(id));
        subdiv = HdPunkRaySubdiv::Create(topology, subdivLevel, uvFV ? &fvIndices : nullptr, id);
        if (subdiv) {
            VtVec3fArray refined = subdiv->RefinePoints(points);
            if (refined.empty()) {
                subdiv.reset();
            } else {
                points = refined;
                if (uvFV) {
                    uvPv.value = VtValue(subdiv->RefineFaceVaryingUV(fvValues));
                } else if (uvPv.valid && uvPv.value.IsHolding<VtVec2fArray>() &&
                           (uvPv.interp == HdInterpolationVertex ||
                            uvPv.interp == HdInterpolationVarying)) {
                    uvPv.value = VtValue(subdiv->RefineVertexUV(
                        uvPv.value.UncheckedGet<VtVec2fArray>(),
                        uvPv.interp == HdInterpolationVarying));
                } else if (uvPv.valid && uvPv.interp != HdInterpolationConstant) {
                    uvPv = HdPunkRayPrimvar();  // uniform uvs: not refined
                }
                topology = subdiv->RefinedTopology();
            }
        }
    }

    HdMeshUtil util(&topology, id);
    VtVec3iArray tris;
    VtIntArray primParams;
    util.ComputeTriangleIndices(&tris, &primParams);

    // Drop triangles with out-of-range indices (bad topology).
    const size_t numTrisBeforeDrop = tris.size();
    {
        VtVec3iArray good;
        VtIntArray goodParams;
        good.reserve(tris.size());
        const int n = (int)points.size();
        for (size_t i = 0; i < tris.size(); ++i) {
            const GfVec3i &t = tris[i];
            if (t[0] >= 0 && t[1] >= 0 && t[2] >= 0 && t[0] < n && t[1] < n && t[2] < n) {
                good.push_back(t);
                if (i < primParams.size())
                    goodParams.push_back(primParams[i]);
            }
        }
        tris = good;
        primParams = goodParams;
    }

    static const bool debug = HdPunkRay_HasEnv("DEBUG");
    if (debug) {
        for (HdInterpolation i : {HdInterpolationConstant, HdInterpolationUniform,
                                  HdInterpolationVarying, HdInterpolationVertex,
                                  HdInterpolationFaceVarying})
            for (const HdPrimvarDescriptor &pv : sd->GetPrimvarDescriptors(id, i))
                fprintf(stderr, "hdPunkRay: %s primvar %s interp %d role %s type %s\n",
                        id.GetText(), pv.name.GetText(), int(i), pv.role.GetText(),
                        sd->Get(id, pv.name).GetTypeName().c_str());
        fprintf(stderr, "hdPunkRay: %s scheme %s points %zu (subdivided %d)\n", id.GetText(),
                topology.GetScheme().GetText(), points.size(), subdiv ? subdivLevel : 0);
    }

    // Normals.
    HdPunkRayPrimvar nPv =
        subdiv ? HdPunkRayPrimvar() : HdPunkRay_FindPrimvar(sd, id, {HdTokens->normals});
    VtVec3fArray normals;
    HdInterpolation nInterp = HdInterpolationVertex;
    if (nPv.valid && nPv.value.IsHolding<VtVec3fArray>()) {
        normals = nPv.value.UncheckedGet<VtVec3fArray>();
        nInterp = nPv.interp;
    }
    if (normals.empty()) {
        const TfToken scheme = topology.GetScheme();
        if (scheme != PxOsdOpenSubdivTokens->none &&
            scheme != PxOsdOpenSubdivTokens->bilinear && !points.empty()) {
            Hd_VertexAdjacency adjacency;
            adjacency.BuildAdjacencyTable(&topology);
            normals = Hd_SmoothNormals::ComputeSmoothNormals(&adjacency, (int)points.size(),
                                                             points.cdata());
            HdPunkRay_OrientSmoothNormals(topology, &normals);
            nInterp = HdInterpolationVertex;
        }
    }
    bool nVertex = (nInterp == HdInterpolationVertex || nInterp == HdInterpolationVarying) &&
                   normals.size() == points.size();
    bool nFaceVarying = nInterp == HdInterpolationFaceVarying;
    if (nFaceVarying)
        normals = _Triangulated(util, normals, HdTypeFloatVec3);

    // Texture coordinates.
    VtVec2fArray uvs;
    bool uvVertex = false, uvFaceVarying = false;
    if (uvPv.valid && uvPv.value.IsHolding<VtVec2fArray>()) {
        uvs = uvPv.value.UncheckedGet<VtVec2fArray>();
        uvVertex = (uvPv.interp == HdInterpolationVertex ||
                    uvPv.interp == HdInterpolationVarying) && uvs.size() == points.size();
        uvFaceVarying = uvPv.interp == HdInterpolationFaceVarying;
        if (uvFaceVarying)
            uvs = _Triangulated(util, uvs, HdTypeFloatVec2);
    }
    // Face-varying arrays are per triangle corner, matched to the *original*
    // triangle list; recompute their indices if we dropped bad triangles.
    const size_t numTris = tris.size();
    if (nFaceVarying && normals.size() != numTris * 3)
        nFaceVarying = false;
    if (uvFaceVarying && uvs.size() != numTris * 3)
        uvFaceVarying = false;
    if (debug)
        fprintf(stderr, "hdPunkRay: %s tris %zu normals %zu (fv %d v %d) uvs %zu (fv %d v %d)\n",
                id.GetText(), numTris, normals.size(), nFaceVarying, nVertex, uvs.size(),
                uvFaceVarying, uvVertex);
    const bool hasN = nVertex || nFaceVarying;
    const bool hasUV = uvVertex || uvFaceVarying;
    const bool unweld = nFaceVarying || uvFaceVarying;

    _SyncDisplayColor(sd);

    // PLY vertex arrays. Face-varying data splits the mesh's vertices: one
    // PLY vertex per point and distinct (bitwise) face-varying normal and uv,
    // so every corner keeps its values and corners that agree share a vertex
    // (PUNKRAY_WELD=0: one vertex per corner, as before). A welded vertex
    // takes its first corner's other face-varying primvars (_PrimvarValues).
    std::vector<int> source;  // PLY vertex -> point index
    std::vector<size_t> corner;
    std::vector<int32_t> indices(numTris * 3);
    static const bool weld = HdPunkRay_Getenv("WELD", "1") != "0";
    if (unweld && weld) {
        struct Key {
            uint32_t w[6];
            bool operator==(const Key &o) const { return !memcmp(w, o.w, sizeof(w)); }
        };
        struct KeyHash {
            size_t operator()(const Key &k) const {
                uint64_t h = 1469598103934665603ull;
                for (uint32_t x : k.w)
                    h = (h ^ x) * 1099511628211ull;
                return size_t(h);
            }
        };
        std::unordered_map<Key, int32_t, KeyHash> seen;
        seen.reserve(points.size() * 2);
        source.reserve(points.size());
        corner.reserve(points.size());
        for (size_t t = 0; t < numTris; ++t)
            for (int k = 0; k < 3; ++k) {
                const size_t c = t * 3 + k;
                Key key{};
                key.w[0] = uint32_t(tris[t][k]);
                if (nFaceVarying)
                    memcpy(&key.w[1], normals[c].data(), 12);
                if (uvFaceVarying)
                    memcpy(&key.w[4], uvs[c].data(), 8);
                auto [it, added] = seen.emplace(key, int32_t(source.size()));
                if (added) {
                    source.push_back(tris[t][k]);
                    corner.push_back(c);
                }
                indices[c] = it->second;
            }
    } else if (unweld) {
        for (size_t t = 0; t < numTris; ++t)
            for (int k = 0; k < 3; ++k) {
                source.push_back(tris[t][k]);
                corner.push_back(t * 3 + k);
                indices[t * 3 + k] = int32_t(t * 3 + k);
            }
    } else {
        for (size_t v = 0; v < points.size(); ++v) {
            source.push_back(int(v));
            corner.push_back(v);
        }
        for (size_t t = 0; t < numTris; ++t)
            for (int k = 0; k < 3; ++k)
                indices[t * 3 + k] = tris[t][k];
    }
    std::vector<GfVec3f> plyP(source.size()), plyN;
    std::vector<GfVec2f> plyUV;
    for (size_t v = 0; v < source.size(); ++v)
        plyP[v] = points[source[v]];
    if (hasN) {
        plyN.resize(source.size());
        for (size_t v = 0; v < source.size(); ++v)
            plyN[v] = nFaceVarying ? normals[corner[v]] : normals[source[v]];
    }
    if (hasUV) {
        plyUV.resize(source.size());
        for (size_t v = 0; v < source.size(); ++v)
            plyUV[v] = uvFaceVarying ? uvs[corner[v]] : uvs[source[v]];
    }

    // The PLY file is written when a path is needed (_PlyFile).
    const size_t writtenTris = tris.empty() ? 0 : numTris;

    // Deformation blur: keep the time-sampled points (when they really move
    // and keep their count) and what's needed to rebuild the PLY from them.
    std::unique_ptr<_Motion> motion;
    if (writtenTris) {
        const float w = HdPunkRay_SampleWindow;
        HdTimeSampleArray<VtValue, 4> sa;
        sd->SamplePrimvar(id, HdTokens->points, -w, w, &sa);
        bool moving = false, ok = sa.count > 1;
        for (size_t k = 0; ok && k < sa.count; ++k) {
            ok = sa.values[k].IsHolding<VtVec3fArray>() &&
                 sa.values[k].UncheckedGet<VtVec3fArray>().size() == numBasePoints;
            if (ok && k > 0)
                moving |= sa.values[k].UncheckedGet<VtVec3fArray>() !=
                          sa.values[0].UncheckedGet<VtVec3fArray>();
        }
        if (ok && moving) {
            motion = std::make_unique<_Motion>();
            motion->points.Resize(sa.count);
            for (size_t k = 0; k < sa.count; ++k) {
                motion->points.times[k] = sa.times[k];
                motion->points.values[k] = sa.values[k].UncheckedGet<VtVec3fArray>();
            }
            motion->accelerated = HdPunkRay_Accelerated(sd, id, motion->points);
            motion->source = source;
            motion->indices = indices;
            const bool smooth = hasN && nVertex && !nPv.valid;
            motion->smoothNormals = smooth;
            if (smooth)
                motion->topology = topology;
            else if (hasN)
                motion->normals.assign(plyN.begin(), plyN.end());
            motion->subdiv = subdiv;
            motion->uvs = plyUV;  // (copies: the buffers are moved below)
            if (debug)
                fprintf(stderr, "hdPunkRay: %s deforms (%zu point samples, %g..%g)\n",
                        id.GetText(), sa.count, sa.times[0], sa.times[sa.count - 1]);
        }
    }

    _PvSource pvs;
    pvs.sd = sd;
    pvs.source = source;
    pvs.corner = corner;
    pvs.unweld = unweld;
    pvs.tris = tris;
    pvs.primParams = primParams;
    pvs.topology = topology;
    pvs.subdiv = subdiv;
    pvs.numBasePoints = numBasePoints;
    if (numTrisBeforeDrop != tris.size())
        pvs.primParams.clear();  // face-varying data no longer lines up

    std::lock_guard<std::mutex> lock(_mutex);
    if (!_plyPath.empty())
        unlink(_plyPath.c_str());  // a running pbrt keeps its open handle
    _pv = std::move(pvs);
    _ForgetPrimvarFiles();
    _pvValues.clear();
    _plyPath.clear();
    _ply = HdPunkRayPlyData();
    if (writtenTris) {
        _ply.P = std::make_shared<const std::vector<GfVec3f>>(std::move(plyP));
        if (!plyN.empty())
            _ply.N = std::make_shared<const std::vector<GfVec3f>>(std::move(plyN));
        if (!plyUV.empty())
            _ply.uv = std::make_shared<const std::vector<GfVec2f>>(std::move(plyUV));
        _ply.indices = std::make_shared<const std::vector<int32_t>>(std::move(indices));
    }
    _hasUV = hasUV;
    _numTriangles = writtenTris;
    _motion = std::move(motion);
    for (const std::string &m : _motionPlys)
        unlink(m.c_str());
    _motionPlys.clear();
    _motionPoses.clear();
    _motionTimes.clear();
}

void HdPunkRayMesh::_UpdateMotion(std::vector<float> const &times) const
{
    if (!_motion || times.size() < 2)
        return;
    if (times == _motionTimes && _motionPoses.size() == times.size())
        return;
    for (const std::string &m : _motionPlys)
        unlink(m.c_str());
    _motionPlys.clear();
    _motionPoses.clear();
    _motionTimes = times;
    const _Motion &mo = *_motion;
    std::vector<HdPunkRayPlyData> poses;
    for (size_t e = 0; e < times.size(); ++e) {
        VtVec3fArray pts = HdPunkRay_PointsAt(mo.points, times[e], mo.accelerated);
        if (mo.subdiv)
            pts = mo.subdiv->RefinePoints(pts);
        if (pts.empty()) {
            _motionTimes.clear();
            return;
        }
        std::vector<GfVec3f> p(mo.source.size()), n;
        for (size_t v = 0; v < mo.source.size(); ++v)
            p[v] = pts[mo.source[v]];
        if (mo.smoothNormals) {
            HdMeshTopology topo = mo.topology;
            Hd_VertexAdjacency adjacency;
            adjacency.BuildAdjacencyTable(&topo);
            VtVec3fArray sn = Hd_SmoothNormals::ComputeSmoothNormals(&adjacency,
                                                                     (int)pts.size(),
                                                                     pts.cdata());
            HdPunkRay_OrientSmoothNormals(topo, &sn);
            n.resize(mo.source.size());
            for (size_t v = 0; v < mo.source.size(); ++v)
                n[v] = sn[mo.source[v]];
        } else if (!mo.normals.empty()) {
            n.assign(mo.normals.begin(), mo.normals.end());
        }
        HdPunkRayPlyData pose;
        pose.P = std::make_shared<const std::vector<GfVec3f>>(std::move(p));
        if (!n.empty())
            pose.N = std::make_shared<const std::vector<GfVec3f>>(std::move(n));
        pose.uv = _ply.uv;
        pose.indices = _ply.indices;
        poses.push_back(std::move(pose));
    }
    _motionPoses = std::move(poses);
}

const std::vector<std::string> &HdPunkRayMesh::_MotionPlys() const
{
    if (_motionPlys.size() == _motionPoses.size())
        return _motionPlys;
    std::vector<std::string> paths;
    for (const HdPunkRayPlyData &pose : _motionPoses) {
        paths.push_back(_delegate->NewTempPath("motion", ".ply"));
        if (!HdPunkRay_WritePlyData(paths.back(), GetId().GetString(), pose)) {
            PUNKRAY_WARN("hdPunkRay: cannot write %s", paths.back().c_str());
            for (const std::string &q : paths)
                unlink(q.c_str());
            _motionPlys.clear();
            return _motionPlys;
        }
    }
    _motionPlys = std::move(paths);
    return _motionPlys;
}

HdPunkRayGeom::FloatsPtr HdPunkRayMesh::_PrimvarValues(std::string const &name, int width) const
{
    const std::string key = name + "#" + std::to_string(width);
    auto cached = _pvValues.find(key);
    if (cached != _pvValues.end())
        return cached->second;
    FloatsPtr &file = _pvValues[key];
    const _PvSource &pv = _pv;
    if (!pv.sd || pv.source.empty())
        return file;
    SdfPath const &id = GetId();
    auto warn = [&](const char *why) {
        if (_pvWarned.insert(key).second)
            PUNKRAY_WARN("hdPunkRay: %s primvar %s: %s; the material uses its default.",
                    id.GetText(), name.c_str(), why);
    };
    // The primvar and its interpolation (Houdini's Cd is displayColor).
    HdInterpolation interp = HdInterpolationCount;
    std::vector<float> vals;
    bool unsupported = false;
    if (!HdPunkRay_FetchPrimvar(pv.sd, id, name, width, &interp, &vals, &unsupported)) {
        if (unsupported)
            warn("unsupported value type");
        return file;  // absent: the default, silently
    }
    const size_t count = vals.size() / width;
    const size_t nv = pv.source.size();
    std::vector<float> out(nv * width, 0.f);
    auto at = [&](size_t e, int k) { return vals[e * width + k]; };
    // Per-corner values (face-varying, uniform): to PLY vertices, averaged
    // over the corners when the mesh isn't unwelded.
    auto fromCorners = [&](const std::vector<float> &cv) {
        if (pv.unweld) {
            for (size_t v = 0; v < nv; ++v)
                for (int k = 0; k < width; ++k)
                    out[v * width + k] = cv[pv.corner[v] * width + k];
            return;
        }
        std::vector<int> n(nv, 0);
        for (size_t t = 0; t < pv.tris.size(); ++t)
            for (int c = 0; c < 3; ++c) {
                const int v = pv.tris[t][c];
                if (v < 0 || size_t(v) >= nv)
                    continue;
                for (int k = 0; k < width; ++k)
                    out[v * width + k] += cv[(t * 3 + c) * width + k];
                ++n[v];
            }
        for (size_t v = 0; v < nv; ++v)
            if (n[v])
                for (int k = 0; k < width; ++k)
                    out[v * width + k] /= float(n[v]);
    };
    if (interp == HdInterpolationConstant) {
        for (size_t v = 0; v < nv; ++v)
            for (int k = 0; k < width; ++k)
                out[v * width + k] = at(0, k);
    } else if (interp == HdInterpolationVertex || interp == HdInterpolationVarying) {
        if (count != pv.numBasePoints) {
            warn("wrong element count");
            return file;
        }
        if (pv.subdiv) {
            // Refine three channels at a time as points.
            std::vector<float> refined;
            size_t nref = 0;
            for (int c0 = 0; c0 < width; c0 += 3) {
                VtVec3fArray chunk(count);
                for (size_t e = 0; e < count; ++e)
                    for (int k = 0; k < 3; ++k)
                        chunk[e][k] = c0 + k < width ? at(e, c0 + k) : 0.f;
                VtVec3fArray r = pv.subdiv->RefinePoints(chunk);
                if (r.empty()) {
                    warn("subdivision failed");
                    return file;
                }
                nref = r.size();
                refined.resize(nref * width);
                for (size_t e = 0; e < nref; ++e)
                    for (int k = 0; k < 3 && c0 + k < width; ++k)
                        refined[e * width + c0 + k] = r[e][k];
            }
            vals.swap(refined);
        }
        for (size_t v = 0; v < nv; ++v) {
            const size_t e = size_t(pv.source[v]);
            if (e * width + width > vals.size())
                continue;
            for (int k = 0; k < width; ++k)
                out[v * width + k] = vals[e * width + k];
        }
    } else if (interp == HdInterpolationUniform) {
        if (pv.subdiv || pv.primParams.size() != pv.tris.size()) {
            warn("uniform primvars on subdivided meshes aren't supported");
            return file;
        }
        std::vector<float> cv(pv.tris.size() * 3 * width);
        for (size_t t = 0; t < pv.tris.size(); ++t) {
            const size_t f =
                size_t(HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(pv.primParams[t]));
            for (int c = 0; c < 3; ++c)
                for (int k = 0; k < width; ++k)
                    cv[(t * 3 + c) * width + k] = f < count ? at(f, k) : 0.f;
        }
        fromCorners(cv);
    } else {  // face-varying
        if (pv.subdiv || pv.primParams.size() != pv.tris.size()) {
            warn("face-varying primvars on subdivided meshes aren't supported");
            return file;
        }
        VtVec4fArray v4(count);
        for (size_t e = 0; e < count; ++e)
            for (int k = 0; k < 4; ++k)
                v4[e][k] = k < width ? at(e, k) : 0.f;
        HdMeshTopology topo = pv.topology;
        HdMeshUtil util(&topo, id);
        VtVec4fArray tri = _Triangulated(util, v4, HdTypeFloatVec4);
        if (tri.size() != pv.tris.size() * 3) {
            warn("face-varying data doesn't match the triangles");
            return file;
        }
        std::vector<float> cv(tri.size() * width);
        for (size_t c = 0; c < tri.size(); ++c)
            for (int k = 0; k < width; ++k)
                cv[c * width + k] = tri[c][k];
        fromCorners(cv);
    }
    file = std::make_shared<const std::vector<float>>(std::move(out));
    return file;
}

std::string HdPunkRayMesh::_Shapes(std::string const &extra) const
{
    if (!_ply.P)
        return "";
    // Deformation blur: the poses at the geo sample times (pbrt patches 5/6:
    // the first pose, then the rest as motionfilenames or punkraymotionP/N).
    const std::vector<float> times =
        _MotionTimes(HdPunkRaySettingsTokens->geoSamples, _ownGeoSamples);
    const bool blur = times.size() > 1;
    if (blur && _motion)
        _UpdateMotion(times);
    const bool deforming = blur && _motion && _motionPoses.size() >= 2;
    std::ostringstream shape;
    // SCENEAPI steps 14 and 16: the chunked API path sends the data as buffers.
    if (_Buffers()) {
        if (!deforming) {
            shape << _PlyBufferShape(_ply);
        } else {
            using B = punkray::SessionBuffer;
            shape << _PlyBufferShape(_motionPoses[0]);
            // The other poses one after another (normals only if all have them).
            auto rest = std::make_shared<std::vector<GfVec3f>>();
            auto restN = std::make_shared<std::vector<GfVec3f>>();
            bool allN = true;
            for (size_t k = 1; k < _motionPoses.size(); ++k) {
                const HdPunkRayPlyData &p = _motionPoses[k];
                rest->insert(rest->end(), p.P->begin(), p.P->end());
                allN = allN && p.N;
                if (allN)
                    restN->insert(restN->end(), p.N->begin(), p.N->end());
            }
            shape << _Buffer("punkraymotionP", "motionP", B::Point3, rest->size(),
                             std::shared_ptr<const void>(rest, rest->data()));
            if (allN && _motionPoses[0].N)
                shape << _Buffer("punkraymotionN", "motionN", B::Normal3, restN->size(),
                                 std::shared_ptr<const void>(restN, restN->data()));
        }
    } else {
        const std::string file = deforming ? _MotionPlys().empty() ? "" : _MotionPlys()[0]
                                           : _PlyFile();
        if (file.empty())
            return "";
        shape << "Shape \"plymesh\" \"string filename\" " << HdPunkRay_Quote(file);
        if (deforming) {
            shape << " \"string motionfilenames\" [";
            for (size_t k = 1; k < _motionPlys.size(); ++k)
                shape << " " << HdPunkRay_Quote(_motionPlys[k]);
            shape << " ]";
        }
    }
    if (deforming) {
        shape << " \"float motiontimes\" [";
        char buf[32];
        for (float t : _motionTimes) {
            snprintf(buf, sizeof(buf), " %.9g", t);
            shape << buf;
        }
        shape << " ]";
    }
    shape << extra << "\n";
    return shape.str();
}

PXR_NAMESPACE_CLOSE_SCOPE
