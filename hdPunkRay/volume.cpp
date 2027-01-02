// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Volumes: OpenVDB fields become a pbrt "nanovdb" medium inside an interface
// box. The density (and temperature) grids are converted to NanoVDB by the
// punkray_vdb2nvdb tool next to pbrt (cached per file and grid).
#include "hdPunkRay.h"

#include "pxr/imaging/hd/field.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/base/gf/matrix3d.h"
#include "pxr/imaging/hd/sceneGlobalsSchema.h"
#include "pxr/imaging/hd/sceneIndex.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <dlfcn.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens, (density)(temperature)(fieldIndex)(openvdbAsset)(houdiniFieldAsset));

// --- volumes in Houdini's memory (CLOSUREPLAN V7) ------------------------------
//
// SOP Import's fields point at "op:/path.sop.volumes...". Houdini's USD_SopVol.so finds the
// grid; punkray_houvdb.so, next to this plugin, holds it and writes it for the converter.

namespace {
struct HouVdb {
    void *(*find)(const char *, const char *, int) = nullptr;
    void *(*findOwn)(const char *, const char *, int) = nullptr;  // (Houdini's own volumes)
    void *(*hold)(void *, int) = nullptr;
    void (*release)(void *) = nullptr;
    int (*same)(const void *, const void *) = nullptr;
    int (*empty)(const void *) = nullptr;
    int (*write)(const char *, const void *const *, const char *const *, int) = nullptr;
    bool ok = false;
    HouVdb()
    {
#ifdef PUNKRAY_HOUDINI
        const char *hfs = getenv("HFS");
        Dl_info info;
        if (!hfs || !dladdr((void *)&HdPunkRay_HoldGrid, &info) || !info.dli_fname)
            return;
        const std::string dir = std::filesystem::path(info.dli_fname).parent_path().string();
        void *sop = dlopen((std::string(hfs) + "/houdini/dso/USD_SopVol.so").c_str(), RTLD_NOW);
        void *own = dlopen((dir + "/punkray_houvdb.so").c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!sop || !own) {
            const char *why = dlerror();
            PUNKRAY_WARN("hdPunkRay: no volumes from Houdini's memory: %s", why ? why : "?");
            return;
        }
        find = (decltype(find))dlsym(sop, "SOPgetVDBVolumePrimitiveWithIndex");
        findOwn = (decltype(findOwn))dlsym(sop, "SOPgetHoudiniVolumePrimitive");
        hold = (decltype(hold))dlsym(own, "punkray_vdb_hold");
        release = (decltype(release))dlsym(own, "punkray_vdb_release");
        same = (decltype(same))dlsym(own, "punkray_vdb_same");
        empty = (decltype(empty))dlsym(own, "punkray_vdb_empty");
        write = (decltype(write))dlsym(own, "punkray_vdb_write");
        ok = find && hold && release && same && empty && write;
#endif
    }
};
const HouVdb &_HouVdb()
{
    static const HouVdb v;
    return v;
}
}  // namespace

HdPunkRayHeldGrid::~HdPunkRayHeldGrid()
{
    if (grid)
        _HouVdb().release(grid);
}

std::shared_ptr<HdPunkRayHeldGrid> HdPunkRay_HoldGrid(
    const std::string &path, const std::string &name, int index,
    const std::shared_ptr<HdPunkRayHeldGrid> &last)
{
    const HouVdb &v = _HouVdb();
    void *grid = v.ok ? v.hold(v.find(path.c_str(), name.c_str(), index), 1) : nullptr;
    if (!grid && v.ok && v.findOwn)
        grid = v.hold(v.findOwn(path.c_str(), name.c_str(), index), 0);
    if (!grid)
        return nullptr;
    static std::atomic<unsigned long long> count{0};
    auto held = std::make_shared<HdPunkRayHeldGrid>();
    held->grid = grid;
    held->empty = v.empty(grid);
    held->id = last && v.same(last->grid, grid) ? last->id : ++count;
    return held;
}

