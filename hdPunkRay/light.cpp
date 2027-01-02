// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
//
// UsdLux lights -> pbrt-v4 lights. Area lights (sphere, rect, disk, cylinder)
// become emissive shapes with a black diffuse material; distant -> "distant";
// dome -> "infinite" (lat-long textures are converted to pbrt's equal-area
// square layout with imgtool).
#include "hdPunkRay.h"
#include "env.h"

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/base/gf/math.h"
#include "pxr/base/gf/vec3d.h"
#include "pxr/base/gf/color.h"
#include "pxr/base/gf/colorSpace.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/tf/pathUtils.h"

#include <cmath>

PXR_NAMESPACE_OPEN_SCOPE

// PERFPLAN P2: .tx, TIFF and .rat light images through Houdini's image library
// (HdPunkRayRenderDelegate::GetConvertedImage); others as they are.
static std::string _ReadableImage(HdPunkRayRenderDelegate *d, const std::string &file)
{
    const std::string ext = TfStringToLower(TfGetExtension(file));
    if (!d || !(ext == "tx" || ext == "tif" || ext == "tiff" || ext == "rat"))
        return file;
    const std::string c = d->GetConvertedImage(file);
    return c.empty() ? file : c;
}

namespace {

template <typename T>
T _Get(HdSceneDelegate *sd, SdfPath const &id, TfToken const &name, T def)
{
    VtValue v = sd->GetLightParamValue(id, name);
    if (v.IsHolding<T>())
        return v.UncheckedGet<T>();
    if constexpr (std::is_same_v<T, float>) {
        if (v.IsHolding<double>()) return (float)v.UncheckedGet<double>();
        if (v.IsHolding<int>()) return (float)v.UncheckedGet<int>();
    }
    if constexpr (std::is_same_v<T, TfToken>) {
        if (v.IsHolding<std::string>()) return TfToken(v.UncheckedGet<std::string>());
    }
    return def;
}

// pbrt's spectrum for a band light (pbrt:spectrum "band"): a Gaussian of the
// given center and FWHM in nanometers, on pbrt's 360-1100 nm range.
std::string _BandSpectrum(float center, float fwhm)
{
    const float sigma = std::max(fwhm, 1.f) / 2.35482f;
    const float lo = std::max(360.f, center - 4 * sigma), hi = std::min(1100.f, center + 4 * sigma);
    std::ostringstream os;
    os << "[";
    const float step = std::max(0.5f, std::min(5.f, sigma / 4));
    if (lo > 360.f)
        os << " " << lo - step << " 0";
    for (float l = lo; l <= hi + 1e-3f; l += step)
        os << " " << l << " " << std::exp(-(l - center) * (l - center) / (2 * sigma * sigma));
    if (hi < 1100.f)
        os << " " << hi + step << " 0";
    os << " ]";
    return os.str();
}

// Color of a black body in linear Rec.709 (converted to the working space by
// the caller), normalized to luminance 1, as USD's UsdLuxBlackbodyTemperatureAsRgb and its
// reference renderer (Typhoon) compute it.
GfVec3f _Blackbody(float kelvin)
{
    static const GfColorSpace rec709(GfColorSpaceNames->LinearRec709);
    GfColor c(rec709);
    c.SetFromPlanckianLocus(kelvin, 1.0f);
    const GfVec3f rgb = c.GetRGB();
    const float lum = GfDot(rgb, GfVec3f(0.2126f, 0.7152f, 0.0722f));
    return lum > 0.f ? rgb / lum : GfVec3f(1.f);
}

// Luminance (cd/m2) of a black body: 683 lm/W times Planck's law weighted with
// the CIE 1931 y curve (5 nm steps, within 1e-4 of 1 nm).
double _BlackbodyLuminance(double kelvin)
{
    static const double y[] = {  // 360 to 830 nm
        3.917e-06, 6.965e-06, 1.239e-05, 2.202e-05, 3.9e-05, 6.4e-05, 0.00012, 0.000217,
        0.000396, 0.00064, 0.00121, 0.00218, 0.004, 0.0073, 0.0116, 0.01684, 0.023, 0.0298,
        0.038, 0.048, 0.06, 0.0739, 0.09098, 0.1126, 0.13902, 0.1693, 0.20802, 0.2586,
        0.323, 0.4073, 0.503, 0.6082, 0.71, 0.7932, 0.862, 0.91485, 0.954, 0.9803, 0.99495,
        1., 0.995, 0.9786, 0.952, 0.9154, 0.87, 0.8163, 0.757, 0.6949, 0.631, 0.5668,
        0.503, 0.4412, 0.381, 0.321, 0.265, 0.217, 0.175, 0.1382, 0.107, 0.0816, 0.061,
        0.04458, 0.032, 0.0232, 0.017, 0.01192, 0.00821, 0.005723, 0.004102, 0.002929,
        0.002091, 0.001484, 0.001047, 0.00074, 0.00052, 0.0003611, 0.0002492, 0.0001719,
        0.00012, 8.48e-05, 6e-05, 4.24e-05, 3e-05, 2.12e-05, 1.499e-05, 1.06e-05,
        7.4657e-06, 5.2578e-06, 3.7029e-06, 2.6078e-06, 1.8366e-06, 1.2934e-06, 9.1093e-07,
        6.4153e-07, 4.5181e-07,
    };
    const double step = 5e-9;
    double sum = 0, l = 360e-9;
    for (double v : y) {
        sum += v * 1.191042972e-16 / (std::pow(l, 5) * std::expm1(1.438776877e-2 / (l * kelvin)));
        l += step;
    }
    return 683.002 * sum * step;
}

// Area scale factor of the light's transform in its local XY plane / overall.
double _ScaleXY(const GfMatrix4d &m)
{
    GfVec3d x = m.TransformDir(GfVec3d(1, 0, 0)), y = m.TransformDir(GfVec3d(0, 1, 0));
    return GfCross(x, y).GetLength();
}

double _ScaleUniform2(const GfMatrix4d &m)
{
    GfVec3d x = m.TransformDir(GfVec3d(1, 0, 0)), y = m.TransformDir(GfVec3d(0, 1, 0)),
            z = m.TransformDir(GfVec3d(0, 0, 1));
    double s = (x.GetLength() + y.GetLength() + z.GetLength()) / 3.0;
    return s * s;
}

}  // namespace

