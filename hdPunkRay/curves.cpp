// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// BasisCurves -> pbrt "curve" shapes (one per curve). bspline and cubic
// bezier map directly; catmullRom and linear curves are converted to bezier
// segments. pbrt has one start and one end width per curve, so per-vertex
// widths become a taper from the first to the last width.
// GPUPLAN L14 A: with pbrt:curveTessellate (or a displaced material) the
// curves are swept into one triangle mesh instead: round tubes (pbrt:curveSides
// around, pbrt:curveSteps per segment, rotation-minimizing frames, the widths
// through the curve basis, capped ends) or, for curves with normals, flat
// strips; u around, v along each curve. Then they displace, dice and read
// per-vertex primvars like meshes.
#include "hdPunkRay.h"

#include "pxr/imaging/hd/basisCurvesTopology.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"

#include <cmath>
#include <cstdio>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens, ((pbrtCurveTessellate, "pbrt:curveTessellate"))
                         ((pbrtCurveTessellateSop, "pbrt_curveTessellate"))
                         ((pbrtCurveSides, "pbrt:curveSides"))
                         ((pbrtCurveSidesSop, "pbrt_curveSides"))
                         ((pbrtCurveSteps, "pbrt:curveSteps"))
                         ((pbrtCurveStepsSop, "pbrt_curveSteps")));

HdPunkRayCurves::HdPunkRayCurves(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdBasisCurves(id), HdPunkRayGeom(delegate)
{
}

HdPunkRayCurves::~HdPunkRayCurves() = default;

void HdPunkRayCurves::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

HdDirtyBits HdPunkRayCurves::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr |
           HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility |
           HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyNormals |
           HdChangeTracker::DirtyWidths | HdChangeTracker::DirtyInstancer |
           HdChangeTracker::DirtyCategories | HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyDisplayStyle;
}