bool HdPunkRay_WriteHeld(const std::string &file, const std::vector<const HdPunkRayHeldGrid *> &grids,
                         const std::vector<std::string> &names)
{
    std::vector<const void *> g;
    std::vector<const char *> n;
    for (size_t i = 0; i < grids.size(); ++i) {
        g.push_back(grids[i]->grid);
        n.push_back(names[i].c_str());
    }
    return !g.empty() && _HouVdb().write(file.c_str(), g.data(), n.data(), int(g.size()));
}

// --- field ------------------------------------------------------------------

HdPunkRayField::HdPunkRayField(SdfPath const &id) : HdField(id) {}

void HdPunkRayField::Sync(HdSceneDelegate *sd, HdRenderParam *renderParam, HdDirtyBits *dirtyBits)
{
    // SCENEAPI step 13: volumes' cached text is stale.
    if (renderParam)
        ++static_cast<HdPunkRayRenderParam *>(renderParam)->delegate->fieldVersion;
    if (*dirtyBits & DirtyParams) {
        VtValue fp = sd->Get(GetId(), HdFieldTokens->filePath);
        std::string path;
        if (fp.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath &ap = fp.UncheckedGet<SdfAssetPath>();
            path = ap.GetResolvedPath().empty() ? ap.GetAssetPath() : ap.GetResolvedPath();
        } else if (fp.IsHolding<std::string>()) {
            path = fp.UncheckedGet<std::string>();
        }
        VtValue fn = sd->Get(GetId(), HdFieldTokens->fieldName);
        std::string grid;
        if (fn.IsHolding<TfToken>())
            grid = fn.UncheckedGet<TfToken>().GetString();
        else if (fn.IsHolding<std::string>())
            grid = fn.UncheckedGet<std::string>();
        int index = -1;
        if (const VtValue v = sd->Get(GetId(), _tokens->fieldIndex); v.IsHolding<int>())
            index = v.UncheckedGet<int>();
        {
            std::lock_guard<std::mutex> l(_mutex);
            _filePath = path;
            _gridName = grid;
            _index = index;
        }
        Hold();
        if (renderParam)
            static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    }
    *dirtyBits = Clean;
}

void HdPunkRayField::Hold()
{
    std::lock_guard<std::mutex> l(_mutex);
    _held = _filePath.rfind("op:", 0) == 0 ? HdPunkRay_HoldGrid(_filePath, _gridName, _index, _held)
                                           : nullptr;
}

// --- volume -----------------------------------------------------------------

// (A field that turns from a VDB into a Houdini volume, or back, in a live session is still
// announced as what it was.)
static HdPunkRayField *_Field(HdRenderIndex &index, const HdVolumeFieldDescriptor &fd)
{
    for (const TfToken &type : {fd.fieldPrimType, _tokens->openvdbAsset, _tokens->houdiniFieldAsset})
        if (auto *field = dynamic_cast<HdPunkRayField *>(index.GetBprim(type, fd.fieldId)))
            return field;
    return nullptr;
}

HdPunkRayVolume::HdPunkRayVolume(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdVolume(id), HdPunkRayGeom(delegate), _slot(delegate->VolumeSlot())
{
}

HdPunkRayVolume::~HdPunkRayVolume()
{
    _delegate->ReleaseVolumeSlot(_slot);
}

void HdPunkRayVolume::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

HdDirtyBits HdPunkRayVolume::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility |
           HdChangeTracker::DirtyVolumeField | HdChangeTracker::DirtyPrimvar |
           HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyInstancer;
}