HdPunkRayLight::HdPunkRayLight(SdfPath const &id, TfToken const &lightType,
                         HdPunkRayRenderDelegate *delegate)
    : HdLight(id), _delegate(delegate), _type(lightType)
{
    _delegate->Register(this);
}

HdPunkRayLight::~HdPunkRayLight()
{
    _delegate->CountOwnBlur(-(_ownBlur > 0));
    _delegate->Unregister(this);
}

void HdPunkRayLight::Finalize(HdRenderParam *renderParam)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
}

void HdPunkRayLight::Write(std::ostream &os) const
{
    std::lock_guard<std::mutex> l(_mutex);
    if (_body.empty())
        return;
    const std::string id = GetId().GetString();
    os << "# light " << id << "\n";
    // pbrt's environment frame is +Z up with phi = atan2(y, x); USD's dome
    // is +Y up with the lat-long image's center toward +Z and u growing
    // toward -X (OpenEXR convention). d_usd = (p.y, p.z, -p.x).
    const bool dome = IsDome();
    static const GfMatrix4d domeFrame(0, 0, -1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1);

    // Motion blur: the transform at times of the shutter, as the geometry's.
    std::vector<float> times;
    std::vector<GfMatrix4d> keys;
    const int n = _ownXformSamples >= 0
                      ? std::min(int(_ownXformSamples + 0.5f), 64)
                      : std::max(2, _delegate->GetSetting<int>(HdPunkRaySettingsTokens->xformSamples, 2));
    if (n > 1 && _xform.count > 1 && (_ownBlur < 0 ? _delegate->GetBlurDefault() : _ownBlur > 0)) {
        times = HdPunkRay_ShutterTimes(_delegate->GetShutter(), n);
        for (float t : times)
            keys.push_back((dome ? domeFrame : GfMatrix4d(1)) * HdPunkRay_XformAt(_xform, t));
    }
    if (!HdPunkRay_Moving(keys)) {
        os << "AttributeBegin\n  Transform " << HdPunkRay_Matrix(_xf) << "\n"
           << (dome ? "  ConcatTransform [0 0 -1 0 1 0 0 0 0 1 0 0 0 0 0 1]\n" : "") << _body
           << "\nAttributeEnd\n";
    } else if (_area) {
        // As moving emitters: an object with one instance, which the light follows.
        const std::string name = HdPunkRay_Quote("punkray_lamp_" + id);
        std::string motionAttr;
        const std::string xform = HdPunkRay_MotionTransform(keys, times, &motionAttr);
        os << "ObjectBegin " << name << "\n  Identity\n" << _body << "\nObjectEnd\nAttributeBegin "
           << (motionAttr.empty() ? xform : motionAttr) << " ObjectInstance " << name
           << " AttributeEnd\n";
    } else {
        os << "AttributeBegin\n" << _body << " " << HdPunkRay_MotionKeys(keys, times)
           << "\nAttributeEnd\n";
    }
}

