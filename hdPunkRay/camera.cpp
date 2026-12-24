// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Camera sprim that also keeps transform samples for camera motion blur.
#include "hdPunkRay.h"
#include "env.h"

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/base/gf/vec2d.h"
#include "pxr/usd/sdf/assetPath.h"

#include "pxr/base/js/json.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/base/tf/stringUtils.h"

#include <dlfcn.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

PXR_NAMESPACE_OPEN_SCOPE

// GPUPLAN L8.1: pbrt's named camera sensors (util/spectrum.cpp).
bool HdPunkRay_IsNamedCameraSensor(std::string const &name)
{
    static const char *names[] = {"canon_eos_100d", "canon_eos_1dx_mkii", "canon_eos_200d", "canon_eos_200d_mkii", "canon_eos_5d", "canon_eos_5d_mkii", "canon_eos_5d_mkiii", "canon_eos_5d_mkiv", "canon_eos_5ds", "canon_eos_m", "hasselblad_l1d_20c", "nikon_d810", "nikon_d850", "sony_ilce_6400", "sony_ilce_7m3", "sony_ilce_7rm3", "sony_ilce_9"};
    for (const char *n : names)
        if (name == n)
            return true;
    return false;
}

HdPunkRayCamera::HdPunkRayCamera(SdfPath const &id) : HdCamera(id) {}

