// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
//
// Deferred Punk Post procedurals (PERFPLAN P12).
//
// HdGp expands a PunkGraph generative procedural into child meshes and curves
// before any renderer sees them. For Punk Ray, a scene index that runs before
// HdGp's (phase 1; HdGp's is 2) takes PunkGraph procedurals out of HdGp's
// hands instead:
//   - the procedural prim becomes type punkRayProcedural (nothing renders it);
//   - each graph output becomes a child <procedural>/<output> of type
//     punkRayProceduralOutput, bound to primvars:<output>Material (else the
//     procedural's own material), with an identity transform: the graph cooks
//     in world space, as HdGp's children are.
// HdPunkRayProcedural (that child) writes Shape "punkgraph": the graph as
// text, the output, and the bound inputs read exactly as Punk Post's HdGp
// plugin reads them (Punk Post's pgHydra). pbrt plans the output's chunks and
// cooks each where the first ray reaches it.
//
// primvars:pbrt:procedural on the procedural:
//   "deferred" (default)  chunks cooked by pbrt on demand
//   "eager"               cooked by pbrt, whole, at world build
//   "expanded"            left to HdGp (the reference; other renderers' path)
// PUNKRAY_PROCEDURALS=<mode> sets it for every procedural.
//
// Edits: a change to the procedural or to a prim bound to its inputs dirties
// its outputs, which then write their shape again.

#include "hdPunkRay.h"

#include "pxr/imaging/hd/filteringSceneIndex.h"
#include "pxr/imaging/hd/materialBindingSchema.h"
#include "pxr/imaging/hd/materialBindingsSchema.h"
#include "pxr/imaging/hd/overlayContainerDataSource.h"
#include "pxr/imaging/hd/primvarSchema.h"
#include "pxr/imaging/hd/primvarsSchema.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/sceneIndexPlugin.h"
#include "pxr/imaging/hd/sceneIndexPluginRegistry.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/xformSchema.h"
#include "pxr/base/tf/getenv.h"

#ifdef PUNKRAY_HAS_PUNKGRAPH
#include "pgCore.h"
#include "pgHydra.h"
#include "pgUsd.h"
#endif

#include <cstdio>
#include <map>
#include <mutex>
#include <set>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((generativeProcedural, "hydraGenerativeProcedural"))
    ((skippedProcedural, "skippedHydraGenerativeProcedural"))
    ((proceduralType, "hdGp:proceduralType"))
    ((punkGraph, "PunkGraph"))
    ((mode, "pbrt:procedural"))
    ((procedural, "punkRayProcedural"))
    ((output, "punkRayProceduralOutput"))
    ((source, "punkRayProceduralSource"))  // container: procedural, output
    ((proceduralPath, "procedural"))
    ((outputName, "output"))
);

TfToken const &HdPunkRayProcedural::PrimType() { return _tokens->output; }

#ifdef PUNKRAY_HAS_PUNKGRAPH

namespace pg = punkgraph;