void HdPunkRayLight::Sync(HdSceneDelegate *sd, HdRenderParam *renderParam, HdDirtyBits *dirtyBits)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    SdfPath const &id = GetId();
    *dirtyBits = Clean;

    std::ostringstream os;
    // Skip the built-in "simple lights" HdxTaskController adds (camera
    // headlight with RenderMan-scale intensity 15000).
    const bool builtin =
        TfStringContains(sd->GetLightParamValue(id, HdLightTokens->params).GetTypeName(),
                         "GlfSimpleLight");
    if (builtin || !sd->GetVisible(id)) {
        std::lock_guard<std::mutex> l(_mutex);
        _body.clear();
        return;
    }

    const GfMatrix4d xf = sd->GetTransform(id);
    HdTimeSampleArray<GfMatrix4d, 4> samples;
    HdPunkRay_SampleXform(
        [&](float a, float b, HdTimeSampleArray<GfMatrix4d, 4> *sa) {
            sd->SampleTransform(id, a, b, sa);
        },
        &samples);
    // Its own motion blur, as objects have (-1: as the render settings say).
    const VtValue blurValue = sd->GetLightParamValue(id, TfToken("pbrt:motionBlur"));
    const float ownBlur = blurValue.IsEmpty() ? -1.f
                          : blurValue.IsHolding<bool>()
                              ? float(blurValue.UncheckedGet<bool>())
                              : float(_Get<int>(sd, id, TfToken("pbrt:motionBlur"), -1));
    const float ownSamples = _Get<float>(sd, id, TfToken("pbrt:xformSamples"), -1.f);
    const HdPunkRayWorkingSpace ws = _delegate->GetWorkingSpace();
    float intensity = _Get<float>(sd, id, HdLightTokens->intensity, 1.f);
    float exposure = _Get<float>(sd, id, HdLightTokens->exposure, 0.f);
    GfVec3f color = _Get<GfVec3f>(sd, id, HdLightTokens->color, GfVec3f(1));
    const bool colorTemperature =
        _Get<bool>(sd, id, HdLightTokens->enableColorTemperature, false);
    const float kelvin = _Get<float>(sd, id, HdLightTokens->colorTemperature, 6500.f);
    // Image lights (rect light texture, dome texture) stay RGB.
    bool textured = false;
    if (_type == HdPrimTypeTokens->rectLight || _type == HdPrimTypeTokens->domeLight) {
        VtValue tv = sd->GetLightParamValue(id, HdLightTokens->textureFile);
        textured = tv.IsHolding<SdfAssetPath>() && !tv.UncheckedGet<SdfAssetPath>().GetAssetPath().empty();
    }
    bool normalize = _Get<bool>(sd, id, HdLightTokens->normalize, false);
    float scale = intensity * std::exp2(exposure);
    // pbrt:spectrum:
    // - "auto" (default): "blackbody" when inputs:enableColorTemperature is on,
    //   else "rgb". Image lights stay RGB.
    // - "rgb": color (and a color temperature as an RGB on the Planckian locus,
    //   computed in Rec.709 and converted, as USD's reference renderer and Karma).
    // - "blackbody": pbrt's spectral black body at inputs:colorTemperature
    //   (luminance as a white light, infrared included) times color as a
    //   spectral filter (pbrt patch 84's punkrayspectrumtint). A real tungsten
    //   or daylight spectrum, which matters for the film and camera sensors:
    //   an RGB light only matches it for the CIE observer.
    // - "band": a Gaussian at pbrt:wavelength with FWHM pbrt:bandwidth (nm),
    //   carrying the radiant power of a white light of the same intensity (it
    //   can be invisible infrared or ultraviolet); ignores color.
    TfToken spectrumMode = _Get<TfToken>(sd, id, TfToken("pbrt:spectrum"), TfToken("auto"));
    if (spectrumMode == "auto")
        spectrumMode = TfToken(colorTemperature && !textured ? "blackbody" : "rgb");
    if (textured && spectrumMode != "rgb") {
        PUNKRAY_WARN("hdPunkRay: %s: pbrt:spectrum \"%s\" isn't available on an image light (RGB used)",
                     id.GetText(), spectrumMode.GetText());
        spectrumMode = TfToken("rgb");
    }
    const bool bandLight = spectrumMode == "band", blackbodyLight = spectrumMode == "blackbody";
    if (!bandLight && !blackbodyLight && spectrumMode != "rgb")
        PUNKRAY_WARN("hdPunkRay: %s: pbrt:spectrum \"%s\" unknown (auto, rgb, blackbody, band)",
                     id.GetText(), spectrumMode.GetText());
    // pbrt:realBrightness: a light with a color temperature is as bright as a
    // black body that hot (cd/m2), times intensity, exposure and color. That is
    // the surface's brightness whatever its size, so normalize doesn't apply.
    if (_Get<bool>(sd, id, TfToken("pbrt:realBrightness"), false) &&
        (blackbodyLight || (colorTemperature && !bandLight))) {
        scale *= float(_BlackbodyLuminance(GfClamp(kelvin, 500.f, 50000.f)));
        normalize = false;
    }
    // The spectral filter of a black body (its color); the RGB path multiplies
    // the color temperature in instead.
    const GfVec3f tint = blackbodyLight ? color : GfVec3f(1);
    if (bandLight || blackbodyLight)
        color = GfVec3f(1);
    else if (colorTemperature)
        // The color is in the working space; a color temperature is computed
        // in Rec.709 and converted (Karma does the same under an ACES config).
        color = GfCompMult(color, ws.FromRec709(_Blackbody(kelvin)));
    // A light's emission parameter (L or I) for the color times scale v.
    auto emit = [&](const char *name, GfVec3f const &v) {
        std::ostringstream e;
        if (bandLight)
            e << " \"spectrum " << name << "\" "
              << _BandSpectrum(_Get<float>(sd, id, TfToken("pbrt:wavelength"), 850.f),
                               _Get<float>(sd, id, TfToken("pbrt:bandwidth"), 40.f))
              << " \"bool punkraypowernormalize\" true \"float scale\" " << v[0];
        else if (blackbodyLight) {
            e << " \"blackbody " << name << "\" " << kelvin << " \"float scale\" " << v[0];
            if (tint != GfVec3f(1))
                e << " \"rgb punkrayspectrumtint\" " << HdPunkRay_Rgb(tint);
        } else
            e << " \"rgb " << name << "\" " << HdPunkRay_Rgb(v);
        return e.str();
    };
    GfVec3f L = color * scale;

    // Light shaping (UsdLuxShapingAPI), written only for authored values: pbrt
    // patch 8 multiplies the emission of area and point lights by it.
    std::ostringstream sh;
    {
        auto has = [&](TfToken const &t) {
            return !sd->GetLightParamValue(id, t).IsEmpty();
        };
        if (has(HdLightTokens->shapingFocus)) {
            const float focus = _Get<float>(sd, id, HdLightTokens->shapingFocus, 0.f);
            if (focus > 0) {
                sh << " \"float shapingfocus\" " << focus;
                const GfVec3f tint =
                    _Get<GfVec3f>(sd, id, HdLightTokens->shapingFocusTint, GfVec3f(0));
                if (tint != GfVec3f(0))
                    sh << " \"rgb shapingfocustint\" " << HdPunkRay_Rgb(tint);
            }
        }
        if (has(HdLightTokens->shapingConeAngle)) {
            const float angle = _Get<float>(sd, id, HdLightTokens->shapingConeAngle, 180.f);
            if (angle < 180.f) {
                sh << " \"float shapingconeangle\" " << angle;
                const float soft =
                    _Get<float>(sd, id, HdLightTokens->shapingConeSoftness, 0.f);
                if (soft > 0)
                    sh << " \"float shapingconesoftness\" " << soft;
            }
        }
        VtValue iv = sd->GetLightParamValue(id, HdLightTokens->shapingIesFile);
        if (iv.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath &a = iv.UncheckedGet<SdfAssetPath>();
            const std::string ies =
                a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
            if (!ies.empty()) {
                const std::string table = _delegate->GetIESTable(
                    ies, _Get<float>(sd, id, HdLightTokens->shapingIesAngleScale, 0.f),
                    _Get<bool>(sd, id, HdLightTokens->shapingIesNormalize, false));
                if (!table.empty())
                    sh << " \"string shapingies\" " << HdPunkRay_Quote(table);
            }
        }
    }
    std::ostringstream lk;
    // Light linking (pbrt patch 9): the light-/shadow-link collections, as
    // bits the geometry's "punkraylinks" refer to. Empty: the default (all).
    {
        auto collection = [&](TfToken const &t) {
            VtValue v = sd->GetLightParamValue(id, t);
            return v.IsHolding<TfToken>() ? v.UncheckedGet<TfToken>() : TfToken();
        };
        if (HdPunkRay_HasEnv("DEBUG"))
            fprintf(stderr, "hdPunkRay light %s: lightLink %s (%s) shadowLink %s (%s)\n", id.GetText(),
                    collection(HdTokens->lightLink).GetText(),
                    sd->GetLightParamValue(id, HdTokens->lightLink).GetTypeName().c_str(),
                    collection(HdTokens->shadowLink).GetText(),
                    sd->GetLightParamValue(id, HdTokens->shadowLink).GetTypeName().c_str());
        const int lb = _delegate->LinkBit(collection(HdTokens->lightLink));
        const int sb = _delegate->LinkBit(collection(HdTokens->shadowLink));
        _lightLink = lb;
        if (lb >= 0)
            lk << " \"integer punkraylightlink\" " << lb;
        if (sb >= 0)
            lk << " \"integer punkrayshadowlink\" " << sb;
    }
    // PERFPLAN P11: the light group for light-group AOVs: pbrt:lightGroup, or
    // Karma's LPE tag (karma:light:lpetag, which Karma's C.*<L.'tag'> selects).
    {
        auto str = [&](const char *name) {
            VtValue v = sd->GetLightParamValue(id, TfToken(name));
            if (v.IsHolding<std::string>())
                return v.UncheckedGet<std::string>();
            if (v.IsHolding<TfToken>())
                return v.UncheckedGet<TfToken>().GetString();
            return std::string();
        };
        std::string group = str("pbrt:lightGroup");
        if (group.empty())
            group = str("karma:light:lpetag");
        if (!group.empty())
            lk << " \"string punkraylightgroup\" " << HdPunkRay_Quote(group);
    }
    const std::string links = lk.str();
    const std::string shaping = sh.str() + links;

    bool area = false;
    // Area lights: the emitting shape has pbrt's "interface" material, so it
    // emits but doesn't block or shadow anything, and camera rays only see it
    // with visibleInPrimaryRay (as in USD's reference renderer, Typhoon).
    const bool cameraVisible =
        _Get<bool>(sd, id, TfToken("visibleInPrimaryRay"), false);
    // A rect light's texture (inputs:texture:file) is the emission image,
    // tinted by color.
    std::string emissionImage, emissionColorSpace;
    if (_type == HdPrimTypeTokens->rectLight) {
        VtValue tv = sd->GetLightParamValue(id, HdLightTokens->textureFile);
        if (tv.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath &a = tv.UncheckedGet<SdfAssetPath>();
            emissionImage = a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
            if (TfStringStartsWith(emissionImage, "op:")) {  // Houdini COP node
                emissionImage = _delegate->GetHoudiniImage(emissionImage);
                emissionColorSpace = ws.pbrtName;  // COPs hold working-space values
            } else
                emissionImage = _ReadableImage(_delegate, emissionImage);
        }
    }
    auto areaHeader = [&](double surface) {
        area = true;
        float s = scale;
        if (normalize && surface > 0)
            s /= float(surface);
        os << "  Material \"interface\"\n  AreaLightSource \"diffuse\"";
        if (!emissionImage.empty())
            os << " \"string filename\" " << HdPunkRay_Quote(emissionImage)
               << (emissionColorSpace.empty()
                       ? std::string()
                       : " \"string colorspace\" " + HdPunkRay_Quote(emissionColorSpace))
               << " \"float scale\" " << s << " \"rgb punkraytint\" " << HdPunkRay_Rgb(color);
        else
            os << emit("L", color * s);
        if (!cameraVisible)
            os << " \"bool punkraycamera\" false";
        // The cylinder is written rotated (pbrt's runs along z, USD's along x):
        // map its light frame back to USD's for the shaping.
        if (_type == HdPrimTypeTokens->cylinderLight && !sh.str().empty())
            os << " \"float shapingframe\" [0 0 1 0 1 0 -1 0 0]";
        os << shaping << "\n";
    };

    if (_type == HdPrimTypeTokens->distantLight) {
        os << "  LightSource \"distant\" \"point3 from\" [0 0 0] \"point3 to\" [0 0 -1]";
        // USD: L is the radiance (nits) of a disc of angular diameter
        // `angle`; normalize divides it by pi sin^2(half angle) (or
        // (2 - sin^2) pi beyond a hemisphere), so intensity becomes the
        // illuminance in lux. pbrt patch 10 gives the light that cone.
        const float angle = std::min(std::max(_Get<float>(sd, id, HdLightTokens->angle, 0.53f),
                                              0.f), 360.f);
        const double thetaMax = std::min(0.5 * angle * M_PI / 180.0, M_PI);
        GfVec3f Ld = L;
        if (normalize && thetaMax > 0) {
            const double s2 = std::pow(std::sin(thetaMax), 2);
            Ld /= float(thetaMax <= M_PI / 2 ? s2 * M_PI : (2 - s2) * M_PI);
        }
        os << emit("L", Ld);
        if (angle > 0)
            os << " \"float punkrayangle\" " << angle;
        os << links;
    } else if (_type == HdPrimTypeTokens->sphereLight) {
        float r = _Get<float>(sd, id, HdLightTokens->radius, 0.5f);
        bool point = _Get<bool>(sd, id, TfToken("treatAsPoint"), false) || r <= 0;
        if (point) {
            // Point light intensity from a sphere of radius r (or a unit point).
            float rr = r > 0 ? r : 1.f;
            // Same power as the sphere: intensity = luminance * pi r^2, and
            // with normalize the luminance is divided by the area 4 pi r^2.
            GfVec3f I = normalize ? L / 4.f : L * float(M_PI * rr * rr);
            os << "  LightSource \"point\"" << emit("I", I) << shaping;
        } else {
            areaHeader(4 * M_PI * r * r * _ScaleUniform2(xf));
            os << "  Shape \"sphere\" \"float radius\" " << r;
        }
    } else if (_type == HdPrimTypeTokens->rectLight) {
        float w = _Get<float>(sd, id, HdLightTokens->width, 1.f) * 0.5f;
        float h = _Get<float>(sd, id, HdLightTokens->height, 1.f) * 0.5f;
        areaHeader(4 * w * h * _ScaleXY(xf));
        // Emits toward -Z: the normals point that way.
        os << "  Shape \"trianglemesh\" \"point3 P\" [" << -w << " " << -h << " 0 " << w << " "
           << -h << " 0 " << w << " " << h << " 0 " << -w << " " << h << " 0]"
           << " \"integer indices\" [0 1 2 0 2 3] \"normal N\" [0 0 -1 0 0 -1 0 0 -1 0 0 -1]"
           // u runs from +x to -x, v from -y to +y (pbrt flips v on lookup):
           // the texture orientation of USD's reference renderer.
           << " \"point2 uv\" [1 0 0 0 0 1 1 1]";
    } else if (_type == HdPrimTypeTokens->diskLight) {
        float r = _Get<float>(sd, id, HdLightTokens->radius, 0.5f);
        areaHeader(M_PI * r * r * _ScaleXY(xf));
        os << "  ReverseOrientation\n  Shape \"disk\" \"float radius\" " << r;
    } else if (_type == HdPrimTypeTokens->cylinderLight) {
        float r = _Get<float>(sd, id, HdLightTokens->radius, 0.5f);
        float len = _Get<float>(sd, id, HdLightTokens->length, 1.f);
        areaHeader(2 * M_PI * r * len * _ScaleUniform2(xf));
        os << "  Rotate 90 0 1 0\n  Shape \"cylinder\" \"float radius\" " << r
           << " \"float zmin\" " << -0.5f * len << " \"float zmax\" " << 0.5f * len;
    } else if (_type == HdPrimTypeTokens->domeLight) {
        std::string tex;
        VtValue tv = sd->GetLightParamValue(id, HdLightTokens->textureFile);
        if (tv.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath &a = tv.UncheckedGet<SdfAssetPath>();
            tex = a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
        }
        std::string eq = tex.empty()                     ? std::string()
                         : TfStringStartsWith(tex, "op:") ? _delegate->GetHoudiniEquiArea(tex)
                                                          : _delegate->GetEquiAreaTexture(
                                                                _ReadableImage(_delegate, tex));
        // A dome the camera doesn't see (visibleInPrimaryRay false, or Karma's
        // Render Light Geometry off): it lights the scene, camera rays that
        // leave the scene are black, and the image's alpha is the coverage.
        bool domeVisible = _Get<bool>(sd, id, TfToken("visibleInPrimaryRay"), true);
        {
            const VtValue v = sd->GetLightParamValue(id, TfToken("karma:light:renderlightgeo"));
            if ((v.IsHolding<bool>() && !v.UncheckedGet<bool>()) ||
                (v.IsHolding<int>() && v.UncheckedGet<int>() == 0))
                domeVisible = false;
        }
        const std::string hidden = domeVisible ? "" : " \"bool punkraycamera\" false";
        if (!eq.empty()) {
            const float lum = ws.Luminance(color);
            os << "  LightSource \"infinite\" \"string filename\" " << HdPunkRay_Quote(eq);
            if (TfStringStartsWith(tex, "op:"))  // COPs hold working-space values
                os << " \"string colorspace\" " << HdPunkRay_Quote(ws.pbrtName);
            os << " \"float scale\" " << scale * lum << links << hidden;
        } else {
            if (!tex.empty())
                PUNKRAY_WARN("hdPunkRay: could not use dome texture %s", tex.c_str());
            os << "  LightSource \"infinite\"" << emit("L", L) << links << hidden;
        }
    } else {
        os << "# unsupported light type " << _type.GetString();
    }

    std::lock_guard<std::mutex> l(_mutex);
    _body = os.str();
    _area = area;
    _xf = xf;
    _xform = samples;
    _delegate->CountOwnBlur((ownBlur > 0) - (_ownBlur > 0));
    _ownBlur = ownBlur;
    _ownXformSamples = ownSamples;
}

PXR_NAMESPACE_CLOSE_SCOPE