void HdPunkRayCamera::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
                        HdDirtyBits *dirtyBits)
{
    if ((*dirtyBits & DirtyTransform) && !GetId().IsEmpty()) {
        HdTimeSampleArray<GfMatrix4d, 4> sa;
        HdPunkRay_SampleXform(
            [&](float a, float b, HdTimeSampleArray<GfMatrix4d, 4> *s) {
                sceneDelegate->SampleTransform(GetId(), a, b, s);
            },
            &sa);
        std::lock_guard<std::mutex> l(_mutex);
        _xform = sa;
    }
    if ((*dirtyBits & DirtyParams) && !GetId().IsEmpty()) {
        // pbrt:sensor "bands": the image's R, G and B are three Gaussian
        // spectral responses (pbrt:sensorRed/Green/Blue = center, FWHM in nm,
        // 360-1100), written raw: false-color infrared (the defaults: R 850,
        // G 650, B 550 nm), monochrome infrared (three equal bands), ...
        // "cie1931" (default) is the usual color camera.
        auto get = [&](const char *name) {
            return sceneDelegate->GetCameraParamValue(GetId(), TfToken(name));
        };
        VtValue m = get("pbrt:sensor");
        const std::string mode = m.IsHolding<TfToken>()       ? m.UncheckedGet<TfToken>().GetString()
                                 : m.IsHolding<std::string>() ? m.UncheckedGet<std::string>()
                                                              : std::string("cie1931");
        std::string sensor;
        if (mode == "bands") {
            auto band = [&](const char *name, GfVec2f def) {
                VtValue v = get(name);
                if (v.IsHolding<GfVec2f>()) return v.UncheckedGet<GfVec2f>();
                if (v.IsHolding<GfVec2d>()) return GfVec2f(v.UncheckedGet<GfVec2d>());
                return def;
            };
            const GfVec2f r = band("pbrt:sensorRed", GfVec2f(850, 100));
            const GfVec2f g = band("pbrt:sensorGreen", GfVec2f(650, 80));
            const GfVec2f b = band("pbrt:sensorBlue", GfVec2f(550, 80));
            std::ostringstream os;
            os << " \"string sensor\" \"punkraybands\" \"float punkraysensorbands\" [" << r[0]
               << " " << r[1] << " " << g[0] << " " << g[1] << " " << b[0] << " " << b[1] << "]";
            sensor = os.str();
        } else if (mode == "film") {
            // GPUPLAN L7.5: a film stock's layer sensitivities (tools/filmsim
            // turns the raw layer exposures into the stock's look in post;
            // punkray-film.ocio previews it in the viewport).
            VtValue sv = get("pbrt:filmStock");
            std::string stock = sv.IsHolding<std::string>() ? sv.UncheckedGet<std::string>()
                                : sv.IsHolding<TfToken>()   ? sv.UncheckedGet<TfToken>().GetString()
                                : sv.IsHolding<SdfAssetPath>()
                                    ? sv.UncheckedGet<SdfAssetPath>().GetResolvedPath()
                                    : std::string();
            VtValue uv = get("pbrt:filmUvCut");
            const float uvCut = uv.IsHolding<float>()    ? uv.UncheckedGet<float>()
                                : uv.IsHolding<double>() ? float(uv.UncheckedGet<double>())
                                                         : 410.f;
            sensor = HdPunkRay_FilmSensorParams(stock, uvCut, GetId().GetText());
        } else if (mode == "table" || HdPunkRay_IsNamedCameraSensor(mode)) {
            // GPUPLAN L8.1/L8.2: a real camera's curves: pbrt's named sensors, or a
            // CSV (wavelength_nm,r,g,b; "# exposure_k:" -> raw DN) such as the
            // spectral rig exports. pbrt:rawSensor: camera-native RGB (no XYZ fit).
            VtValue rv = get("pbrt:rawSensor");
            const bool raw = rv.IsHolding<bool>() ? rv.UncheckedGet<bool>() : (mode == "table");
            std::ostringstream os;
            if (mode == "table") {
                VtValue fv = get("pbrt:sensorFile");
                std::string f = fv.IsHolding<SdfAssetPath>()
                                    ? fv.UncheckedGet<SdfAssetPath>().GetResolvedPath()
                                : fv.IsHolding<std::string>() ? fv.UncheckedGet<std::string>()
                                                              : std::string();
                if (f.empty() && fv.IsHolding<SdfAssetPath>())
                    f = fv.UncheckedGet<SdfAssetPath>().GetAssetPath();
                if (f.empty())
                    PUNKRAY_WARN("hdPunkRay: %s: pbrt:sensor table needs pbrt:sensorFile", GetId().GetText());
                else
                    os << " \"string sensor\" \"punkraytable\" \"string punkraysensorfile\" "
                       << HdPunkRay_Quote(f);
            } else
                os << " \"string sensor\" " << HdPunkRay_Quote(mode);
            if (!os.str().empty())
                os << " \"bool punkrayrawsensor\" " << (raw ? "true" : "false");
            sensor = os.str();
        } else if (mode != "cie1931" && !mode.empty()) {
            PUNKRAY_WARN("hdPunkRay: %s: pbrt:sensor \"%s\" unknown (cie1931, bands, film, table, "
                    "or a camera such as canon_eos_5d_mkii)",
                    GetId().GetText(), mode.c_str());
        }
        // White balance: the light that comes out neutral, kelvin (0 = off; a
        // camera's own default is 6500) and green/magenta tint. The raw kinds of
        // sensor write what the layers or channels caught, so it has no part there.
        auto number = [&](const char *name) {
            VtValue v = get(name);
            return v.IsHolding<float>()    ? v.UncheckedGet<float>()
                   : v.IsHolding<double>() ? float(v.UncheckedGet<double>())
                   : v.IsHolding<int>()    ? float(v.UncheckedGet<int>())
                                           : 0.f;
        };
        if (const float kelvin = number("pbrt:whiteBalance"); kelvin > 0) {
            std::ostringstream os;
            os << " \"float whitebalance\" " << GfClamp(kelvin, 1000.f, 25000.f)
               << " \"float punkraytint\" " << GfClamp(number("pbrt:tint"), -150.f, 150.f);
            sensor += os.str();
        }
        // GPUPLAN L6.5: a real lens (pbrt realistic camera).
        auto str = [&](const char *name) -> std::string {
            VtValue v = get(name);
            if (v.IsHolding<SdfAssetPath>()) {
                const SdfAssetPath &a = v.UncheckedGet<SdfAssetPath>();
                return a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
            }
            if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
            if (v.IsHolding<TfToken>()) return v.UncheckedGet<TfToken>().GetString();
            return {};
        };
        std::string lensFile = str("pbrt:lensFile"), aperture = str("pbrt:apertureShape");
        VtValue fe = get("pbrt:filmExposure");
        const float filmExposure = mode != "film"              ? 0.f
                                   : fe.IsHolding<float>()     ? fe.UncheckedGet<float>()
                                   : fe.IsHolding<double>()    ? float(fe.UncheckedGet<double>())
                                                               : 0.f;
        if (aperture == "circular")
            aperture.clear();
        std::lock_guard<std::mutex> l(_mutex);
        _sensor = sensor;
        _lensFile = lensFile;
        _aperture = aperture;
        _filmExposure = filmExposure;
    }
    HdCamera::Sync(sceneDelegate, renderParam, dirtyBits);
}

std::string HdPunkRayCamera::GetSensorParams() const
{
    std::lock_guard<std::mutex> l(_mutex);
    return _sensor;
}

float HdPunkRayCamera::GetFilmExposure() const
{
    std::lock_guard<std::mutex> l(_mutex);
    return _filmExposure;
}