void HdPunkRayVolume::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
                        HdDirtyBits *dirtyBits, TfToken const &reprToken)
{
    SdfPath const &id = GetId();
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    _TextChanged(*dirtyBits);  // SCENEAPI step 13: the cached text is stale
    if (*dirtyBits & HdChangeTracker::DirtyMaterialId)
        SetMaterialId(sceneDelegate->GetMaterialId(id));
    if (HdChangeTracker::IsTransformDirty(*dirtyBits, id))
        _SyncTransform(sceneDelegate);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (HdChangeTracker::IsVisibilityDirty(*dirtyBits, id))
            _UpdateVisibility(sceneDelegate, dirtyBits);
        _visible = IsVisible();
    }
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id)) {
        _SyncDisplayColor(sceneDelegate);
        float scale = 1.f;
        for (const char *name : {"pbrt:velocityBlurScale", "pbrt_velocityBlurScale",
                                 "karma:object:volumevblurscale"}) {
            const HdPunkRayPrimvar pv = HdPunkRay_FindPrimvar(sceneDelegate, id, {TfToken(name)});
            if (!pv.valid)
                continue;
            if (pv.value.IsHolding<VtFloatArray>() && !pv.value.UncheckedGet<VtFloatArray>().empty())
                scale = pv.value.UncheckedGet<VtFloatArray>()[0];
            else if (VtValue v = VtValue::Cast<float>(pv.value); !v.IsEmpty())
                scale = v.UncheckedGet<float>();
            break;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _velocityScale = scale;
    }

    // Fields: their bindings, resolved now and again when the scene is
    // written (_ResolveFields). Always converted again here: a field's file
    // can change without the volume being marked dirty.
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _fields = sceneDelegate->GetVolumeFieldDescriptors(id);
        _fieldKey.clear();
        if (*dirtyBits & (HdChangeTracker::DirtyExtent | HdChangeTracker::DirtyVolumeField))
            for (const HdVolumeFieldDescriptor &fd : _fields)
                if (auto *field = _Field(sceneDelegate->GetRenderIndex(), fd))
                    field->Hold();
        _ResolveFields(sceneDelegate->GetRenderIndex());
    }

    _UpdateInstancer(sceneDelegate, dirtyBits);
    HdInstancer::_SyncInstancerAndParents(sceneDelegate->GetRenderIndex(), GetInstancerId());
    _SyncInstancing(sceneDelegate);
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

namespace {
// CLOSUREPLAN V7, the field contract: a volume whose field has one of these names
// needs no settings. All are shares of space (0-1); the radius is in metres, the
// temperature in kelvin. The prim's own pbrt:particleAmount (also "none") or a
// Karma pyro material replaces it, and its other settings replace the defaults here.
struct SimField {
    const char *name, *amount, *particle, *radius;
    float diameter;  // micrometres, without a radius field
};
const SimField kSimFields[] = {
    {"bubble_fraction", "volumefraction", "bubble", "bubble_radius", 1000},
    {"spray_fraction", "volumefraction", "water", "droplet_radius", 200},
    {"foam_fraction", "foam", "", "foam_bubble_radius", 1000},
    {"soot_fraction", "soot", "", "", 0}};
}  // namespace

// A velocity field: 3 for a vector, 0-2 for one axis of it, else -1.
static int _VelocityAxis(const std::string &name)
{
    for (const char *v : {"vel", "velocity", "v"}) {
        if (name == v)
            return 3;
        const size_t n = std::strlen(v);
        if (name.size() == n + 2 && name.compare(0, n, v) == 0 && (name[n] == '.' || name[n] == '_') &&
            name[n + 1] >= 'x' && name[n + 1] <= 'z')
            return name[n + 1] - 'x';
    }
    return -1;
}