namespace {

VtValue _Primvar(const HdContainerDataSourceHandle &ds, const TfToken &name)
{
    HdPrimvarSchema pv = HdPrimvarsSchema::GetFromParent(ds).GetPrimvar(name);
    if (HdSampledDataSourceHandle v = pv.GetPrimvarValue())
        return v->GetValue(0.f);
    return VtValue();
}

std::string _String(const VtValue &v)
{
    if (v.IsHolding<TfToken>()) return v.UncheckedGet<TfToken>().GetString();
    if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
    return {};
}

// The mode of a PunkGraph procedural prim ("" when the prim is none).
std::string _Mode(const HdSceneIndexPrim &prim)
{
    if ((prim.primType != _tokens->generativeProcedural &&
         prim.primType != _tokens->skippedProcedural) || !prim.dataSource)
        return {};
    if (_String(_Primvar(prim.dataSource, _tokens->proceduralType)) != _tokens->punkGraph.GetString())
        return {};
    std::string mode = TfGetenv("PUNKRAY_PROCEDURALS");
    if (mode.empty())
        mode = _String(_Primvar(prim.dataSource, _tokens->mode));
    if (mode != "eager" && mode != "expanded")
        mode = "deferred";
    return mode;
}

// Graphs by file and reload count, shared by the scene index and the prims.
std::shared_ptr<const pg::Graph> _LoadGraph(const std::string &file, int64_t reload)
{
    static std::mutex mutex;
    static std::map<std::pair<std::string, int64_t>, std::shared_ptr<const pg::Graph>> graphs;
    std::lock_guard<std::mutex> lock(mutex);
    auto key = std::make_pair(file, reload);
    auto it = graphs.find(key);
    if (it != graphs.end())
        return it->second;
    std::string err;
    std::shared_ptr<const pg::Graph> g = file.empty() ? nullptr : pg::LoadGraphUsd(file, &err);
    if (!g && !file.empty())
        TF_WARN("Punk Ray: can't load graph '%s': %s", file.c_str(), err.c_str());
    graphs[key] = g;
    return g;
}

} // namespace

// ---------------------------------------------------------------------------
TF_DECLARE_REF_PTRS(HdPunkRay_ProceduralSceneIndex);

class HdPunkRay_ProceduralSceneIndex final : public HdSingleInputFilteringSceneIndexBase {
public:
    static HdPunkRay_ProceduralSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr &input)
    {
        return TfCreateRefPtr(new HdPunkRay_ProceduralSceneIndex(input));
    }

    HdSceneIndexPrim GetPrim(const SdfPath &path) const override
    {
        HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
        const std::string mode = _Mode(prim);
        if (!mode.empty() && mode != "expanded")
            return {_tokens->procedural, prim.dataSource};
        if (prim.dataSource || path.IsAbsoluteRootPath() || !path.IsPrimPath())
            return prim;
        // An output of a procedural?
        const SdfPath parent = path.GetParentPath();
        HdSceneIndexPrim proc = _GetInputSceneIndex()->GetPrim(parent);
        const std::string pmode = _Mode(proc);
        if (pmode.empty() || pmode == "expanded")
            return prim;
        const std::string name = path.GetName();
        for (const std::string &o : _Entry(parent, proc).outputs)
            if (o == name)
                return {_tokens->output, _OutputSource(parent, proc, name)};
        return prim;
    }

    SdfPathVector GetChildPrimPaths(const SdfPath &path) const override
    {
        SdfPathVector children = _GetInputSceneIndex()->GetChildPrimPaths(path);
        HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
        const std::string mode = _Mode(prim);
        if (!mode.empty() && mode != "expanded")
            for (const std::string &o : _Entry(path, prim).outputs)
                children.push_back(path.AppendChild(TfToken(o)));
        return children;
    }