// GPUPLAN L7.5: Film parameters of the punkrayfilm sensor from a stock JSON
// (data/film schema): a path, or a name looked up in $PUNKRAY_FILM_DIR and in
// data/film next to the plugin.
// uvCut: the camera's lens and UV filter, an edge at this wavelength (nm; half
// the light, 8 nm wide, as in tools/filmsim). Film's blue layer sees violet
// (380-410 nm) that the eye hardly does, and the smooth spectra pbrt makes of
// saturated red RGBs rise there (ACEScg 0.4 0.02 0.02 reflects 0.44 at 400 nm): reds
// turned magenta. pbrt scales each layer to the reference illuminant
// afterwards, so neutrals stay.
std::string HdPunkRay_FilmSensorParams(std::string const &stock, float uvCut, const char *who)
{
    namespace fs = std::filesystem;
    std::vector<fs::path> cands;
    if (!stock.empty() && (stock.find('/') != std::string::npos || TfStringEndsWith(stock, ".json")))
        cands.push_back(stock);
    else {
        std::string name = stock.empty() ? std::string("punkray_synthetic_negative") : stock;
        // The bundled stocks were hdpbrt_synthetic_* before the rename.
        if (TfStringStartsWith(name, "hdpbrt_synthetic_"))
            name = "punkray_synthetic_" + name.substr(17);
        name += ".json";
        if (const std::string d = HdPunkRay_Getenv("FILM_DIR"); !d.empty())
            cands.push_back(fs::path(d) / name);
        Dl_info info;
        if (dladdr((void *)&HdPunkRay_FilmSensorParams, &info) && info.dli_fname) {
            fs::path dir = fs::path(info.dli_fname).parent_path();
            cands.push_back(dir / "data" / "film" / name);
            cands.push_back(dir / ".." / "data" / "film" / name);
        }
    }
    for (const fs::path &p : cands) {
        std::ifstream in(p);
        if (!in)
            continue;
        std::stringstream ss;
        ss << in.rdbuf();
        JsParseError err;
        JsValue v = JsParseString(ss.str(), &err);
        if (!v.IsObject()) {
            PUNKRAY_WARN("hdPunkRay: %s: %s: not a film stock (%s, line %d)", who, p.c_str(),
                    err.reason.c_str(), err.line);
            return {};
        }
        const JsObject &o = v.GetJsObject();
        auto arr = [&](const JsObject &obj, const char *k) {
            std::vector<double> out;
            auto it = obj.find(k);
            if (it != obj.end() && it->second.IsArray())
                for (const JsValue &e : it->second.GetJsArray())
                    out.push_back(e.IsReal() ? e.GetReal() : double(e.GetInt()));
            return out;
        };
        const std::vector<double> wl = arr(o, "wavelengths_nm");
        auto ls = o.find("log_sensitivity");
        if (wl.empty() || ls == o.end() || !ls->second.IsObject()) {
            PUNKRAY_WARN("hdPunkRay: %s: %s has no wavelengths_nm / log_sensitivity", who, p.c_str());
            return {};
        }
        const std::vector<double> r = arr(ls->second.GetJsObject(), "r"),
                                  g = arr(ls->second.GetJsObject(), "g"),
                                  b = arr(ls->second.GetJsObject(), "b");
        if (r.size() != wl.size() || g.size() != wl.size() || b.size() != wl.size()) {
            PUNKRAY_WARN("hdPunkRay: %s: %s: sensitivity arrays don't match wavelengths_nm", who,
                    p.c_str());
            return {};
        }
        double cct = 5500;
        if (auto ri = o.find("reference_illuminant"); ri != o.end() && ri->second.IsObject()) {
            auto c = ri->second.GetJsObject().find("cct");
            if (c != ri->second.GetJsObject().end())
                cct = c->second.IsReal() ? c->second.GetReal() : double(c->second.GetInt());
        }
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << " \"string sensor\" \"punkrayfilm\" \"float punkrayfilmilluminant\" " << cct
           << " \"float punkrayfilmsensitivity\" [";
        for (size_t i = 0; i < wl.size(); ++i) {
            const double lens = uvCut > 0 ? 0.5 + 0.5 * std::erf((wl[i] - uvCut) / 8.0) : 1.0;
            os << " " << wl[i] << " " << lens * std::pow(10.0, r[i]) << " "
               << lens * std::pow(10.0, g[i]) << " " << lens * std::pow(10.0, b[i]);
        }
        os << " ]";
        return os.str();
    }
    PUNKRAY_WARN("hdPunkRay: %s: film stock \"%s\" not found (a .json path, or a name in "
            "$PUNKRAY_FILM_DIR or data/film next to the plugin)", who, stock.c_str());
    return {};
}

std::string HdPunkRayCamera::GetLensFile() const
{
    std::lock_guard<std::mutex> l(_mutex);
    return _lensFile;
}

std::string HdPunkRayCamera::GetApertureShape() const
{
    std::lock_guard<std::mutex> l(_mutex);
    return _aperture;
}

HdTimeSampleArray<GfMatrix4d, 4> HdPunkRayCamera::GetTransformSamples() const
{
    std::lock_guard<std::mutex> l(_mutex);
    return _xform;
}

PXR_NAMESPACE_CLOSE_SCOPE