// The density field is the one named "density", or the first; "temperature"
// is optional. A Karma pyro material names its own density and fire (emission)
// fields; its medium parameters are read when the scene is written (material
// edits don't resync the volume). PERFPLAN P1.7: also called by Write, since a
// field's file can change without the volume being synced (a VDB sequence's
// frames): converted again when the files or grids differ from the last ones.
// Under _mutex.
void HdPunkRayVolume::_ResolveFields(HdRenderIndex &index) const
{
    TfToken densityName = _tokens->density, temperatureName = _tokens->temperature;
    if (!GetMaterialId().IsEmpty()) {
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, GetMaterialId()))) {
            const HdPunkRayMaterialDesc desc = m->GetDesc();
            if (!desc.volumeParams.empty()) {
                densityName = desc.densityField;
                if (!desc.fireField.IsEmpty())
                    temperatureName = desc.fireField;
            }
        }
    }
    // (_phase holds the prim's own settings, as pbrt's parameters.)
    _simField = -1;
    TfToken sizeName(_particleAmount ? _sizeField : std::string());
    bool karma = false;
    if (!GetMaterialId().IsEmpty())
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, GetMaterialId())))
            karma = !m->GetDesc().volumeParams.empty();
    if (!karma && _phase.find(" particleamount\"") == std::string::npos) {
        int found = 0;
        for (const HdVolumeFieldDescriptor &fd : _fields)
            for (int i = 0; i < int(std::size(kSimFields)); ++i)
                if (fd.fieldName == kSimFields[i].name && ++found == 1)
                    _simField = i;
        if (found > 1)
            PUNKRAY_WARN("hdPunkRay: %s holds several simulation fields; only %s renders. Give each "
                         "its own volume (SOP attribute usdvolumepath).", GetId().GetText(),
                         kSimFields[_simField].name);
        if (_simField >= 0) {
            densityName = TfToken(kSimFields[_simField].name);
            sizeName = TfToken(_sizeField.empty() ? kSimFields[_simField].radius : _sizeField);
        }
    }
    std::string densityFile, densityGrid, temperatureFile, temperatureGrid, sizeFile, sizeGrid;
    std::shared_ptr<HdPunkRayHeldGrid> densityHeld, temperatureHeld, sizeHeld;
    // Velocities: one vector field, or one for each axis (Houdini's own volumes).
    std::string velocityFile[3], velocityGrid[3];
    std::shared_ptr<HdPunkRayHeldGrid> velocityHeld[3];
    for (const HdVolumeFieldDescriptor &fd : _fields) {
        auto *field = _Field(index, fd);
        if (!field)
            continue;
        std::string file, grid;
        field->Get(&file, &grid);
        if (grid.empty())
            grid = fd.fieldName.GetString();
        if (const int axis = _VelocityAxis(fd.fieldName.GetString());
            axis >= 0 && fd.fieldName != densityName && fd.fieldName != temperatureName &&
            fd.fieldName != sizeName) {
            const int k = axis % 3;
            if (axis == 3)  // (the vector field is all three)
                velocityFile[1] = velocityFile[2] = velocityGrid[1] = velocityGrid[2] = "";
            velocityFile[k] = file;
            velocityGrid[k] = grid;
            velocityHeld[k] = field->Held();
            continue;
        }
        if (!sizeName.IsEmpty() && fd.fieldName == sizeName) {
            sizeFile = file;
            sizeGrid = grid;
            sizeHeld = field->Held();
            continue;
        }
        // (One field may be both: a glow that goes by the density.)
        const bool isTemperature = !temperatureName.IsEmpty() && fd.fieldName == temperatureName;
        if (isTemperature) {
            temperatureFile = file;
            temperatureGrid = grid;
            temperatureHeld = field->Held();
        }
        if (fd.fieldName == densityName || (!isTemperature && densityFile.empty())) {
            densityFile = file;
            densityGrid = grid;
            densityHeld = field->Held();
        }
    }
    // Motion blur from the velocities. Ray times are frames from this one.
    const GfVec2f shutter = _Shutter();
    std::string velocity;
    float perFrame = 0;
    double seconds[2] = {0, 0};
    const bool threeVelocities = !velocityGrid[1].empty() && !velocityGrid[2].empty();
    if (shutter[0] < shutter[1] && _velocityScale != 0 && !velocityGrid[0].empty()) {
        // (husk leaves the scene's rate at 24 and gives the real one as a setting.)
        static const TfToken houdiniFps("houdini:fps");
        const VtValue rate = VtValue::Cast<double>(_delegate->GetRenderSetting(houdiniFps));
        double fps = rate.IsEmpty() ? 0 : rate.UncheckedGet<double>();
        if (HdSceneIndexBaseRefPtr si = fps > 0 ? nullptr : index.GetTerminalSceneIndex())
            if (HdSceneGlobalsSchema globals = HdSceneGlobalsSchema::GetFromSceneIndex(si))
                if (HdDoubleDataSourceHandle ds = globals.GetTimeCodesPerSecond())
                    fps = ds->GetTypedValue(0);
        if (!(fps > 0))
            fps = 24;  // (USD's own)
        perFrame = float(_velocityScale / fps);
        for (int k = 0; k < 2; ++k)
            seconds[k] = shutter[k] * double(perFrame);
        bool together = densityHeld ? velocityHeld[0] != nullptr : velocityFile[0] == densityFile;
        if (threeVelocities)
            for (int k = 1; k < 3; ++k)
                together &= densityHeld ? velocityHeld[k] != nullptr : velocityFile[k] == densityFile;
        if (!together)
            PUNKRAY_WARN("hdPunkRay: %s: its velocities aren't in the density's file (or aren't "
                         "floats): it doesn't blur with them.", GetId().GetText());
        else if (densityHeld)
            velocity = threeVelocities ? "velocity.x,velocity.y,velocity.z" : "velocity";
        else
            velocity = velocityGrid[0] + (threeVelocities ? "," + velocityGrid[1] + "," + velocityGrid[2] : "");
    }
    if (velocity.empty())
        perFrame = 0;
    else {
        char times[80];
        snprintf(times, sizeof(times), " %.9g %.9g", seconds[0], seconds[1]);
        velocity += times;
    }
    _velocityPerFrame = perFrame;
    const std::string quantize = _delegate->GetVolumeQuantize();
    if (getenv("PUNKRAY_DEBUG"))
        fprintf(stderr, "hdPunkRay volume %s: %zu fields, density %s \"%s\" %s, temperature %s\n", GetId().GetText(),
                _fields.size(), densityFile.substr(0, 60).c_str(), densityGrid.c_str(),
                !densityHeld ? "not held" : densityHeld->empty ? "empty" : "held", temperatureHeld ? "held" : "-");
    std::string key = densityFile + '\n' + densityGrid + '\n' + temperatureFile + '\n' +
                      temperatureGrid + '\n' + sizeFile + '\n' + sizeGrid + '\n' + quantize + '\n' + velocity;
    auto id = [](const std::shared_ptr<HdPunkRayHeldGrid> &h) { return std::to_string(h ? h->id : 0); };
    std::string heldKey = id(densityHeld) + ' ' + id(temperatureHeld) + ' ' + id(sizeHeld);
    if (!velocity.empty())
        heldKey += ' ' + id(velocityHeld[0]) + ' ' + id(velocityHeld[1]) + ' ' + id(velocityHeld[2]) + velocity;
    key += '\n' + heldKey;
    if (key == _fieldKey)
        return;
    _fieldKey = std::move(key);
    std::string nvdb;
    GfRange3d bbox;
    bool hasTemperature = false, hasSize = false;
    if (densityHeld) {
        // All from Houdini's memory, whichever node each comes from. Converted again only
        // when one has changed (the volume is synced for much less).
        hasTemperature = temperatureHeld != nullptr;
        hasSize = sizeHeld != nullptr;
        if (densityHeld->empty) {
            // (No spray in this frame: nothing to say.)
        } else if (_heldKey == heldKey + quantize && !_nvdb.empty()) {
            nvdb = _nvdb;
            bbox = _bbox;
        } else {
            std::vector<const HdPunkRayHeldGrid *> grids = {densityHeld.get()};
            std::vector<std::string> names = {"density"};
            if (hasTemperature) {
                grids.push_back(temperatureHeld.get());
                names.push_back("temperature");
            }
            if (hasSize) {
                grids.push_back(sizeHeld.get());
                names.push_back("size");
            }
            if (!velocity.empty())
                for (int k = 0; k < (threeVelocities ? 3 : 1); ++k) {
                    grids.push_back(velocityHeld[k].get());
                    names.push_back(threeVelocities ? std::string("velocity.") + "xyz"[k] : "velocity");
                }
            const std::string file = _delegate->NewTempPath("houdini", ".vdb");
            if (!HdPunkRay_WriteHeld(file, grids, names) ||
                !_delegate->GetNanoVDB(file, "density", hasTemperature ? "temperature" : "",
                                       hasSize ? "size" : "", quantize, velocity, &nvdb, &bbox))
                nvdb.clear();
            std::error_code ec;
            std::filesystem::remove(file, ec);
            _heldKey = heldKey + quantize;
            // A live session converts at every edit and frame: only the last files stay (a
            // render that starts may still read the one before).
            if (!nvdb.empty())
                _heldFiles.push_back(nvdb);
            while (_heldFiles.size() > 3) {
                std::filesystem::remove(_heldFiles.front(), ec);
                std::filesystem::remove(_heldFiles.front() + ".bbox", ec);
                _heldFiles.erase(_heldFiles.begin());
            }
        }
        if (!_sizeField.empty() && !sizeName.IsEmpty() && !hasSize)
            PUNKRAY_WARN("hdPunkRay: %s: the size field \"%s\" isn't a field of the volume; the "
                         "particle diameter is used everywhere.", GetId().GetText(),
                         _sizeField.c_str());
    } else if (densityFile.rfind("op:", 0) == 0) {
        PUNKRAY_WARN("hdPunkRay: %s: the volume isn't in Houdini's memory (%s). husk needs the "
                     "scene saved with a USD ROP, which writes its volumes to disk.",
                     GetId().GetText(), densityFile.c_str());
    } else if (!densityFile.empty()) {
        // The temperature grid only goes along when it's in the same file.
        const bool sameFile = !temperatureFile.empty() && temperatureFile == densityFile;
        hasTemperature = sameFile;
        hasSize = !sizeFile.empty() && sizeFile == densityFile;
        if (!_sizeField.empty() && !sizeName.IsEmpty() && !hasSize)
            PUNKRAY_WARN("hdPunkRay: %s: the size field \"%s\" isn't a field of the volume in the "
                         "density's file; the particle diameter is used everywhere.",
                         GetId().GetText(), _sizeField.c_str());
        if (!_delegate->GetNanoVDB(densityFile, densityGrid, sameFile ? temperatureGrid : "",
                                   hasSize ? sizeGrid : "", quantize, velocity, &nvdb, &bbox))
            nvdb.clear();
    }
    _nvdb = nvdb;
    _bbox = bbox;
    _hasTemperature = hasTemperature && !nvdb.empty();
    _hasSize = hasSize && !nvdb.empty();
}