protected:
    explicit HdPunkRay_ProceduralSceneIndex(const HdSceneIndexBaseRefPtr &input)
        : HdSingleInputFilteringSceneIndexBase(input)
    {
    }

    void _PrimsAdded(const HdSceneIndexBase &, const HdSceneIndexObserver::AddedPrimEntries &entries) override
    {
        HdSceneIndexObserver::AddedPrimEntries added;
        HdSceneIndexObserver::DirtiedPrimEntries dirtied;
        HdSceneIndexObserver::RemovedPrimEntries removed;
        for (const auto &e : entries) {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(e.primPath);
            const std::string mode = _Mode(prim);
            if (!mode.empty())
                _Refresh(e.primPath, prim, &added, &removed);
            else
                added.push_back(e);
            _DirtyUsers(e.primPath, &dirtied);
        }
        if (!removed.empty()) _SendPrimsRemoved(removed);
        if (!added.empty()) _SendPrimsAdded(added);
        if (!dirtied.empty()) _SendPrimsDirtied(dirtied);
    }

    void _PrimsRemoved(const HdSceneIndexBase &, const HdSceneIndexObserver::RemovedPrimEntries &entries) override
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (const auto &e : entries)
                for (auto it = _entries.begin(); it != _entries.end();)
                    it = it->first.HasPrefix(e.primPath) ? _entries.erase(it) : std::next(it);
        }
        _SendPrimsRemoved(entries);
    }

    void _PrimsDirtied(const HdSceneIndexBase &, const HdSceneIndexObserver::DirtiedPrimEntries &entries) override
    {
        HdSceneIndexObserver::AddedPrimEntries added;
        HdSceneIndexObserver::DirtiedPrimEntries dirtied(entries.begin(), entries.end());
        HdSceneIndexObserver::RemovedPrimEntries removed;
        for (const auto &e : entries) {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(e.primPath);
            bool was;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                was = _entries.count(e.primPath) > 0;
            }
            if (was || !_Mode(prim).empty()) {
                // Its type, outputs or inputs may have changed.
                _Refresh(e.primPath, prim, &added, &removed);
                for (const std::string &o : _Outputs(e.primPath))
                    dirtied.emplace_back(e.primPath.AppendChild(TfToken(o)),
                                         HdDataSourceLocatorSet::UniversalSet());
            }
            _DirtyUsers(e.primPath, &dirtied);
        }
        if (!removed.empty()) _SendPrimsRemoved(removed);
        if (!added.empty()) _SendPrimsAdded(added);
        _SendPrimsDirtied(dirtied);
    }

private:
    struct _ProcEntry {
        std::string file;
        int64_t reload = 0;
        bool active = false;               // deferred or eager
        std::vector<std::string> outputs;  // children (active only)
        std::vector<SdfPath> inputs;       // prims bound to its inputs
    };

    // The procedural's outputs and inputs, from its graph (cached).
    _ProcEntry _Entry(const SdfPath &path, const HdSceneIndexPrim &prim) const
    {
        int64_t reload = 0;
        const std::string file = pg::hydra::GraphFile(_GetInputSceneIndex(), path, &reload);
        const std::string mode = _Mode(prim);
        const bool active = !mode.empty() && mode != "expanded";
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _entries.find(path);
            if (it != _entries.end() && it->second.file == file && it->second.reload == reload &&
                it->second.active == active)
                return it->second;
        }
        _ProcEntry e;
        e.file = file;
        e.reload = reload;
        e.active = active;
        if (active) {
            if (std::shared_ptr<const pg::Graph> g = _LoadGraph(file, reload)) {
                for (const pg::GraphOutputDef &o : g->Outputs())
                    e.outputs.push_back(o.name);
                e.inputs = pg::hydra::InputPrims(_GetInputSceneIndex(), path, *g);
            }
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _entries[path] = e;
        return e;
    }

    std::vector<std::string> _Outputs(const SdfPath &path) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _entries.find(path);
        return it == _entries.end() ? std::vector<std::string>() : it->second.outputs;
    }

    // Re-reads a procedural: added entries for it (its type may have changed)
    // and its outputs, removed ones for outputs it no longer has.
    void _Refresh(const SdfPath &path, const HdSceneIndexPrim &prim,
                  HdSceneIndexObserver::AddedPrimEntries *added,
                  HdSceneIndexObserver::RemovedPrimEntries *removed)
    {
        const std::vector<std::string> before = _Outputs(path);
        _ProcEntry e = _Entry(path, prim);
        const std::string mode = _Mode(prim);
        added->emplace_back(path, mode.empty() || mode == "expanded" ? prim.primType : _tokens->procedural);
        std::set<std::string> now(e.outputs.begin(), e.outputs.end());
        for (const std::string &o : before)
            if (!now.count(o))
                removed->emplace_back(path.AppendChild(TfToken(o)));
        for (const std::string &o : e.outputs)
            added->emplace_back(path.AppendChild(TfToken(o)), _tokens->output);
    }

    // Outputs of procedurals with an input bound to `path`.
    void _DirtyUsers(const SdfPath &path, HdSceneIndexObserver::DirtiedPrimEntries *dirtied) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (const auto &kv : _entries)
            for (const SdfPath &in : kv.second.inputs)
                if (in == path)
                    for (const std::string &o : kv.second.outputs)
                        dirtied->emplace_back(kv.first.AppendChild(TfToken(o)),
                                              HdDataSourceLocatorSet::UniversalSet());
    }

    HdContainerDataSourceHandle _OutputSource(const SdfPath &proc, const HdSceneIndexPrim &prim,
                                             const std::string &output) const
    {
        std::vector<TfToken> names;
        std::vector<HdDataSourceBaseHandle> values;
        names.push_back(HdXformSchemaTokens->xform);
        values.push_back(HdXformSchema::Builder()
            .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(GfMatrix4d(1.0)))
            .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
            .Build());
        const SdfPath material = pg::hydra::OutputMaterial(_GetInputSceneIndex(), proc, output);
        if (!material.IsEmpty()) {
            HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
            names.push_back(HdMaterialBindingsSchemaTokens->materialBindings);
            values.push_back(HdMaterialBindingsSchema::BuildRetained(
                1, &HdMaterialBindingsSchemaTokens->allPurpose, &binding));
        }
        names.push_back(_tokens->source);
        values.push_back(HdRetainedContainerDataSource::New(
            _tokens->proceduralPath, HdRetainedTypedSampledDataSource<SdfPath>::New(proc),
            _tokens->outputName, HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(output))));
        return HdOverlayContainerDataSource::New(
            HdRetainedContainerDataSource::New(names.size(), names.data(), values.data()),
            prim.dataSource);
    }

    mutable std::mutex _mutex;
    mutable std::map<SdfPath, _ProcEntry> _entries;
};

