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

#include <cstring>
#include <iterator>
#include <cstdio>

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens, (density)(temperature));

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
        std::lock_guard<std::mutex> l(_mutex);
        _filePath = path;
        _gridName = grid;
        if (renderParam)
            static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    }
    *dirtyBits = Clean;
}

// --- volume -----------------------------------------------------------------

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
    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, id))
        _SyncDisplayColor(sceneDelegate);

    // Fields: their bindings, resolved now and again when the scene is
    // written (_ResolveFields). Always converted again here: a field's file
    // can change without the volume being marked dirty.
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _fields = sceneDelegate->GetVolumeFieldDescriptors(id);
        _fieldKey.clear();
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
    for (const HdVolumeFieldDescriptor &fd : _fields) {
        auto *field = dynamic_cast<HdPunkRayField *>(index.GetBprim(fd.fieldPrimType, fd.fieldId));
        if (!field)
            continue;
        std::string file, grid;
        field->Get(&file, &grid);
        if (grid.empty())
            grid = fd.fieldName.GetString();
        if (!sizeName.IsEmpty() && fd.fieldName == sizeName) {
            sizeFile = file;
            sizeGrid = grid;
        } else if (!temperatureName.IsEmpty() && fd.fieldName == temperatureName) {
            temperatureFile = file;
            temperatureGrid = grid;
        } else if (fd.fieldName == densityName || densityFile.empty()) {
            densityFile = file;
            densityGrid = grid;
        }
    }
    const std::string quantize = _delegate->GetVolumeQuantize();
    std::string key = densityFile + '\n' + densityGrid + '\n' + temperatureFile + '\n' +
                      temperatureGrid + '\n' + sizeFile + '\n' + sizeGrid + '\n' + quantize;
    if (key == _fieldKey)
        return;
    _fieldKey = std::move(key);
    std::string nvdb;
    GfRange3d bbox;
    bool hasTemperature = false, hasSize = false;
    if (densityFile.rfind("op:", 0) == 0) {
        PUNKRAY_WARN("hdPunkRay: %s: in-memory Houdini volumes (%s) aren't supported; write the "
                "VDB to disk (e.g. with a File Cache) to render it", GetId().GetText(),
                densityFile.c_str());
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
                                   hasSize ? sizeGrid : "", quantize, &nvdb, &bbox))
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
    // the volume's transform (at shutter open; media don't move).
    const GfMatrix4d xf = HdPunkRay_XformAt(_xform, _Shutter()[0]);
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
    GfVec3d lo = _bbox.GetMin(), hi = _bbox.GetMax();
    if (_slot > 0) {
        GfRange3d world;
        double far = 0;
        for (int i = 0; i < 8; ++i) {
            const GfVec3d p = xf.Transform(_bbox.GetCorner(i));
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
    std::string volumeParams;
    // (An amount of particles says all a smoke shader would.)
    if (!amount && !GetMaterialId().IsEmpty())
        if (auto *m = static_cast<HdPunkRayMaterial *>(
                index.GetSprim(HdPrimTypeTokens->material, GetMaterialId())))
            volumeParams = m->GetDesc().volumeParams;
    if (!volumeParams.empty()) {
        // Karma pyro material (HdPunkRay_PyroVolume). Fire needs the
        // temperature grid; without it pbrt renders smoke only.
        os << volumeParams;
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