void HdPunkRayVolume::Write(std::ostream &os, HdRenderIndex &index, TfTokenVector const &renderTags,
                         HdPunkRayWriteContext &ctx) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    _ResolveFields(index);
    if (!_visible || _nvdb.empty() || _bbox.IsEmpty())
        return;
    if (!renderTags.empty() &&
        std::find(renderTags.begin(), renderTags.end(), GetRenderTag()) == renderTags.end())
        return;
    if (_instanced) {
        static bool warned = false;
        if (!warned)
            PUNKRAY_WARN("hdPunkRay: instanced volumes aren't supported (%s)", GetId().GetText());
        warned = true;
        return;
    }
    // A pbrt medium lives in the coordinate system current at MakeNamedMedium:
    // the volume's transform at shutter open. Its own move from there goes along as
    // matrices; its box stands still and holds all of the move.
    const std::vector<float> times = _MotionTimes(HdPunkRaySettingsTokens->xformSamples, _ownXformSamples);
    const GfMatrix4d xf = HdPunkRay_XformAt(_xform, times[0]);
    std::vector<GfMatrix4d> moves;
    for (float t : times)
        moves.push_back(HdPunkRay_XformAt(_xform, t) * xf.GetInverse());
    if (std::all_of(moves.begin(), moves.end(),
                    [](const GfMatrix4d &m) { return GfIsClose(m, GfMatrix4d(1), 1e-9); }))
        moves.clear();
    GfRange3d bbox = _bbox;
    if (!moves.empty()) {
        GfVec3d turn(0);
        for (int c = 0; c < 8; ++c)
            for (size_t i = 0; i < moves.size(); ++i) {
                const GfVec3d p = moves[i].Transform(_bbox.GetCorner(c));
                bbox.UnionWith(p);
                // Between two samples a corner goes along an arc: less than half of its chord away.
                if (i && !GfIsClose(moves[i].ExtractRotationMatrix(), moves[i - 1].ExtractRotationMatrix(), 1e-9))
                    turn = GfVec3d(std::max(turn[0], .5 * (p - moves[i - 1].Transform(_bbox.GetCorner(c))).GetLength()));
            }
        bbox = GfRange3d(bbox.GetMin() - turn, bbox.GetMax() + turn);
    }
    const float density =
        _delegate->GetSetting<float>(HdPunkRaySettingsTokens->volumeDensity, 1.f);
    const float albedo = std::min(
        1.f, std::max(0.f, _delegate->GetSetting<float>(HdPunkRaySettingsTokens->volumeAlbedo,
                                                        0.9f)));
    GfVec3f tint = _hasDisplayColor ? _displayColor : GfVec3f(1.f);
    const GfVec3f sigmaS = albedo * tint;
    const GfVec3f sigmaA = GfVec3f(1.f) - sigmaS;
    const float tempScale =
        _delegate->GetSetting<float>(HdPunkRaySettingsTokens->volumeTemperatureScale, 0.f);

    const std::string name = "punkray_vol_" + ctx.namePrefix + std::to_string(ctx.volumeCounter++);
    // Volumes from one simulation often have the same box, and a ray that crosses
    // two faces in one place only meets one of them (it goes on a little past it):
    // it would miss a volume. So each box is a little larger than the one before.
    // The grid is empty out there: the picture stays the same.
    GfVec3d lo = bbox.GetMin(), hi = bbox.GetMax();
    if (_slot > 0) {
        GfRange3d world;
        double far = 0;
        for (int i = 0; i < 8; ++i) {
            const GfVec3d p = xf.Transform(bbox.GetCorner(i));
            world.UnionWith(p);
            for (int k = 0; k < 3; ++k)
                far = std::max(far, std::abs(p[k]));
        }
        const double size = (hi - lo).GetLength(), worldSize = world.GetSize().GetLength();
        if (worldSize > 0) {
            const GfVec3d grow(_slot * (1e-4 * size + 1e-5 * far * size / worldSize));
            lo -= grow;
            hi += grow;
        }
    }
    char box[512];
    // Outward-facing box: pbrt picks the medium a ray enters from the normal.
    snprintf(box, sizeof(box),
             "  Shape \"trianglemesh\" \"integer indices\" [0 2 1 0 3 2  4 5 6 4 6 7  "
             "0 5 4 0 1 5  3 6 2 3 7 6  0 7 3 0 4 7  1 6 5 1 2 6]\n"
             "    \"point3 P\" [%.9g %.9g %.9g  %.9g %.9g %.9g  %.9g %.9g %.9g  %.9g %.9g %.9g  "
             "%.9g %.9g %.9g  %.9g %.9g %.9g  %.9g %.9g %.9g  %.9g %.9g %.9g]\n",
             lo[0], lo[1], lo[2], hi[0], lo[1], lo[2], hi[0], hi[1], lo[2], lo[0], hi[1], lo[2],
             lo[0], lo[1], hi[2], hi[0], lo[1], hi[2], hi[0], hi[1], hi[2], lo[0], hi[1], hi[2]);
    // The prim's own settings, and what its field's name says where they are silent.
    const SimField *sim = _simField >= 0 ? &kSimFields[_simField] : nullptr;
    std::string phase = _phase;
    if (sim) {
        auto add = [&](const char *type, const std::string &key, const std::string &value) {
            if (_phase.find(" " + key + "\"") == std::string::npos)
                phase += std::string(" \"") + type + " " + key + "\" " + value;
        };
        add("string", "particleamount", HdPunkRay_Quote(sim->amount));
        if (sim->particle[0])
            add("string", "particle", HdPunkRay_Quote(sim->particle));
        if (sim->diameter > 0)
            add("float", "particlediameter", std::to_string(sim->diameter));
    }
    const bool amount = _particleAmount || sim;
    os << "# " << GetId().GetString() << "\nAttributeBegin\n  Transform "
       << HdPunkRay_Matrix(xf) << "\n  MakeNamedMedium " << HdPunkRay_Quote(name)
       << " \"string type\" \"nanovdb\" \"string filename\" " << HdPunkRay_Quote(_nvdb);
    if (_velocityPerFrame != 0) {
        const GfVec2f shutter = _Shutter();
        char text[160];
        snprintf(text, sizeof(text), " \"float velocityscale\" %.9g \"float punkrayshutter\" [%.9g %.9g]",
                 _velocityPerFrame, shutter[0], shutter[1]);
        os << text;
    }
    if (!moves.empty()) {
        os << " \"float punkraymotiontimes\" [";
        for (float t : times)
            os << ' ' << t;
        os << " ] \"float punkraymotion\" [";
        for (const GfMatrix4d &m : moves)
            for (int i = 0; i < 16; ++i) {
                char number[32];
                snprintf(number, sizeof(number), " %.9g", m.data()[i]);
                os << number;
            }
        os << " ]";
    }
    std::string volumeParams, volumePhase;
    bool glows = false;
    // (An amount of particles says all a smoke shader would.)
    if (!amount && !GetMaterialId().IsEmpty())
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, GetMaterialId())))
        {
            const HdPunkRayMaterialDesc desc = m->GetDesc();
            volumeParams = desc.volumeParams;
            volumePhase = desc.volumePhase;
            glows = desc.volumeMaterialX && !desc.fireField.IsEmpty();
        }
    if (!volumeParams.empty()) {
        // Karma pyro material (HdPunkRay_PyroVolume). Fire needs the
        // temperature grid; without it pbrt renders smoke only.
        os << volumeParams;
        if (_phase.find(" phase\"") == std::string::npos)
            os << volumePhase;
        if (glows && !_hasTemperature)
            PUNKRAY_WARN("hdPunkRay: %s: the field its material's glow reads isn't in the density's "
                         "file: it doesn't glow.", GetId().GetText());
        // PERFPLAN P6.2: pbrt:fireLights off: the fire isn't a light.
        if (!_delegate->GetSetting<bool>(HdPunkRaySettingsTokens->fireLights, true))
            os << " \"bool punkrayfirelight\" false";
    } else {
        os << " \"rgb sigma_a\" " << HdPunkRay_Rgb(sigmaA) << " \"rgb sigma_s\" "
           << HdPunkRay_Rgb(sigmaS) << " \"float scale\" " << density;
        if (phase.find("particleamount\" \"soot\"") != std::string::npos) {
            // CLOSUREPLAN V3: glows by itself; its own scale and offset (in _phase) make kelvin.
            if (!_hasTemperature)
                PUNKRAY_WARN("hdPunkRay: %s: soot without a \"temperature\" field in the density's file "
                             "doesn't glow: it is black smoke.", GetId().GetText());
            if (!_delegate->GetSetting<bool>(HdPunkRaySettingsTokens->fireLights, true))
                os << " \"bool firelight\" false";
        } else if (_hasTemperature && tempScale > 0.f)
            os << " \"float temperaturescale\" " << tempScale;
        else
            os << " \"float Lescale\" 0";
    }
    if (const int set = _delegate->LimitSet(_ownLimits, _ownKarmaLimits))  // PERFPLAN P13.5
        os << " \"integer punkraylimitset\" " << set;
    if (!_ownName.empty())
        os << " \"string punkrayaov\" " << HdPunkRay_Quote(_ownName);
    os << phase;
    if (amount) {
        os << " \"float particlemetersperunit\" " << _particleMeters;
        if (_hasSize)  // a radius in scene units, or in metres (the contract's)
            os << " \"string particlesizegrid\" \"size\" \"float particlesizescale\" "
               << 2e6 * (sim && _sizeField.empty() ? 1 : _particleMeters);
    }
    if (_insideDielectrics || (sim && !_insideDielectricsSet && !std::strcmp(sim->particle, "bubble")))
        os << " \"bool punkrayindielectric\" true";
    os << "\n  MediumInterface " << HdPunkRay_Quote(name) << " \"\"\n  Material \"interface\"\n"
       << box << "AttributeEnd\n";
}

PXR_NAMESPACE_CLOSE_SCOPE