class HdPunkRay_ProceduralSceneIndexPlugin : public HdSceneIndexPlugin {
public:
    HdPunkRay_ProceduralSceneIndexPlugin() = default;

protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(const HdSceneIndexBaseRefPtr &inputScene,
                                             const HdContainerDataSourceHandle &) override
    {
        return HdPunkRay_ProceduralSceneIndex::New(inputScene);
    }
};

TF_REGISTRY_FUNCTION(TfType)
{
    HdSceneIndexPluginRegistry::Define<HdPunkRay_ProceduralSceneIndexPlugin>();
}

TF_REGISTRY_FUNCTION(HdSceneIndexPlugin)
{
    // Before HdGp's resolving scene index (phase 2).
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        "pbrt", TfToken("HdPunkRay_ProceduralSceneIndexPlugin"), nullptr, 1,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);
}

// ---------------------------------------------------------------------------
struct HdPunkRayProcedural::_Data {
    std::string graphText, output, mode, label;
    bool devMode = false;
    double time = 0;
    std::map<std::string, pg::Value> inputs;
};

bool HdPunkRayProcedural::Available() { return true; }

#else  // !PUNKRAY_HAS_PUNKGRAPH

struct HdPunkRayProcedural::_Data {};
bool HdPunkRayProcedural::Available() { return false; }

#endif

HdPunkRayProcedural::HdPunkRayProcedural(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdRprim(id), HdPunkRayGeom(delegate)
{
}

HdPunkRayProcedural::~HdPunkRayProcedural() = default;

void HdPunkRayProcedural::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

TfTokenVector const &HdPunkRayProcedural::GetBuiltinPrimvarNames() const
{
    static const TfTokenVector names;
    return names;
}

HdDirtyBits HdPunkRayProcedural::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr | HdChangeTracker::DirtyPoints |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility |
           HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyCategories |
           HdChangeTracker::DirtyMaterialId;
}

void HdPunkRayProcedural::Sync(HdSceneDelegate *sd, HdRenderParam *renderParam,
                               HdDirtyBits *dirtyBits, TfToken const &reprToken)
{
    SdfPath const &id = GetId();
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    _TextChanged(*dirtyBits);

    if (*dirtyBits & HdChangeTracker::DirtyMaterialId)
        SetMaterialId(sd->GetMaterialId(id));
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
    // The scene index dirties every locator on any change to the procedural
    // or its inputs; read the graph again then.
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id) ||
        (*dirtyBits & HdChangeTracker::DirtyPoints)) {
        _SyncOverrides(sd);
        _SyncGraph(sd);
    }

    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