void HdPunkRayCurves::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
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
    if (HdChangeTracker::IsTopologyDirty(*dirtyBits, id) ||
        HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        (*dirtyBits & (HdChangeTracker::DirtyWidths | HdChangeTracker::DirtyNormals))) {
        _SyncDisplayColor(sceneDelegate);
        _BuildShapes(sceneDelegate);
        _SyncExtent(sceneDelegate);  // PERFPLAN P1.6 (dicing)
    }

    _UpdateInstancer(sceneDelegate, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(sceneDelegate->GetRenderIndex(), GetInstancerId());
    _SyncInstancing(sceneDelegate);

    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

namespace {

// One curve's control points in pbrt's terms.
struct _PbrtCurve {
    std::vector<GfVec3f> cp;
    bool bspline = false;  // else cubic bezier
};

// Bezier control points of a uniform Catmull-Rom segment p1 -> p2.
void _CatmullRomToBezier(const GfVec3f &p0, const GfVec3f &p1, const GfVec3f &p2,
                         const GfVec3f &p3, std::vector<GfVec3f> *out)
{
    if (out->empty())
        out->push_back(p1);
    out->push_back(p1 + (p2 - p0) / 6.f);
    out->push_back(p2 - (p3 - p1) / 6.f);
    out->push_back(p2);
}

_PbrtCurve _Convert(std::vector<GfVec3f> p, TfToken const &type, TfToken const &basis,
                    TfToken const &wrap)
{
    _PbrtCurve c;
    const size_t n = p.size();
    if (n < 2)
        return c;
    const bool periodic = wrap == HdTokens->periodic;
    const bool pinned = wrap == HdTokens->pinned;
    if (type == HdTokens->linear || n < 4) {
        // Straight segments as cubic beziers (a, a + d/3, a + 2d/3, b).
        if (periodic)
            p.push_back(p[0]);
        c.cp.push_back(p[0]);
        for (size_t i = 0; i + 1 < p.size(); ++i) {
            const GfVec3f d = p[i + 1] - p[i];
            c.cp.push_back(p[i] + d / 3.f);
            c.cp.push_back(p[i] + d * (2.f / 3.f));
            c.cp.push_back(p[i + 1]);
        }
        return c;
    }
    if (basis == HdTokens->bspline) {
        c.bspline = true;
        if (periodic) {
            p.push_back(p[0]);
            p.push_back(p[1]);
            p.push_back(p[2]);
        } else if (pinned) {
            // Phantom points so the curve starts and ends at the end points.
            p.insert(p.begin(), 2.f * p[0] - p[1]);
            p.push_back(2.f * p[p.size() - 1] - p[p.size() - 2]);
        }
        c.cp = std::move(p);
        return c;
    }
    if (basis == HdTokens->catmullRom || basis == HdTokens->centripetalCatmullRom) {
        if (periodic) {
            for (size_t i = 0; i < n; ++i)
                _CatmullRomToBezier(p[(i + n - 1) % n], p[i], p[(i + 1) % n],
                                    p[(i + 2) % n], &c.cp);
        } else {
            if (pinned) {
                p.insert(p.begin(), 2.f * p[0] - p[1]);
                p.push_back(2.f * p[p.size() - 1] - p[p.size() - 2]);
            }
            for (size_t i = 1; i + 2 < p.size(); ++i)
                _CatmullRomToBezier(p[i - 1], p[i], p[i + 1], p[i + 2], &c.cp);
        }
        return c;
    }
    // Cubic bezier (and hermite, which isn't supported: treated as bezier).
    if (periodic)
        p.push_back(p[0]);
    const size_t segs = (p.size() - 1) / 3;
    p.resize(segs * 3 + 1);
    c.cp = std::move(p);
    return c;
}

// A curve's value and derivative at segment `seg`, parameter t in [0, 1]:
// cubic Bezier (control points 3 seg .. 3 seg + 3) or uniform cubic B-spline
// (seg .. seg + 3), as pbrt evaluates them.
template <typename T>
T _Eval(const std::vector<T> &cp, bool bspline, int seg, float t, T *d = nullptr)
{
    const float s = 1 - t;
    if (bspline) {
        const T &p0 = cp[seg], &p1 = cp[seg + 1], &p2 = cp[seg + 2], &p3 = cp[seg + 3];
        if (d)
            *d = (p0 * (-3 * s * s) + p1 * (9 * t * t - 12 * t) +
                  p2 * (-9 * t * t + 6 * t + 3) + p3 * (3 * t * t)) / 6.f;
        return (p0 * (s * s * s) + p1 * (3 * t * t * t - 6 * t * t + 4) +
                p2 * (-3 * t * t * t + 3 * t * t + 3 * t + 1) + p3 * (t * t * t)) / 6.f;
    }
    const T &p0 = cp[3 * seg], &p1 = cp[3 * seg + 1], &p2 = cp[3 * seg + 2],
            &p3 = cp[3 * seg + 3];
    if (d)
        *d = ((p1 - p0) * (s * s) + (p2 - p1) * (2 * s * t) + (p3 - p2) * (t * t)) * 3.f;
    return p0 * (s * s * s) + p1 * (3 * s * s * t) + p2 * (3 * s * t * t) + p3 * (t * t * t);
}

// Any unit vector perpendicular to unit t.
GfVec3f _Perpendicular(const GfVec3f &t)
{
    const GfVec3f a = std::fabs(t[0]) < 0.9f ? GfVec3f(1, 0, 0) : GfVec3f(0, 1, 0);
    return GfGetNormalized(a - t * GfDot(a, t));
}

std::string _Floats(const char *type, const char *name, const float *v, size_t n)
{
    std::string s = std::string(" \"") + type + " " + name + "\" [";
    char buf[32];
    for (size_t i = 0; i < n; ++i) {
        snprintf(buf, sizeof(buf), " %.7g", v[i]);
        s += buf;
    }
    return s + " ]";
}

}  // namespace

void HdPunkRayCurves::_BuildShapes(HdSceneDelegate *sd)
{
    SdfPath const &id = GetId();
    const HdBasisCurvesTopology topo = GetBasisCurvesTopology(sd);
    VtVec3fArray points;
    VtValue pv = sd->Get(id, HdTokens->points);
    if (pv.IsHolding<VtVec3fArray>())
        points = pv.UncheckedGet<VtVec3fArray>();
    const VtIntArray &counts = topo.GetCurveVertexCounts();
    const VtIntArray &indices = topo.GetCurveIndices();

    // Widths: constant, per curve (uniform) or per vertex.
    HdPunkRayPrimvar wPv = HdPunkRay_FindPrimvar(sd, id, {HdTokens->widths});
    VtFloatArray widths;
    if (wPv.valid && wPv.value.IsHolding<VtFloatArray>())
        widths = wPv.value.UncheckedGet<VtFloatArray>();
    else if (wPv.valid && wPv.value.IsHolding<float>())
        widths = VtFloatArray(1, wPv.value.UncheckedGet<float>());
    // Normals make ribbons (oriented flat curves); without them, round tubes.
    HdPunkRayPrimvar nPv = HdPunkRay_FindPrimvar(sd, id, {HdTokens->normals});
    VtVec3fArray normals;
    if (nPv.valid && nPv.value.IsHolding<VtVec3fArray>())
        normals = nPv.value.UncheckedGet<VtVec3fArray>();

    std::vector<std::string> shapes;
    std::vector<_CurveShape> curveShapes;
    size_t vtx = 0;  // first vertex of the current curve
    for (size_t ci = 0; ci < counts.size(); ++ci) {
        const int count = counts[ci];
        if (count <= 0)
            continue;
        std::vector<GfVec3f> p(count);
        std::vector<int> pis(count);
        bool ok = true;
        for (int k = 0; k < count; ++k) {
            size_t vi = vtx + k;
            int pi = indices.empty() ? int(vi) : (vi < indices.size() ? indices[vi] : -1);
            if (pi < 0 || size_t(pi) >= points.size()) {
                ok = false;
                break;
            }
            p[k] = points[pi];
            pis[k] = pi;
        }
        auto vertexValue = [&](auto const &arr, size_t k, auto fallback) {
            if (arr.empty())
                return fallback;
            if (arr.size() == 1)
                return arr[0];
            if (arr.size() == counts.size())  // uniform
                return arr[ci];
            size_t vi = vtx + k;
            int pi = indices.empty() ? int(vi) : (vi < indices.size() ? indices[vi] : -1);
            return pi >= 0 && size_t(pi) < arr.size() ? arr[pi] : fallback;
        };
        const float w0 = vertexValue(widths, 0, 1.f);
        const float w1 = vertexValue(widths, size_t(count - 1), 1.f);
        // Widths through the same basis as the points (for tubes).
        std::vector<GfVec3f> wv(count);
        for (int k = 0; k < count; ++k)
            wv[k] = GfVec3f(vertexValue(widths, size_t(k), 1.f), 0, 0);
        vtx += count;
        if (!ok)
            continue;
        _PbrtCurve c = _Convert(std::move(p), topo.GetCurveType(), topo.GetCurveBasis(),
                                topo.GetCurveWrap());
        if (c.cp.size() < 4)
            continue;
        _PbrtCurve cw = _Convert(std::move(wv), topo.GetCurveType(), topo.GetCurveBasis(),
                                 topo.GetCurveWrap());
        std::string s = "Shape \"curve\" \"string basis\" ";
        s += c.bspline ? "\"bspline\"" : "\"bezier\"";
        s += _Floats("point3", "P", c.cp.front().data(), c.cp.size() * 3);
        char wbuf[96];
        snprintf(wbuf, sizeof(wbuf), " \"float width0\" %.7g \"float width1\" %.7g",
                 std::max(w0, 0.f), std::max(w1, 0.f));
        s += wbuf;
        std::vector<GfVec3f> ribbonNormals;
        if (!normals.empty()) {
            // Ribbon: one normal per segment boundary, picked from the curve's
            // vertices at the matching fraction of its length.
            const size_t segs =
                c.bspline ? c.cp.size() - 3 : (c.cp.size() - 1) / 3;
            std::vector<GfVec3f> nb(segs + 1);
            for (size_t j = 0; j <= segs; ++j) {
                size_t k = segs ? size_t(std::lround(double(j) * (count - 1) / segs)) : 0;
                nb[j] = vertexValue(normals, k, GfVec3f(0, 0, 1));
            }
            s += " \"string type\" \"ribbon\"";
            s += _Floats("normal", "N", nb.front().data(), nb.size() * 3);
            ribbonNormals = std::move(nb);
        } else {
            s += " \"string type\" \"cylinder\"";
        }
        shapes.push_back(std::move(s));
        _CurveShape cs;
        cs.curve = ci;
        cs.points = std::move(pis);
        cs.segments = int(c.bspline ? c.cp.size() - 3 : (c.cp.size() - 1) / 3);
        cs.cp = std::move(c.cp);
        cs.bspline = c.bspline;
        cs.widths.resize(cs.cp.size(), std::max(w0, 0.f));
        if (cw.cp.size() == cs.cp.size())
            for (size_t k = 0; k < cs.cp.size(); ++k)
                cs.widths[k] = std::max(cw.cp[k][0], 0.f);
        cs.normals = std::move(ribbonNormals);
        curveShapes.push_back(std::move(cs));
    }
    // GPUPLAN L14 A: tube settings (constant primvars).
    auto scalar = [&](TfToken const &a, TfToken const &b, float fallback) {
        HdPunkRayPrimvar v = HdPunkRay_FindPrimvar(sd, id, {a, b});
        if (!v.valid)
            return fallback;
        if (v.value.IsHolding<bool>())
            return v.value.UncheckedGet<bool>() ? 1.f : 0.f;
        if (v.value.IsHolding<VtBoolArray>() && !v.value.UncheckedGet<VtBoolArray>().empty())
            return v.value.UncheckedGet<VtBoolArray>()[0] ? 1.f : 0.f;
        std::vector<float> f;
        return HdPunkRay_FlattenPrimvar(v.value, 1, &f) && !f.empty() ? f[0] : fallback;
    };
    const bool tessellate =
        scalar(_tokens->pbrtCurveTessellate, _tokens->pbrtCurveTessellateSop, 0.f) > 0.5f;
    const int sides = int(std::lround(
        scalar(_tokens->pbrtCurveSides, _tokens->pbrtCurveSidesSop, 8.f)));
    const int steps = int(std::lround(
        scalar(_tokens->pbrtCurveSteps, _tokens->pbrtCurveStepsSop, 8.f)));

    std::lock_guard<std::mutex> lock(_mutex);
    _tessellate = tessellate;
    _tubeSides = std::min(std::max(sides, 3), 64);
    _tubeSteps = std::min(std::max(steps, 1), 64);
    _tubePlyPath.clear();
    _tubeData = HdPunkRayPlyData();
    _tubeVertex.clear();
    _tubePvValues.clear();
    _ForgetPrimvarFiles();
    _shapes = std::move(shapes);
    _curveShapes = std::move(curveShapes);
    _numPoints = points.size();
    _numCurves = counts.size();
    _curveType = topo.GetCurveType();
    _curveBasis = topo.GetCurveBasis();
    _curveWrap = topo.GetCurveWrap();
}

std::string HdPunkRayCurves::_Shapes(std::string const &extra) const
{
    if (_tubes && _Buffers())
        return _TubeMesh().P ? _PlyBufferShape(_tubeData) + extra + "\n" : std::string();
    if (_tubes) {
        const std::string ply = _TubePly();
        return ply.empty() ? std::string()
                           : "Shape \"plymesh\" \"string filename\" " + HdPunkRay_Quote(ply) +
                                 extra + "\n";
    }
    std::string out;
    for (size_t i = 0; i < _shapes.size(); ++i)
        out += _shapes[i] + extra + _ShapePv(i) + "\n";
    return out;
}

void HdPunkRayCurves::_PrepareWrite(bool displaced) const
{
    _tubes = _tessellate || displaced;
}

// GPUPLAN L14 A: every curve swept into one mesh (see the top of the file).
std::string HdPunkRayCurves::_TubePly() const
{
    if (!_tubePlyPath.empty() || !_TubeMesh().P)
        return _tubePlyPath;
    const std::string path = _delegate->NewTempPath("tubes", ".ply");
    if (!HdPunkRay_WritePlyData(path, GetId().GetString(), _tubeData)) {
        PUNKRAY_WARN("hdPunkRay: cannot write %s", path.c_str());
        return _tubePlyPath;
    }
    _tubePlyPath = path;
    return _tubePlyPath;
}

const HdPunkRayPlyData &HdPunkRayCurves::_TubeMesh() const
{
    if (_tubeData.P || _curveShapes.empty())
        return _tubeData;
    std::vector<GfVec3f> P, N;
    std::vector<GfVec2f> UV;
    std::vector<int32_t> idx;
    std::vector<std::pair<int, float>> vtx;
    const int sides = _tubeSides, steps = _tubeSteps;
    for (size_t ci = 0; ci < _curveShapes.size(); ++ci) {
        const _CurveShape &cs = _curveShapes[ci];
        const int segs = cs.segments;
        if (segs <= 0)
            continue;
        const bool strip = !cs.normals.empty();
        const int rings = segs * steps + 1;
        // Ring centres, tangents, radii and their slopes along the curve.
        std::vector<GfVec3f> x(rings), t(rings);
        std::vector<float> r(rings), dr(rings), param(rings);
        for (int i = 0; i < rings; ++i) {
            const int seg = std::min(i / steps, segs - 1);
            const float u = float(i - seg * steps) / float(steps);
            GfVec3f d;
            float dw;
            x[i] = _Eval(cs.cp, cs.bspline, seg, u, &d);
            r[i] = 0.5f * _Eval(cs.widths, cs.bspline, seg, u, &dw);
            const float len = float(d.GetLength());
            t[i] = len > 0 ? d / len : (i ? t[i - 1] : GfVec3f(0, 0, 1));
            dr[i] = len > 0 ? 0.5f * dw / len : 0.f;
            param[i] = float(seg) + u;
        }
        // Rotation-minimizing frames (double reflection, Wang et al. 2008).
        std::vector<GfVec3f> nrm(rings);
        nrm[0] = _Perpendicular(t[0]);
        for (int i = 0; i + 1 < rings; ++i) {
            const GfVec3f v1 = x[i + 1] - x[i];
            const float c1 = GfDot(v1, v1);
            GfVec3f rl = nrm[i], tl = t[i];
            if (c1 > 1e-20f) {
                rl -= v1 * (2.f / c1 * GfDot(v1, nrm[i]));
                tl -= v1 * (2.f / c1 * GfDot(v1, t[i]));
            }
            const GfVec3f v2 = t[i + 1] - tl;
            const float c2 = GfDot(v2, v2);
            GfVec3f n = c2 > 1e-20f ? rl - v2 * (2.f / c2 * GfDot(v2, rl)) : rl;
            n -= t[i + 1] * GfDot(n, t[i + 1]);
            nrm[i + 1] = n.GetLength() > 1e-12 ? GfGetNormalized(n) : _Perpendicular(t[i + 1]);
        }
        const int first = int(P.size());
        const int perRing = strip ? 2 : sides + 1;  // the seam is doubled for uvs
        for (int i = 0; i < rings; ++i) {
            const float v = float(i) / float(rings - 1);
            if (strip) {
                // Ribbon: across the curve, facing the authored normal.
                const int seg = std::min(i / steps, segs - 1);
                const float f = float(i - seg * steps) / float(steps);
                GfVec3f n = cs.normals[std::min<size_t>(seg, cs.normals.size() - 1)] * (1 - f) +
                            cs.normals[std::min<size_t>(seg + 1, cs.normals.size() - 1)] * f;
                n -= t[i] * GfDot(n, t[i]);
                n = n.GetLength() > 1e-12 ? GfGetNormalized(n) : nrm[i];
                const GfVec3f b = GfCross(t[i], n);
                for (int k = 0; k < 2; ++k) {
                    P.push_back(x[i] + b * (k ? r[i] : -r[i]));
                    N.push_back(n);
                    UV.push_back(GfVec2f(float(k), v));
                    vtx.push_back({int(ci), param[i]});
                }
                continue;
            }
            const GfVec3f b = GfCross(t[i], nrm[i]);
            for (int k = 0; k <= sides; ++k) {
                const float a = 2.f * float(M_PI) * float(k) / float(sides);
                const GfVec3f radial = nrm[i] * std::cos(a) + b * std::sin(a);
                P.push_back(x[i] + radial * r[i]);
                // Tapered tubes lean their normals back along the curve.
                N.push_back(GfGetNormalized(radial - t[i] * dr[i]));
                UV.push_back(GfVec2f(float(k) / float(sides), v));
                vtx.push_back({int(ci), param[i]});
            }
        }
        for (int i = 0; i + 1 < rings; ++i)
            for (int k = 0; k + 1 < perRing; ++k) {
                const int a = first + i * perRing + k, b = a + 1, c = a + perRing,
                          d = c + 1;
                idx.insert(idx.end(), {a, b, d, a, d, c});
            }
        // Caps on the ends of tubes (periodic curves come back to the start).
        const bool closed = (x.front() - x.back()).GetLength() < 1e-6f * (1 + r.front());
        if (!strip && !closed)
            for (int end = 0; end < 2; ++end) {
                const int i = end ? rings - 1 : 0;
                if (r[i] <= 0)
                    continue;
                const GfVec3f n = end ? t[i] : -t[i];
                const int c = int(P.size());
                P.push_back(x[i]);
                N.push_back(n);
                UV.push_back(GfVec2f(0.5f, end ? 1.f : 0.f));
                vtx.push_back({int(ci), param[i]});
                for (int k = 0; k <= sides; ++k) {
                    P.push_back(P[first + i * perRing + k]);
                    N.push_back(n);
                    UV.push_back(GfVec2f(float(k) / float(sides), end ? 1.f : 0.f));
                    vtx.push_back({int(ci), param[i]});
                }
                for (int k = 0; k < sides; ++k) {
                    // Facing out of the end: the ring runs counterclockwise
                    // around t, so the start cap reverses it.
                    if (end)
                        idx.insert(idx.end(), {c, c + 1 + k, c + 2 + k});
                    else
                        idx.insert(idx.end(), {c, c + 2 + k, c + 1 + k});
                }
            }
    }
    if (idx.empty())
        return _tubeData;
    _tubeVertex = std::move(vtx);
    _tubeData.P = std::make_shared<const std::vector<GfVec3f>>(std::move(P));
    _tubeData.N = std::make_shared<const std::vector<GfVec3f>>(std::move(N));
    _tubeData.uv = std::make_shared<const std::vector<GfVec2f>>(std::move(UV));
    _tubeData.indices = std::make_shared<const std::vector<int32_t>>(std::move(idx));
    return _tubeData;
}

// Per tube vertex values of primvar `name`: vertex (and varying with one
// value per point) through the curve basis at the vertex's parameter; varying
// per segment boundary linearly; uniform per curve; constant.
HdPunkRayGeom::FloatsPtr HdPunkRayCurves::_PrimvarValues(std::string const &name, int width) const
{
    if (!_tubes || !_TubeMesh().P)
        return {};
    const std::string key = name + "#" + std::to_string(width);
    if (auto it = _tubePvValues.find(key); it != _tubePvValues.end())
        return it->second;
    FloatsPtr &file = _tubePvValues[key];
    HdInterpolation interp = HdInterpolationConstant;
    std::vector<float> vals;
    if (!_sd || !HdPunkRay_FetchPrimvar(_sd, GetId(), name, width, &interp, &vals) ||
        vals.size() < size_t(width))
        return file;
    const size_t count = vals.size() / width;
    // Per pbrt curve: control values (three channels at a time) or a constant.
    std::vector<std::vector<std::vector<GfVec3f>>> cps(_curveShapes.size());
    std::vector<int> bspline(_curveShapes.size(), 0);
    const bool perPoint = (interp == HdInterpolationVertex || interp == HdInterpolationVarying) &&
                          count == _numPoints;
    if (perPoint)
        for (size_t ci = 0; ci < _curveShapes.size(); ++ci) {
            const _CurveShape &cs = _curveShapes[ci];
            for (int c0 = 0; c0 < width; c0 += 3) {
                std::vector<GfVec3f> p(cs.points.size());
                for (size_t k = 0; k < cs.points.size(); ++k)
                    for (int j = 0; j < 3; ++j)
                        p[k][j] = c0 + j < width ? vals[size_t(cs.points[k]) * width + c0 + j]
                                                 : 0.f;
                _PbrtCurve c = _Convert(std::move(p), _curveType, _curveBasis, _curveWrap);
                bspline[ci] = c.bspline;
                cps[ci].push_back(std::move(c.cp));
            }
        }
    // Varying with USD's per-curve counts (see _ShapePrimvars): where each
    // curve's values start.
    std::vector<size_t> varyingStart;
    if (interp == HdInterpolationVarying && !perPoint) {
        const bool periodic = _curveWrap == HdTokens->periodic;
        const bool linear = _curveType == HdTokens->linear;
        const bool bezier = _curveBasis == HdTokens->bezier;
        std::vector<size_t> perCurve(_numCurves, 0);
        for (const _CurveShape &cs : _curveShapes) {
            const size_t n = cs.points.size();
            perCurve[cs.curve] = linear ? n
                                 : periodic ? (bezier ? n / 3 : n)
                                 : bezier ? (n >= 4 ? (n - 4) / 3 + 2 : n)
                                          : (n >= 2 ? n - 2 : n);
        }
        varyingStart.resize(_numCurves + 1, 0);
        for (size_t c = 0; c < _numCurves; ++c)
            varyingStart[c + 1] = varyingStart[c] + perCurve[c];
        if (varyingStart.back() != count)
            varyingStart.clear();  // not USD's layout: the first value (below)
    }
    std::vector<float> out(_tubeVertex.size() * width, 0.f);
    for (size_t v = 0; v < _tubeVertex.size(); ++v) {
        const int ci = _tubeVertex[v].first;
        const _CurveShape &cs = _curveShapes[ci];
        const float pr = _tubeVertex[v].second;
        const int seg = std::min(int(pr), std::max(cs.segments - 1, 0));
        const float t = pr - float(seg);
        float *o = &out[v * width];
        if (perPoint && !cps[ci].empty()) {
            for (int c0 = 0, g = 0; c0 < width; c0 += 3, ++g) {
                const std::vector<GfVec3f> &cp = cps[ci][g];
                const int nseg = bspline[ci] ? int(cp.size()) - 3 : (int(cp.size()) - 1) / 3;
                if (nseg <= 0)
                    continue;
                const GfVec3f e = _Eval(cp, bool(bspline[ci]), std::min(seg, nseg - 1), t);
                for (int j = 0; j < 3 && c0 + j < width; ++j)
                    o[c0 + j] = e[j];
            }
        } else if (!varyingStart.empty()) {
            // Linear along the curve over its values (periodic: back to the first).
            const size_t a = varyingStart[cs.curve], n = varyingStart[cs.curve + 1] - a;
            if (n == 0)
                continue;
            const bool periodic = _curveWrap == HdTokens->periodic;
            const float x = cs.segments > 0 ? pr / float(cs.segments) * float(periodic ? n : n - 1)
                                            : 0.f;
            const size_t i0 = std::min(size_t(x), n - 1);
            const size_t i1 = periodic ? (i0 + 1) % n : std::min(i0 + 1, n - 1);
            const float f = std::min(std::max(x - float(i0), 0.f), 1.f);
            for (int k = 0; k < width; ++k)
                o[k] = vals[(a + i0) * width + k] * (1 - f) + vals[(a + i1) * width + k] * f;
        } else {
            const size_t e = (interp == HdInterpolationUniform && count == _numCurves)
                                 ? cs.curve
                                 : 0;
            for (int k = 0; k < width; ++k)
                o[k] = vals[e * width + k];
        }
    }
    file = std::make_shared<const std::vector<float>>(std::move(out));
    return file;
}

// Per pbrt curve: each primvar's values at its Bezier segment boundaries
// (pbrt interpolates linearly within a segment). Vertex primvars go through
// the same basis conversion as the points (it is linear) and are evaluated
// at the boundaries; varying ones with one value per boundary are used as
// they are (else resampled by index); uniform and constant ones repeat.
std::vector<std::string> HdPunkRayCurves::_ShapePrimvars(PrimvarList const &pvs,
                                                      std::set<std::string> *found) const
{
    struct Src {
        std::pair<std::string, int> pv;
        HdInterpolation interp;
        std::vector<float> v;
    };
    std::vector<Src> srcs;
    for (const auto &pv : pvs) {
        Src s{pv, HdInterpolationConstant, {}};
        if (!HdPunkRay_FetchPrimvar(_sd, GetId(), pv.first, pv.second, &s.interp, &s.v) ||
            s.v.size() < size_t(pv.second))
            continue;
        found->insert(pv.first);
        srcs.push_back(std::move(s));
    }
    if (srcs.empty())
        return {};
    PrimvarList names;
    for (const Src &s : srcs)
        names.push_back(s.pv);
    // Linear resampling of m values to n (by index fraction).
    auto resample = [](const std::vector<float> &in, int w, size_t n) {
        const size_t m = in.size() / w;
        std::vector<float> out(n * w);
        for (size_t j = 0; j < n; ++j) {
            const double x = n > 1 ? double(j) * (m - 1) / (n - 1) : 0.0;
            const size_t a = std::min(size_t(x), m - 1), b = std::min(a + 1, m - 1);
            const float f = float(x - a);
            for (int k = 0; k < w; ++k)
                out[j * w + k] = in[a * w + k] * (1 - f) + in[b * w + k] * f;
        }
        return out;
    };
    // Varying values per curve, laid out curve after curve.
    std::vector<size_t> varyingStart;
    size_t varyingTotal = 0;
    {
        // Count per curve as USD defines it: linear = vertices; cubic
        // non-periodic: bezier (n - 4) / 3 + 2, others n - 2; periodic:
        // bezier n / 3, others n.
        const bool periodic = _curveWrap == HdTokens->periodic;
        const bool linear = _curveType == HdTokens->linear;
        const bool bezier = _curveBasis == HdTokens->bezier;
        std::vector<size_t> perCurve(_numCurves, 0);
        for (const _CurveShape &cs : _curveShapes) {
            const size_t n = cs.points.size();
            perCurve[cs.curve] = linear ? n
                                 : periodic ? (bezier ? n / 3 : n)
                                 : bezier ? (n >= 4 ? (n - 4) / 3 + 2 : n)
                                          : (n >= 2 ? n - 2 : n);
        }
        varyingStart.resize(_numCurves + 1, 0);
        for (size_t c = 0; c < _numCurves; ++c)
            varyingStart[c + 1] = varyingStart[c] + perCurve[c];
        varyingTotal = varyingStart[_numCurves];
    }
    std::vector<std::string> out;
    out.reserve(_curveShapes.size());
    for (const _CurveShape &cs : _curveShapes) {
        const size_t nb = size_t(cs.segments) + 1;
        std::vector<std::vector<float>> values;
        for (const Src &s : srcs) {
            const int w = s.pv.second;
            const size_t count = s.v.size() / w;
            std::vector<float> b;
            if ((s.interp == HdInterpolationVertex ||
                 (s.interp == HdInterpolationVarying && count != varyingTotal)) &&
                count == _numPoints) {
                // Through the basis conversion, three channels at a time.
                b.assign(nb * w, 0.f);
                for (int c0 = 0; c0 < w; c0 += 3) {
                    std::vector<GfVec3f> p(cs.points.size());
                    for (size_t k = 0; k < cs.points.size(); ++k)
                        for (int j = 0; j < 3; ++j)
                            p[k][j] = c0 + j < w ? s.v[size_t(cs.points[k]) * w + c0 + j] : 0.f;
                    _PbrtCurve c = _Convert(std::move(p), _curveType, _curveBasis, _curveWrap);
                    for (size_t seg = 0; seg < nb; ++seg) {
                        GfVec3f e;
                        if (c.bspline) {
                            const size_t i = std::min(seg, c.cp.size() - 3);
                            e = (c.cp[i] + 4.f * c.cp[i + 1] + c.cp[i + 2]) / 6.f;
                        } else {
                            e = c.cp[std::min(seg * 3, c.cp.size() - 1)];
                        }
                        for (int j = 0; j < 3 && c0 + j < w; ++j)
                            b[seg * w + c0 + j] = e[j];
                    }
                }
            } else if (s.interp == HdInterpolationVarying && count == varyingTotal) {
                const size_t a = varyingStart[cs.curve], e = varyingStart[cs.curve + 1];
                std::vector<float> in(s.v.begin() + a * w, s.v.begin() + e * w);
                if (_curveWrap == HdTokens->periodic && !in.empty())
                    in.insert(in.end(), in.begin(), in.begin() + w);  // closes the loop
                b = in.size() / w == nb ? in : (in.empty() ? std::vector<float>(nb * w, 0.f)
                                                           : resample(in, w, nb));
            } else {
                // Uniform (per curve) or constant.
                const size_t e = (s.interp == HdInterpolationUniform && count == _numCurves)
                                     ? cs.curve : 0;
                b.resize(nb * w);
                for (size_t j = 0; j < nb; ++j)
                    for (int k = 0; k < w; ++k)
                        b[j * w + k] = s.v[e * w + k];
            }
            values.push_back(std::move(b));
        }
        out.push_back(HdPunkRay_ShapePrimvarParams(names, values, int(nb)));
    }
    return out;
}

PXR_NAMESPACE_CLOSE_SCOPE