#ifdef PUNKRAY_HAS_PUNKGRAPH

void HdPunkRayProcedural::_SyncGraph(HdSceneDelegate *sd)
{
    HdSceneIndexBaseRefPtr si = sd->GetRenderIndex().GetTerminalSceneIndex();
    auto data = std::make_shared<_Data>();
    HdSceneIndexPrim self = si ? si->GetPrim(GetId()) : HdSceneIndexPrim();
    HdContainerDataSourceHandle src =
        self.dataSource ? HdContainerDataSource::Cast(self.dataSource->Get(_tokens->source)) : nullptr;
    auto procDs = src ? HdTypedSampledDataSource<SdfPath>::Cast(src->Get(_tokens->proceduralPath)) : nullptr;
    auto outDs = src ? HdTypedSampledDataSource<TfToken>::Cast(src->Get(_tokens->outputName)) : nullptr;
    if (!procDs || !outDs) {
        std::lock_guard<std::mutex> lock(_mutex);
        _data.reset();
        return;
    }
    const SdfPath proc = procDs->GetTypedValue(0.f);
    data->output = outDs->GetTypedValue(0.f).GetString();
    data->label = proc.GetString();
    HdSceneIndexPrim procPrim = si->GetPrim(proc);
    std::string mode = TfGetenv("PUNKRAY_PROCEDURALS");
    if (mode.empty())
        mode = _String(_Primvar(procPrim.dataSource, _tokens->mode));
    data->mode = mode == "eager" ? "expanded" : "deferred";  // pbrt's names
    int64_t reload = 0;
    std::shared_ptr<const pg::Graph> g =
        _LoadGraph(pg::hydra::GraphFile(si, proc, &reload), reload);
    if (g) {
        data->graphText = pg::GraphToText(*g);
        pg::hydra::Binding b = pg::hydra::Bind(si, proc, *g);
        data->inputs = std::move(b.inputs);
        data->devMode = b.devMode;
        data->time = b.time;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _data = g ? data : nullptr;
}

namespace {

// A pbrt string: escapes as pbrt's parser reads them.
std::string _PbrtString(const std::string &s)
{
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\', r += c;
        else if (c == '\n') r += "\\n";
        else if (c == '\t') r += "\\t";
        else if (c == '\r') r += "\\r";
        else r += c;
    }
    return r + "\"";
}

template <typename T>
std::string _Inline(const char *type, const std::string &name, const std::vector<T> &v)
{
    std::string s = " \"" + std::string(type) + " " + name + "\" [";
    char buf[32];
    for (size_t i = 0; i < v.size(); ++i) {
        if (std::is_floating_point<T>::value)
            snprintf(buf, sizeof(buf), "%s%.9g", i ? " " : "", double(v[i]));
        else
            snprintf(buf, sizeof(buf), "%s%lld", i ? " " : "", (long long)v[i]);
        s += buf;
    }
    return s + "]";
}

} // namespace

std::string HdPunkRayProcedural::_Shapes(std::string const &extra) const
{
    if (!_data || _data->graphText.empty())
        return {};
    const _Data &d = *_data;
    using B = punkray::SessionBuffer;
    const bool buffers = _Buffers();
    // Arrays as buffers on the chunked path, else inline.
    auto floats = [&](const char *type, const std::string &name, const std::vector<float> &v) {
        if (!buffers || v.size() < 64)
            return _Inline(type, name, v);
        auto copy = std::make_shared<const std::vector<float>>(v);
        const bool p3 = std::string(type) == "point3";
        return _Buffer(name, name, p3 ? B::Point3 : B::Float, p3 ? v.size() / 3 : v.size(),
                       std::shared_ptr<const void>(copy, copy->data()));
    };
    auto ints = [&](const std::string &name, const std::vector<int> &v) {
        if (!buffers || v.size() < 64)
            return _Inline("integer", name, v);
        auto copy = std::make_shared<const std::vector<int>>(v);
        return _Buffer(name, name, B::Int, v.size(), std::shared_ptr<const void>(copy, copy->data()));
    };
    std::string s = "Shape \"punkgraph\" \"string graph\" " + _PbrtString(d.graphText) +
                    " \"string output\" " + _PbrtString(d.output) + " \"string mode\" " +
                    _PbrtString(d.mode);
    char buf[96];
    snprintf(buf, sizeof(buf), " \"integer devmode\" %d \"float time\" %.9g", d.devMode ? 1 : 0, d.time);
    s += buf;
    for (const auto &kv : d.inputs) {
        const std::string n = "input:" + kv.first;
        const pg::Value &v = kv.second;
        if (v.Type() == pg::types::Float)
            s += _Inline("float", n, std::vector<float>{float(v.AsFloat())});
        else if (v.Type() == pg::types::Int)
            s += _Inline("integer", n, std::vector<long long>{(long long)v.AsInt()});
        else if (v.Type() == pg::types::String)
            s += " \"string " + n + "\" " + _PbrtString(v.AsString());
        else if (auto pts = v.As<pg::PointsData>()) {
            s += floats("point3", n + ":P", pts->P);
            for (const auto &a : pts->floatAttrs)
                s += floats("float", n + ":attr:" + a.first, a.second);
        } else if (auto mesh = v.As<pg::MeshData>()) {
            if (mesh->parts.empty())
                continue;
            if (mesh->parts.size() > 1)
                TF_WARN("Punk Ray %s: input '%s': only the first of %zu mesh parts", d.label.c_str(),
                        kv.first.c_str(), mesh->parts.size());
            const pg::MeshPart &m = mesh->parts[0];
            s += floats("point3", n + ":P", m.P);
            s += ints(n + ":faceCounts", m.faceCounts);
            s += ints(n + ":faceIndices", m.faceIndices);
            for (const auto &a : m.attrs) {
                s += floats("float", n + ":attr:" + a.first, a.second.data);
                const int interp = a.second.interp == pg::MeshAttr::Uniform       ? 0
                                   : a.second.interp == pg::MeshAttr::FaceVarying ? 2
                                                                                 : 1;
                s += _Inline("integer", n + ":attrinfo:" + a.first, std::vector<int>{interp, a.second.comps});
            }
            for (const auto &a : m.uniformInts)
                s += ints(n + ":uniform:" + a.first, a.second);
        } else if (auto crv = v.As<pg::CurvesData>()) {
            if (crv->parts.empty())
                continue;
            if (crv->parts.size() > 1)
                TF_WARN("Punk Ray %s: input '%s': only the first of %zu curve parts", d.label.c_str(),
                        kv.first.c_str(), crv->parts.size());
            const pg::CurvesPart &c = crv->parts[0];
            s += " \"string " + n + ":curves\" [" + _PbrtString(crv->type) + " " + _PbrtString(crv->basis) +
                 " " + _PbrtString(crv->wrap) + "]";
            s += floats("point3", n + ":P", c.P);
            s += ints(n + ":vertexCounts", c.vertexCounts);
            if (!c.widths.empty())
                s += floats("float", n + ":widths", c.widths);
            for (const auto &a : c.vertexAttrs)
                s += floats("float", n + ":vattr:" + a.first, a.second);
            for (const auto &a : c.curveAttrs)
                s += floats("float", n + ":cattr:" + a.first, a.second);
            for (const auto &a : c.curveInts)
                s += ints(n + ":cint:" + a.first, a.second);
        }
    }
    return s + extra + "\n";
}

#else

void HdPunkRayProcedural::_SyncGraph(HdSceneDelegate *) {}
std::string HdPunkRayProcedural::_Shapes(std::string const &) const { return {}; }

#endif

PXR_NAMESPACE_CLOSE_SCOPE
