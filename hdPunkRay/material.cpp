// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
//
// Maps UsdPreviewSurface, MaterialX standard_surface and OpenPBR networks to
// pbrt-v4 materials. pbrt has no "uber" material, so the mapping picks one:
//   metallic >= 0.5          -> conductor (reflectance = base color)
//   transmission >= 0.5      -> dielectric (eta = ior)
//   no specular lobe         -> diffuse (specular weight/color 0, or ior 1)
//   otherwise                -> punkraylayered (pbrt patch 12: GGX dielectric
//                               specular over diffuse, MaterialX-style layering)
// Base color and roughness can come from image textures (UsdUVTexture,
// MaterialX image/tiledimage). Opacity becomes the shape's alpha (cut-out).
#include "hdPunkRay.h"
#include "env.h"
#include <filesystem>
#include <regex>
#include <sstream>
#include <fstream>

#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/tf/pathUtils.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

PXR_NAMESPACE_OPEN_SCOPE

HdPunkRayMaterialDesc HdPunkRay_DefaultMaterial()
{
    HdPunkRayMaterialDesc d;
    d.type = "diffuse";
    d.baseColorFromPrimvar = true;
    return d;
}

// UDIM and UVTILE sets (pbrt reads them: 1001 + u + 10 v, Houdini's %(UDIM)d, Mari's
// u<u+1>_v<v+1>): the token in the file name, and the tiles on disk.
const char *HdPunkRay_TileToken(const std::string &path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    for (const char *t : {"<UDIM>", "%(UDIM)d", "<UVTILE>"})
        if (name.find(t) != std::string::npos)
            return t;
    return nullptr;
}

std::vector<std::pair<std::string, std::string>> HdPunkRay_ListTiles(const std::string &pattern)
{
    std::vector<std::pair<std::string, std::string>> tiles;
    const char *token = HdPunkRay_TileToken(pattern);
    if (!token)
        return tiles;
    const std::filesystem::path p(pattern);
    const std::string name = p.filename().string();
    const size_t at = name.find(token);
    const std::string pre = name.substr(0, at), post = name.substr(at + strlen(token));
    const bool uvtile = std::string(token) == "<UVTILE>";
    std::error_code ec;
    const std::filesystem::path dir = p.parent_path().empty() ? "." : p.parent_path();
    for (const auto &e : std::filesystem::directory_iterator(dir, ec)) {
        const std::string f = e.path().filename().string();
        if (f.size() <= pre.size() + post.size() || f.compare(0, pre.size(), pre) != 0 ||
            f.compare(f.size() - post.size(), post.size(), post) != 0)
            continue;
        const std::string mid = f.substr(pre.size(), f.size() - pre.size() - post.size());
        const bool ok =
            uvtile ? (mid.size() >= 4 && mid[0] == 'u' && mid.find("_v") != std::string::npos)
                   : (mid.size() == 4 && std::all_of(mid.begin(), mid.end(), ::isdigit));
        if (ok)
            tiles.emplace_back(mid, (dir / f).string());
    }
    std::sort(tiles.begin(), tiles.end());
    return tiles;
}

const char *const HdPunkRay_DisplayColorTexture = "punkray_displayColor";

// GPUPLAN L9.2: a measured reflectance CSV (wavelength_nm,reflectance; '#'
// comments, an optional header row) as pbrt's inline spectrum, clamped to [0, 1].
static std::string _SpectrumParam(const std::string &path)
{
    std::ifstream in(path);
    if (!in) {
        PUNKRAY_WARN("hdPunkRay: pbrt:reflectanceSpectrum %s: can't read; using the base colour",
                path.c_str());
        return {};
    }
    std::ostringstream os;
    os.imbue(std::locale::classic());
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        line = line.substr(0, line.find('#'));
        for (char &c : line)
            if (c == ',' || c == ';' || c == '\t')
                c = ' ';
        std::istringstream is(line);
        is.imbue(std::locale::classic());
        double l, v;
        if (!(is >> l >> v))
            continue;
        os << " " << l << " " << std::min(std::max(v, 0.0), 1.0);
        ++n;
    }
    if (n < 2) {
        PUNKRAY_WARN("hdPunkRay: pbrt:reflectanceSpectrum %s: no wavelength_nm,reflectance rows",
                path.c_str());
        return {};
    }
    return " \"spectrum reflectance\" [" + os.str() + " ]";
}

std::string HdPunkRay_MaterialLine(const HdPunkRayMaterialDesc &m, const GfVec3f *displayColor,
                                float irReflectance, const std::string &displayColorTexture,
                                const std::string &reflectanceSpectrum)
{
    std::ostringstream os;
    os << "Material " << HdPunkRay_Quote(m.type);
    const std::string &specFile =
        !reflectanceSpectrum.empty() ? reflectanceSpectrum : m.reflectanceSpectrum;
    const std::string spec = (m.type != "dielectric" && m.writeReflectance && !specFile.empty() &&
                              m.baseColorTexture.empty())
                                 ? _SpectrumParam(specFile)
                                 : std::string();
    if (!spec.empty())
        os << spec;
    else if (m.type != "dielectric" && m.writeReflectance) {
        if (!m.baseColorTexture.empty())
            os << " \"texture reflectance\" " << HdPunkRay_Quote(m.baseColorTexture);
        else if (m.baseColorFromPrimvar && !displayColorTexture.empty())
            os << " \"texture reflectance\" " << HdPunkRay_Quote(displayColorTexture);
        else {
            GfVec3f c = (m.baseColorFromPrimvar && displayColor) ? *displayColor : m.baseColor;
            for (int i = 0; i < 3; ++i)
                c[i] = std::min(std::max(c[i], 0.f), 1.f);
            os << " \"rgb reflectance\" " << HdPunkRay_Rgb(c);
        }
    }
    os << m.otherParams;
    // Infrared reflectance (pbrt patch 38) on the diffuse base.
    const float ir = irReflectance >= 0 ? irReflectance : m.irReflectance;
    if (ir >= 0 && m.writeReflectance && (m.type == "diffuse" || m.type == "punkraylayered"))
        os << " \"float punkrayir\" " << std::min(ir, 1.f) << " \"float punkrayiredge\" "
           << m.irEdge;
    os << "\n";
    return os.str();
}

namespace {

struct _Net {
    const HdMaterialNetwork2 &net;

    const HdMaterialNode2 *Node(const SdfPath &p) const {
        auto it = net.nodes.find(p);
        return it == net.nodes.end() ? nullptr : &it->second;
    }
    // The node connected to input `name` of `node`, if any.
    const HdMaterialNode2 *Upstream(const HdMaterialNode2 &node, const TfToken &name,
                                    TfToken *output = nullptr, SdfPath *path = nullptr) const {
        auto it = node.inputConnections.find(name);
        if (it == node.inputConnections.end() || it->second.empty())
            return nullptr;
        if (output)
            *output = it->second[0].upstreamOutputName;
        if (path)
            *path = it->second[0].upstreamNode;
        return Node(it->second[0].upstreamNode);
    }
};

VtValue _Param(const HdMaterialNode2 &n, const char *name)
{
    auto it = n.parameters.find(TfToken(name));
    return it == n.parameters.end() ? VtValue() : it->second;
}

float _Float(const HdMaterialNode2 &n, const char *name, float def)
{
    VtValue v = _Param(n, name);
    if (v.IsHolding<float>()) return v.UncheckedGet<float>();
    if (v.IsHolding<double>()) return (float)v.UncheckedGet<double>();
    if (v.IsHolding<int>()) return (float)v.UncheckedGet<int>();
    if (v.IsHolding<bool>()) return v.UncheckedGet<bool>() ? 1.f : 0.f;
    if (v.IsHolding<GfVec3f>()) {
        GfVec3f c = v.UncheckedGet<GfVec3f>();
        return (c[0] + c[1] + c[2]) / 3.f;
    }
    return def;
}

GfVec3f _Color(const HdMaterialNode2 &n, const char *name, GfVec3f def)
{
    VtValue v = _Param(n, name);
    if (v.IsHolding<GfVec3f>()) return v.UncheckedGet<GfVec3f>();
    if (v.IsHolding<GfVec3d>()) return GfVec3f(v.UncheckedGet<GfVec3d>());
    if (v.IsHolding<GfVec4f>()) {
        GfVec4f c = v.UncheckedGet<GfVec4f>();
        return GfVec3f(c[0], c[1], c[2]);
    }
    if (v.IsHolding<float>()) return GfVec3f(v.UncheckedGet<float>());
    return def;
}

std::string _AssetPath(const VtValue &v)
{
    if (v.IsHolding<SdfAssetPath>()) {
        const SdfAssetPath &a = v.UncheckedGet<SdfAssetPath>();
        return a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
    }
    if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
    return {};
}

bool _IsTextureNode(const HdMaterialNode2 &n)
{
    const std::string &t = n.nodeTypeId.GetString();
    return t == "UsdUVTexture" || TfStringStartsWith(t, "ND_image_") ||
           TfStringStartsWith(t, "ND_tiledimage_") || TfStringStartsWith(t, "ND_gltf_image");
}

bool _IsPrimvarNode(const HdMaterialNode2 &n)
{
    const std::string &t = n.nodeTypeId.GetString();
    return TfStringStartsWith(t, "UsdPrimvarReader") ||
           TfStringStartsWith(t, "ND_geompropvalue") || TfStringStartsWith(t, "ND_geomcolor");
}

bool _IsBlackbodyNode(const HdMaterialNode2 &n)
{
    return TfStringStartsWith(n.nodeTypeId.GetString(), "ND_blackbody");
}

// A primvar reader's primvar name, width (from the node type) and default.
// UsdPrimvarReader_*: varname / fallback; ND_geompropvalue_*: geomprop /
// default; ND_geomcolor_*: displayColor.
void _PrimvarReader(const HdMaterialNode2 &n, std::string *name, int *width, GfVec4f *def)
{
    const std::string t = n.nodeTypeId.GetString();
    auto str = [&](const char *p) -> std::string {
        auto it = n.parameters.find(TfToken(p));
        if (it == n.parameters.end()) return {};
        if (it->second.IsHolding<TfToken>()) return it->second.UncheckedGet<TfToken>().GetString();
        if (it->second.IsHolding<std::string>()) return it->second.UncheckedGet<std::string>();
        return {};
    };
    const bool usd = TfStringStartsWith(t, "UsdPrimvarReader");
    *name = TfStringStartsWith(t, "ND_geomcolor") ? std::string("displayColor")
                                                  : str(usd ? "varname" : "geomprop");
    if (name->empty())
        *name = "displayColor";
    const std::string suffix = t.substr(t.rfind('_') + 1);
    *width = (suffix == "float2" || suffix == "vector2") ? 2
             : (suffix == "float4" || suffix == "color4" || suffix == "vector4") ? 4
             : (suffix == "float" || suffix == "int" || suffix == "integer" || suffix == "boolean")
                 ? 1
                 : 3;
    *def = GfVec4f(0.f);
    if (TfStringStartsWith(t, "ND_geomcolor"))
        *def = GfVec4f(0.18f, 0.18f, 0.18f, 1.f);
    auto it = n.parameters.find(TfToken(usd ? "fallback" : "default"));
    if (it != n.parameters.end()) {
        const VtValue &v = it->second;
        if (v.IsHolding<float>()) *def = GfVec4f(v.UncheckedGet<float>());
        else if (v.IsHolding<double>()) *def = GfVec4f(float(v.UncheckedGet<double>()));
        else if (v.IsHolding<int>()) *def = GfVec4f(float(v.UncheckedGet<int>()));
        else if (v.IsHolding<GfVec2f>()) { auto c = v.UncheckedGet<GfVec2f>(); *def = GfVec4f(c[0], c[1], 0, 0); }
        else if (v.IsHolding<GfVec3f>()) { auto c = v.UncheckedGet<GfVec3f>(); *def = GfVec4f(c[0], c[1], c[2], 0); }
        else if (v.IsHolding<GfVec4f>()) *def = v.UncheckedGet<GfVec4f>();
    }
    if (*width == 1)
        *def = GfVec4f((*def)[0]);
}

bool _TilesExist(const std::string &pattern)
{
    return HdPunkRay_TileToken(pattern) ? !HdPunkRay_ListTiles(pattern).empty()
                                        : std::filesystem::exists(pattern);
}

const char *_TileToken(const std::string &path) { return HdPunkRay_TileToken(path); }

bool _SupportedImage(const std::string &path)
{
    std::string ext = TfStringToLower(TfGetExtension(path));
    static const char *ok[] = {"exr", "png", "pfm", "hdr", "qoi", "jpg", "jpeg", "tga", "bmp"};
    // Other tokens (<attr:...>, ...) aren't.
    if (!_TileToken(path) && path.find('<') != std::string::npos)
        return false;
    for (const char *e : ok)
        if (ext == e)
            return true;
    return false;
}

}  // namespace

bool HdPunkRay_SupportedImage(const std::string &path) { return _SupportedImage(path); }

namespace {

// GPUPLAN L17: how an image node's texture coordinates reach the mesh's uv:
// (u, v) * scale + offset, or something else (a graph), and its wrap mode.
struct _UvMap {
    bool affine = true;
    GfVec2f scale{1.f}, offset{0.f};
    std::string wrap;  // pbrt's "wrap", empty: repeat
};

GfVec2f _Vec2(const HdMaterialNode2 &n, const char *name, GfVec2f def)
{
    VtValue v = _Param(n, name);
    if (v.IsHolding<GfVec2f>()) return v.UncheckedGet<GfVec2f>();
    if (v.IsHolding<GfVec2d>()) return GfVec2f(v.UncheckedGet<GfVec2d>());
    if (v.IsHolding<float>()) return GfVec2f(v.UncheckedGet<float>());
    return def;
}

_UvMap _ImageUvMap(const _Net &net, const HdMaterialNode2 &image)
{
    _UvMap m;
    const std::string &type = image.nodeTypeId.GetString();
    const bool usd = type == "UsdUVTexture";
    auto connected = [](const HdMaterialNode2 &n, std::initializer_list<const char *> names) {
        for (const char *i : names)
            if (n.inputConnections.count(TfToken(i)))
                return true;
        return false;
    };
    auto isUv = [](const HdMaterialNode2 *n) {  // the mesh's st (or nothing: the default)
        if (!n)
            return true;
        const std::string &t = n->nodeTypeId.GetString();
        if (TfStringStartsWith(t, "ND_texcoord"))
            return true;
        if (!_IsPrimvarNode(*n))
            return false;
        std::string name;
        int width;
        GfVec4f def;
        _PrimvarReader(*n, &name, &width, &def);
        return width == 2 && (name == "st" || name == "uv" || name == "UV0");
    };
    const HdMaterialNode2 *st = net.Upstream(image, TfToken(usd ? "st" : "texcoord"));
    if (st && st->nodeTypeId == TfToken("UsdTransform2d")) {
        if (connected(*st, {"scale", "rotation", "translation"}) || _Float(*st, "rotation", 0) != 0 ||
            !isUv(net.Upstream(*st, TfToken("in"))))
            m.affine = false;
        m.scale = _Vec2(*st, "scale", GfVec2f(1.f));
        m.offset = _Vec2(*st, "translation", GfVec2f(0.f));
    } else if (st && TfStringStartsWith(st->nodeTypeId.GetString(), "ND_place2d")) {
        const GfVec2f scale = _Vec2(*st, "scale", GfVec2f(1.f)), pivot = _Vec2(*st, "pivot", GfVec2f(0.f)),
                      offset = _Vec2(*st, "offset", GfVec2f(0.f));
        if (connected(*st, {"scale", "rotate", "offset", "pivot"}) || _Float(*st, "rotate", 0) != 0 ||
            _Float(*st, "operationorder", 0) != 0 || scale[0] == 0 || scale[1] == 0 ||
            !isUv(net.Upstream(*st, TfToken("texcoord"))))
            m.affine = false;
        else
            for (int k = 0; k < 2; ++k) {
                m.scale[k] = 1 / scale[k];
                m.offset[k] = pivot[k] - pivot[k] / scale[k] - offset[k];
            }
    } else if (!isUv(st))
        m.affine = false;
    if (TfStringStartsWith(type, "ND_tiledimage_")) {
        // ((uv * uvtiling - uvoffset) / realworldimagesize) * realworldtilesize
        // (uvtiling: in _Builder::Texture).
        if (connected(image, {"uvoffset", "realworldimagesize", "realworldtilesize"}) ||
            _Vec2(image, "uvoffset", GfVec2f(0.f)) != GfVec2f(0.f) ||
            _Vec2(image, "realworldimagesize", GfVec2f(1.f)) !=
                _Vec2(image, "realworldtilesize", GfVec2f(1.f)))
            m.affine = false;
    } else if (TfStringStartsWith(type, "ND_gltf_image")) {
        if (connected(image, {"scale", "rotate", "offset", "pivot"}) ||
            _Vec2(image, "scale", GfVec2f(1.f)) != GfVec2f(1.f) || _Float(image, "rotate", 0) != 0 ||
            _Vec2(image, "offset", GfVec2f(0.f)) != GfVec2f(0.f))
            m.affine = false;
    }
    // Wrap modes: pbrt has one for both axes, without mirror.
    auto mode = [&](const char *name) {
        VtValue v = _Param(image, name);
        return v.IsHolding<TfToken>()         ? v.UncheckedGet<TfToken>().GetString()
               : v.IsHolding<std::string>() ? v.UncheckedGet<std::string>()
                                              : std::string();
    };
    auto known = [](const std::string &w) {
        return w == "clamp" || w == "black" || w == "constant" || w == "mirror";
    };
    const std::string u = mode(usd ? "wrapS" : "uaddressmode"), v = mode(usd ? "wrapT" : "vaddressmode");
    if (known(u) || known(v)) {
        const GfVec3f def = usd ? GfVec3f(0.f) : _Color(image, "default", GfVec3f(0.f));
        if (u != v || u == "mirror" || (u == "constant" && def != GfVec3f(0.f)))
            m.affine = false;
        else
            m.wrap = u == "clamp" ? "clamp" : "black";
    }
    return m;
}

// GPUPLAN L17: surface inputs driven by a graph of constants become constants,
// so that inputs pbrt takes only as constants (IOR, thin film) accept them.
void _FoldConstants(HdMaterialNetwork2 *net, HdPunkRayRenderDelegate *delegate)
{
    for (auto &kv : net->nodes) {
        HdMaterialNode2 &n = kv.second;
        const std::string &t = n.nodeTypeId.GetString();
        auto has = [&](const char *w) { return t.find(w) != std::string::npos; };
        if (t != "UsdPreviewSurface" && !has("surface") && !has("bsdf") && !has("edf") && !has("vdf") &&
            !has("_volumeshader"))
            continue;
        std::vector<TfToken> done;
        for (auto const &c : n.inputConnections) {
            HdPunkRaySurfaceGraph g;
            std::string why;
            if (c.second.empty() ||
                !HdPunkRay_CompileSurfaceInput(*net, n, c.first.GetText(), false, true, delegate, &g,
                                               &why) ||
                !g.isConst)
                continue;
            const auto &v = g.value;
            n.parameters[c.first] = g.width == 1   ? VtValue(v[0])
                                    : g.width == 2 ? VtValue(GfVec2f(v[0], v[1]))
                                    : g.width == 3 ? VtValue(GfVec3f(v[0], v[1], v[2]))
                                                   : VtValue(GfVec4f(v[0], v[1], v[2], v[3]));
            done.push_back(c.first);
        }
        for (const TfToken &i : done)
            n.inputConnections.erase(i);
    }
}

struct _Builder {
    _Net net;
    std::string prefix;  // unique texture name prefix
    HdPunkRayMaterialDesc desc;
    int texCount = 0;
    HdPunkRayRenderDelegate *delegate = nullptr;  // for Houdini op: images
    // Primvar readers become "punkrayprimvar" textures (surfaces); off for
    // displacement, whose graphs read primvars per vertex themselves.
    bool primvarTextures = true;
    // Float textures that already give GGX alpha (squared roughness primvars).
    std::set<std::string> alphaTextures;
    // The "punkraygraph" textures made (GPUPLAN L17).
    std::set<std::string> graphTextures;
    // Say when a surface input's node graph can't be followed (displacement
    // folds nodes itself and asks speculatively: off there).
    bool warnDropped = false;
    bool graphs = true;  // off while a normal map is tried as a plain image
    bool needsGraph = false;  // (it wasn't: NormalMap() then compiles a graph)

    // Follow `input` on `node`: returns a named pbrt texture if it's driven by an
    // image, sets *fromPrimvar if it reads displayColor-like primvars.
    // An "punkrayprimvar" texture (pbrt): the primvar interpolated over the
    // mesh's triangles, `def` where a shape doesn't have it.
    std::string PrimvarTexture(const std::string &pv, int width, const GfVec4f &def,
                               const char *input, bool isColor, bool alpha = false) {
        std::string name = prefix + "_" + input + std::to_string(texCount++);
        std::ostringstream os;
        os << "Texture " << HdPunkRay_Quote(name) << (isColor ? " \"spectrum\"" : " \"float\"")
           << " \"punkrayprimvar\" \"string primvar\" " << HdPunkRay_Quote(pv);
        if (isColor)
            os << " \"float default\" [" << def[0] << " " << def[1] << " " << def[2] << "]";
        else
            os << " \"float default\" " << def[0];
        if (alpha) {  // roughness r -> GGX alpha r^2 (no pbrt remap)
            os << " \"float power\" 2";
            alphaTextures.insert(name);
        }
        os << "\n";
        desc.textures += os.str();
        auto entry = std::make_pair(pv, width);
        if (std::find(desc.surfacePrimvars.begin(), desc.surfacePrimvars.end(), entry) ==
            desc.surfacePrimvars.end())
            desc.surfacePrimvars.push_back(entry);
        return name;
    }

    // PERFPLAN P7: ND_blackbody (temperature constant, a primvar, or a primvar
    // times a constant) as the black body's own spectrum at the luminance of
    // white (MaterialX's normalization), as pbrt:spectrum's colour-temperature
    // lights. Empty for other temperature graphs (with a warning).
    std::string BlackbodyTexture(const HdMaterialNode2 &n, const char *input) {
        std::string pv;
        int width = 1;
        float scale = 1.f;
        GfVec4f def(_Float(n, "temperature", 5000.f));
        const HdMaterialNode2 *t = net.Upstream(n, TfToken("temperature"));
        if (t && t->nodeTypeId == TfToken("ND_multiply_float")) {
            const HdMaterialNode2 *a = net.Upstream(*t, TfToken("in1")),
                                  *b = net.Upstream(*t, TfToken("in2"));
            if (!a != !b) {
                scale = _Float(*t, a ? "in2" : "in1", a ? 1.f : 0.f);
                t = a ? a : b;
            }
        }
        if (t) {
            if (!_IsPrimvarNode(*t) || !primvarTextures) {
                PUNKRAY_WARN("hdPunkRay: blackbody: a temperature from %s isn't supported (a "
                             "primvar, or a primvar times a constant, is); using the input's value",
                             t->nodeTypeId.GetText());
                return {};
            }
            _PrimvarReader(*t, &pv, &width, &def);
        }
        const std::string name = prefix + "_" + input + std::to_string(texCount++);
        std::ostringstream os;
        os << "Texture " << HdPunkRay_Quote(name)
           << " \"spectrum\" \"punkrayprimvar\" \"bool blackbody\" true \"string primvar\" "
           << HdPunkRay_Quote(pv.empty() ? "__punkrayNone" : pv) << " \"float scale\" " << scale
           << " \"float default\" " << def[0] * scale << "\n";
        desc.textures += os.str();
        const auto entry = std::make_pair(pv, width);
        if (!pv.empty() && std::find(desc.surfacePrimvars.begin(), desc.surfacePrimvars.end(),
                                     entry) == desc.surfacePrimvars.end())
            desc.surfacePrimvars.push_back(entry);
        return name;
    }

    // An input's value: a pbrt texture (image or primvar, or a product/mix
    // of those) or a constant (c; floats in c[0]).
    struct Val {
        std::string tex;
        GfVec3f c{0.f};
        bool Varies() const { return !tex.empty(); }
    };
    Val In(const HdMaterialNode2 &n, const char *input, bool isColor, GfVec3f c,
           bool roughness = false) {
        Val v;
        v.c = c;
        if (input)
            v.tex = Texture(n, input, isColor, nullptr, roughness);
        return v;
    }
    static Val Const(GfVec3f c) { Val v; v.c = c; return v; }
    static Val Const(float f) { return Const(GfVec3f(f)); }
    // A value as the operand of a pbrt texture or material parameter `name`.
    static std::string Param(const char *name, const Val &v, bool isColor) {
        std::ostringstream os;
        if (v.Varies())
            os << " \"texture " << name << "\" " << HdPunkRay_Quote(v.tex);
        else if (isColor)
            os << " \"rgb " << name << "\" " << HdPunkRay_Rgb(v.c);
        else
            os << " \"float " << name << "\" " << v.c[0];
        return os.str();
    }
    // a * s (s a float), as a pbrt "scale" texture when either varies.
    Val Mul(const Val &a, const Val &s, bool isColor, const char *what) {
        if (!a.Varies() && !s.Varies())
            return Const(a.c * s.c[0]);
        if (!s.Varies() && std::fabs(s.c[0] - 1.f) < 1e-6f)
            return a;
        Val r;
        r.tex = prefix + "_" + what + std::to_string(texCount++);
        r.c = a.c * s.c[0];
        desc.textures += "Texture " + HdPunkRay_Quote(r.tex) +
                         (isColor ? " \"spectrum\"" : " \"float\"") + " \"scale\"" +
                         Param("tex", a, isColor) + Param("scale", s, false) + "\n";
        return r;
    }
    // lerp(a, b, t) (t a float), as a pbrt "mix" texture when any varies.
    Val Mix(const Val &a, const Val &b, const Val &t, bool isColor, const char *what) {
        if (!a.Varies() && !b.Varies() && !t.Varies())
            return Const(a.c * (1 - t.c[0]) + b.c * t.c[0]);
        Val r;
        r.tex = prefix + "_" + what + std::to_string(texCount++);
        r.c = a.c * (1 - t.c[0]) + b.c * t.c[0];
        desc.textures += "Texture " + HdPunkRay_Quote(r.tex) +
                         (isColor ? " \"spectrum\"" : " \"float\"") + " \"mix\"" +
                         Param("tex1", a, isColor) + Param("tex2", b, isColor) +
                         Param("amount", t, false) + "\n";
        return r;
    }

    static std::string NodeString(const HdMaterialNode2 &m, const char *p, const char *def) {
        VtValue v = _Param(m, p);
        if (v.IsHolding<TfToken>()) return v.UncheckedGet<TfToken>().GetString();
        if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
        return def;
    }
    // GPUPLAN L12: the pbrt parameters for where a shading lookup samples
    // (PunkRayShadePosition): an ND_position node's world space is the hit
    // (textures sit at world scope), its object space (and anything we can't
    // evaluate) the mesh's points as a primvar; unconnected: object space if
    // `unconnectedObject` (a defaultgeomprop Pobject), else the input's value.
    std::string ShadePosition(const HdMaterialNode2 &n, bool unconnectedObject) {
        TfToken o;
        const HdMaterialNode2 *pos = net.Upstream(n, TfToken("position"), &o);
        bool objectP = !pos && unconnectedObject;
        std::ostringstream os;
        if (!pos) {
            if (!objectP) {
                const GfVec3f c = _Color(n, "position", GfVec3f(0.f));
                os << " \"string source\" \"constant\" \"float position\" [" << c[0] << " "
                   << c[1] << " " << c[2] << "]";
            }
        } else if (TfStringStartsWith(pos->nodeTypeId.GetString(), "ND_position_")) {
            // MaterialX position: object space unless it says world.
            if (NodeString(*pos, "space", "object") == "world")
                os << " \"string source\" \"space\"";
            else
                objectP = true;
        } else {
            PUNKRAY_WARN("hdPunkRay: %s: position from %s isn't supported; using "
                         "object-space P", n.nodeTypeId.GetText(), pos->nodeTypeId.GetText());
            objectP = true;
        }
        if (objectP) {
            os << " \"string source\" \"primvar\" \"string primvar\" "
               << HdPunkRay_Quote(HdPunkRay_ObjectPPrimvar);
            auto entry = std::make_pair(std::string(HdPunkRay_ObjectPPrimvar), 3);
            if (std::find(desc.surfacePrimvars.begin(), desc.surfacePrimvars.end(), entry) ==
                desc.surfacePrimvars.end())
                desc.surfacePrimvars.push_back(entry);
        }
        return os.str();
    }

    // Karma's Point Read parameters (shared by kma_pcread and VDB Sample's
    // points mode; pbrt "punkraypointread").
    std::string PointQueryParams(const HdMaterialNode2 &n) {
        auto integer = [&](const char *p, int def) {
            VtValue v = _Param(n, p);
            if (v.IsHolding<int>()) return v.UncheckedGet<int>();
            if (v.IsHolding<long>()) return int(v.UncheckedGet<long>());
            if (v.IsHolding<float>()) return int(v.UncheckedGet<float>());
            return def;
        };
        std::ostringstream os;
        os << " \"float radius\" " << _Float(n, "radius", 0.1f) << " \"float radiusscale\" "
           << _Float(n, "radiusscale", 1.f) << " \"integer maxpoints\" "
           << integer("maxpoints", 10) << " \"float linearfalloff\" "
           << _Float(n, "linearfalloff", 0.f) << " \"float smoothrolloff\" "
           << _Float(n, "smoothrolloff", 1.f) << " \"integer blendmode\" "
           << integer("blendmode", 0);
        return os.str();
    }

    // GPUPLAN L12.1/L12.3: Punk Ray's VDB Sample (ND_punkray_vdbsample_*,
    // houdini/materialx/punkray_vdbsample.mtlx). Volume mode: pbrt
    // "punkrayvolumesample" over the grid converted to NanoVDB. Points mode:
    // pbrt "punkraypointread" over the VDB points converted to a NanoVDB point
    // grid. Unauthored inputs take the nodedef's defaults (grid density / vel /
    // Cd and attrib density / v / Cd by output type).
    std::string VdbSampleTexture(const HdMaterialNode2 &n, const char *input, bool isColor,
                                 int component) {
        const std::string type = n.nodeTypeId.GetString();
        const bool scalar = TfStringEndsWith(type, "_float");
        const bool color = TfStringEndsWith(type, "_color3");
        const std::string file = _AssetPath(_Param(n, "file"));
        if (file.empty() || !primvarTextures || !delegate)
            return {};
        const bool points = NodeString(n, "mode", "volume") == "points";
        std::string nvdb, attrib;
        const std::string radattrib = NodeString(n, "radiusattrib", "pscale");
        if (points) {
            attrib = NodeString(n, "attrib", scalar ? "density" : color ? "Cd" : "v");
            nvdb = delegate->GetPointGrid(file, NodeString(n, "pointgrid", ""), attrib,
                                          radattrib);
        } else {
            nvdb = delegate->GetVolumeGrid(
                file, NodeString(n, "grid", scalar ? "density" : color ? "Cd" : "vel"));
        }
        if (nvdb.empty())
            return {};
        const GfVec3f def = _Color(n, "default", GfVec3f(0.f));
        std::ostringstream os;
        const std::string name = prefix + "_" + input + std::to_string(texCount++);
        os << "Texture " << HdPunkRay_Quote(name) << (isColor ? " \"spectrum\"" : " \"float\"");
        if (points)
            os << " \"punkraypointread\" \"string filename\" " << HdPunkRay_Quote(nvdb)
               << " \"string attrib\" " << HdPunkRay_Quote(attrib)
               << " \"string radiusattrib\" " << HdPunkRay_Quote(radattrib)
               << PointQueryParams(n);
        else
            os << " \"punkrayvolumesample\" \"string filename\" " << HdPunkRay_Quote(nvdb)
               << " \"string filter\" " << HdPunkRay_Quote(NodeString(n, "filter", "trilinear"));
        os << " \"float default\" [" << def[0] << " " << def[1] << " " << def[2] << "]";
        if (!isColor)
            os << " \"integer component\" " << component;
        os << ShadePosition(n, true) << "\n";
        desc.textures += os.str();
        return name;
    }

    // GPUPLAN L12.2: Karma's Point Read (kma_pcread) as pbrt "punkraypointread":
    // the file converted to pbrt's point format (Houdini flavor), the query
    // position from an ND_position node (object space: the mesh's points as
    // a primvar; world: the hit) or the constant input. `component`: the
    // channel a float input reads.
    std::string PointReadTexture(const HdMaterialNode2 &n, const char *input, bool isColor,
                                 int component) {
        const std::string file = _AssetPath(_Param(n, "file"));
        if (file.empty() || !primvarTextures || !delegate)
            return {};
        const std::string points =
            delegate->GetPointFile(file, NodeString(n, "pattrib", "P"),
                                   NodeString(n, "radiusattrib", "pscale"),
                                   NodeString(n, "attrib", ""));
        if (points.empty())
            return {};
        std::ostringstream os;
        const std::string name = prefix + "_" + input + std::to_string(texCount++);
        os << "Texture " << HdPunkRay_Quote(name) << (isColor ? " \"spectrum\"" : " \"float\"")
           << " \"punkraypointread\" \"string filename\" " << HdPunkRay_Quote(points)
           << PointQueryParams(n);
        if (!isColor)
            os << " \"integer component\" " << component;
        // Unconnected: the input's value (0 by default), as Karma.
        os << ShadePosition(n, false);
        os << "\n";
        desc.textures += os.str();
        return name;
    }

    // The pbrt textures of a compiled graph; the name of its own.
    std::string WriteGraph(const HdPunkRaySurfaceGraph &g, const char *input, const char *type,
                           bool normal = false) {
        const std::string name = prefix + "_" + input + std::to_string(texCount++);
        std::ostringstream os, uses, spaces, pvs;
        for (size_t i = 0; i < g.images.size(); ++i) {
            const auto &im = g.images[i];
            const std::string image = name + "_image" + std::to_string(i);
            os << "Texture " << HdPunkRay_Quote(image) << " \"float\" \"imagemap\" \"string filename\" "
               << HdPunkRay_Quote(im.file) << " \"string encoding\" " << HdPunkRay_Quote(im.encoding)
               << (im.clamp ? " \"string wrap\" \"clamp\"" : "") << "\n";
            uses << " \"texture punkraygraphimage" << i << "\" " << HdPunkRay_Quote(image);
            spaces << " " << HdPunkRay_Quote(im.space);
        }
        for (const auto &pv : g.primvars) {
            pvs << " " << HdPunkRay_Quote(pv.first) << " \"" << pv.second << "\"";
            if (std::find(desc.surfacePrimvars.begin(), desc.surfacePrimvars.end(), pv) ==
                desc.surfacePrimvars.end())
                desc.surfacePrimvars.push_back(pv);
        }
        os << "Texture " << HdPunkRay_Quote(name) << " \"" << type << "\""
           << " \"punkraygraph\" \"string punkraygraph\" " << HdPunkRay_Quote(g.program);
        if (!g.images.empty())
            os << " \"string punkraygraphspaces\" [" << spaces.str() << " ]" << uses.str();
        if (!g.primvars.empty())
            os << " \"string punkraygraphprimvars\" [" << pvs.str() << " ]";
        if (normal)
            os << " \"bool punkraygraphnormal\" true";
        if (!g.heights.empty()) {
            os << " \"string punkraygraphheights\" [";
            for (const std::string &h : g.heights)
                os << " " << HdPunkRay_Quote(h);
            os << " ]";
        }
        if (!g.derivs.empty()) {
            os << " \"string punkraygraphderivs\" [";
            for (const std::string &d : g.derivs)
                os << " " << HdPunkRay_Quote(d);
            os << " ]";
        }
        os << "\n";
        desc.textures += os.str();
        return name;
    }

    // GPUPLAN L17: the node graph on `input` as a pbrt "punkraygraph" texture;
    // empty (*why) when it can't be one.
    std::string GraphTexture(const HdMaterialNode2 &node, const char *input, bool isColor,
                             bool roughness, std::string *why) {
        HdPunkRaySurfaceGraph g;
        if (!HdPunkRay_CompileSurfaceInput(net.net, node, input, roughness, false, delegate, &g, why))
            return {};
        const std::string name = WriteGraph(g, input, isColor ? "spectrum" : "float");
        if (roughness)
            alphaTextures.insert(name);
        graphTextures.insert(name);
        return name;
    }

    std::string Texture(const HdMaterialNode2 &node, const char *input, bool isColor,
                        bool *fromPrimvar = nullptr, bool roughness = false) {
        TfToken output;
        const HdMaterialNode2 *up = net.Upstream(node, TfToken(input), &output);
        // A float input reading one channel of a Point Read or VDB Sample
        // (ND_extract_*).
        int component = 0;
        if (up && TfStringStartsWith(up->nodeTypeId.GetString(), "ND_extract_")) {
            TfToken o;
            const HdMaterialNode2 *src = net.Upstream(*up, TfToken("in"), &o);
            if (src && (src->nodeTypeId == TfToken("kma_pcread") ||
                        TfStringStartsWith(src->nodeTypeId.GetString(),
                                           "ND_punkray_vdbsample_"))) {
                VtValue i = _Param(*up, "index");
                component = i.IsHolding<int>() ? std::clamp(i.UncheckedGet<int>(), 0, 2) : 0;
                up = src;
            }
        }
        // Look through a single convert/dot pass-through node.
        if (up && !_IsTextureNode(*up) && !_IsPrimvarNode(*up) &&
            (TfStringStartsWith(up->nodeTypeId.GetString(), "ND_convert") ||
             TfStringStartsWith(up->nodeTypeId.GetString(), "ND_dot"))) {
            up = net.Upstream(*up, TfToken("in"), &output);
        }
        if (!up)
            return {};
        if (up->nodeTypeId == TfToken("kma_pcread"))
            return PointReadTexture(*up, input, isColor, component);
        if (TfStringStartsWith(up->nodeTypeId.GetString(), "ND_punkray_vdbsample_"))
            return VdbSampleTexture(*up, input, isColor, component);
        if (isColor && _IsBlackbodyNode(*up))
            return BlackbodyTexture(*up, input);
        if (_IsPrimvarNode(*up)) {
            std::string pv;
            int width = 1;
            GfVec4f def(0.f);
            _PrimvarReader(*up, &pv, &width, &def);
            // displayColor on the base color: the shape's constant color, or
            // its per-vertex one (HdPunkRay_MaterialLine's displayColorTexture).
            if (fromPrimvar && isColor && (pv == "displayColor" || pv == "Cd")) {
                *fromPrimvar = true;
                return {};
            }
            if (!primvarTextures)
                return {};
            return PrimvarTexture(pv, width, def, input, isColor, roughness);
        }
        if (!_IsTextureNode(*up)) {
            if (!graphs) {
                needsGraph = true;
                return {};
            }
            if (warnDropped) {
                std::string why;
                const std::string graph = GraphTexture(node, input, isColor, roughness, &why);
                if (!graph.empty())
                    return graph;
                PUNKRAY_WARN("hdPunkRay: %s: the node graph on input %s (%s) can't be used: %s; "
                             "using the input's value",
                             prefix.c_str(), input, up->nodeTypeId.GetText(), why.c_str());
            }
            return {};
        }
        // GPUPLAN L17: images whose coordinates, wrap modes, channel or bias
        // pbrt's imagemap can't say are graphs (read unfiltered).
        _UvMap uv;
        if (warnDropped) {
            uv = _ImageUvMap(net, *up);
            const bool usd = up->nodeTypeId == TfToken("UsdUVTexture");
            bool graph = !uv.affine;
            if (usd) {
                const std::string out = output.GetString();
                graph |= graphs && !isColor && (out == "r" || out == "g" || out == "b");
                const VtValue b = _Param(*up, "bias"), k = _Param(*up, "scale");
                if (b.IsHolding<GfVec4f>()) {
                    const GfVec4f v = b.UncheckedGet<GfVec4f>();
                    graph |= v[0] != 0 || v[1] != 0 || v[2] != 0;
                }
                if (k.IsHolding<GfVec4f>()) {
                    const GfVec4f v = k.UncheckedGet<GfVec4f>();
                    graph |= v[0] != v[1] || v[1] != v[2];
                }
            }
            if (graph && !graphs) {
                needsGraph = true;
                return {};
            }
            if (graph) {
                std::string why;
                const std::string g = GraphTexture(node, input, isColor, roughness, &why);
                if (!g.empty())
                    return g;
                if (!uv.affine) {
                    PUNKRAY_WARN("hdPunkRay: %s: the image on input %s is read without its texture "
                                 "coordinates' graph or wrap modes: %s",
                                 prefix.c_str(), input, why.c_str());
                    uv = _UvMap{};
                }
            }
        }
        std::string file = _AssetPath(_Param(*up, "file"));
        // Houdini op: images (COP nodes) are cooked into a float file; they
        // hold linear values, whatever the node's color space says.
        const bool houdiniImage = TfStringStartsWith(file, "op:");
        if (houdiniImage)
            file = delegate ? delegate->GetHoudiniImage(file) : std::string();
        // PERFPLAN P2: .tx, TIFF and .rat through Houdini's image library.
        bool converted = false;
        if (!houdiniImage && !file.empty() && delegate) {
            const std::string ext = TfStringToLower(TfGetExtension(file));
            if (ext == "tx" || ext == "tif" || ext == "tiff" || ext == "rat") {
                const std::string c = delegate->GetConvertedImage(file);
                if (!c.empty()) {
                    file = c;
                    converted = true;
                }
            }
        }
        if (houdiniImage || converted)
            ;
        else if (!file.empty() && !_SupportedImage(file)) {
            // GPUPLAN L11.3: say so instead of dropping it (pbrt would stop
            // the whole render on a file it can't read).
            if (file.find('<') != std::string::npos)
                PUNKRAY_WARN("hdPunkRay: texture %s: <token> paths other than <UDIM> and "
                             "<UVTILE> aren't supported; using the input's value",
                             file.c_str());
            else
                PUNKRAY_WARN("hdPunkRay: texture %s: unsupported image format; using the "
                             "input's value", file.c_str());
            file.clear();
        } else if (!file.empty() && !_TilesExist(file)) {
            PUNKRAY_WARN("hdPunkRay: texture file not found: %s; using the input's value",
                         file.c_str());
            file.clear();
        }
        if (file.empty())
            return {};
        // UsdUVTexture: sourceColorSpace "auto" decodes 8-bit images as sRGB.
        // MaterialX image nodes: a file is in the document's (linear) color
        // space unless its colorspace says otherwise (Hydra passes it as
        // "colorSpace:file"), as USD's reference renderer reads them.
        //
        // Primaries ("colorspace"; color textures only): raw data and COP images
        // hold working-space numbers; a named color space (MaterialX or OCIO
        // names) is used as such; otherwise the file's metadata, else sRGB
        // primaries (pbrt's default; Karma and Blender also read unlabeled
        // textures as Rec.709 / sRGB and convert them to the working space).
        std::string encoding = "sRGB", primaries;
        const std::string working = delegate ? delegate->GetWorkingSpace().pbrtName : "srgb";
        if (TfStringStartsWith(up->nodeTypeId.GetString(), "ND_")) {
            VtValue mcs = _Param(*up, "colorSpace:file");
            std::string name = mcs.IsHolding<TfToken>() ? mcs.UncheckedGet<TfToken>().GetString()
                               : mcs.IsHolding<std::string>() ? mcs.UncheckedGet<std::string>()
                                                               : std::string();
            name = TfStringToLower(name);
            encoding = (name.find("srgb") != std::string::npos && name.find("lin") != 0)
                           ? "sRGB" : "linear";
            if (name.find("raw") != std::string::npos || name.find("data") != std::string::npos ||
                name.find("non-color") != std::string::npos)
                primaries = working;
            else if (name.find("acescg") != std::string::npos ||
                     name.find("ap1") != std::string::npos)
                primaries = "acescg";
            else if (name.find("2020") != std::string::npos)
                primaries = "rec2020";
            else if (name.find("srgb") != std::string::npos ||
                     name.find("709") != std::string::npos)
                primaries = "srgb";
        } else {
            // Hydra (Houdini 22's USD) hands UsdUVTexture's sourceColorSpace
            // over as "colorSpace:file".
            VtValue cs = _Param(*up, "sourceColorSpace");
            if (cs.IsEmpty())
                cs = _Param(*up, "colorSpace:file");
            const TfToken t = cs.IsHolding<TfToken>() ? cs.UncheckedGet<TfToken>()
                              : cs.IsHolding<std::string>() ? TfToken(cs.UncheckedGet<std::string>())
                                                             : TfToken();
            if (t == "raw") {
                encoding = "linear";
                primaries = working;
            } else if (t == "sRGB") {
                primaries = "srgb";
            }
        }
        if (!isColor || houdiniImage)
            encoding = "linear";
        if (houdiniImage)
            primaries = working;  // COPs work in the scene-linear space
        std::string name = prefix + "_" + input + std::to_string(texCount++);
        std::ostringstream os;
        os << "Texture " << HdPunkRay_Quote(name) << (isColor ? " \"spectrum\"" : " \"float\"")
           << " \"imagemap\" \"string filename\" " << HdPunkRay_Quote(file)
           << " \"string encoding\" " << HdPunkRay_Quote(encoding);
        if (isColor && !primaries.empty())
            os << " \"string colorspace\" " << HdPunkRay_Quote(primaries);
        // A UDIM set's missing tiles read the node's fallback (UsdUVTexture) or
        // default (MaterialX image), as a missing file does.
        if (_TileToken(file)) {
            const bool usd = !TfStringStartsWith(up->nodeTypeId.GetString(), "ND_");
            VtValue d = _Param(*up, usd ? "fallback" : "default");
            GfVec4f f(0.f);
            if (d.IsHolding<GfVec4f>()) f = d.UncheckedGet<GfVec4f>();
            else if (d.IsHolding<GfVec3f>()) { auto c = d.UncheckedGet<GfVec3f>(); f = GfVec4f(c[0], c[1], c[2], 0); }
            else if (d.IsHolding<float>()) f = GfVec4f(d.UncheckedGet<float>());
            if (!d.IsEmpty())
                os << " \"float punkraydefault\" [" << f[0] << " " << f[1] << " " << f[2]
                   << "]";
        }
        // MaterialX tiledimage: uvtiling (often fed by a convert node from a
        // float) scales the texture coordinates, as pbrt's uscale/vscale.
        if (TfStringStartsWith(up->nodeTypeId.GetString(), "ND_tiledimage_")) {
            GfVec2f tiling(1.f);
            VtValue t = _Param(*up, "uvtiling");
            if (t.IsHolding<GfVec2f>()) {
                tiling = t.UncheckedGet<GfVec2f>();
            } else {
                TfToken o;
                if (const HdMaterialNode2 *c = net.Upstream(*up, TfToken("uvtiling"), &o)) {
                    VtValue in = _Param(*c, "in");
                    VtValue val = _Param(*c, "value");
                    if (in.IsHolding<float>())
                        tiling = GfVec2f(in.UncheckedGet<float>());
                    else if (in.IsHolding<GfVec2f>())
                        tiling = in.UncheckedGet<GfVec2f>();
                    else if (val.IsHolding<GfVec2f>())
                        tiling = val.UncheckedGet<GfVec2f>();
                }
            }
            for (int k = 0; k < 2; ++k) {
                uv.scale[k] *= tiling[k];
                uv.offset[k] *= tiling[k];
            }
        }
        if (uv.scale != GfVec2f(1.f))
            os << " \"float uscale\" " << uv.scale[0] << " \"float vscale\" " << uv.scale[1];
        if (uv.offset != GfVec2f(0.f))
            os << " \"float udelta\" " << uv.offset[0] << " \"float vdelta\" " << uv.offset[1];
        if (!uv.wrap.empty() && !_TileToken(file))
            os << " \"string wrap\" " << HdPunkRay_Quote(uv.wrap);
        VtValue scale = _Param(*up, "scale");
        if (scale.IsHolding<GfVec4f>()) {
            GfVec4f s = scale.UncheckedGet<GfVec4f>();
            float f = isColor ? (s[0] + s[1] + s[2]) / 3.f : s[0];
            if (std::fabs(f - 1.f) > 1e-6f)
                os << " \"float scale\" " << f;
        }
        os << "\n";
        desc.textures += os.str();
        return name;
    }

    // GPUPLAN L17: the pbrt parameters of the normal map on `input`: MaterialX's
    // normalmap over an image, or (UsdPreviewSurface) a UsdUVTexture whose scale
    // and bias give the tangent-space normal. Empty: none. *why says what can't
    // be translated (bump, graphs, object-space maps).
    // A normal input: an image as it is (filtered in pbrt's imagemap), anything
    // else as a graph (bump maps, math on normals).
    std::string NormalMap(const HdMaterialNode2 &node, const char *input, std::string *why) {
        std::string notImage;
        graphs = needsGraph = false;
        const std::string image = ImageNormalMap(node, input, &notImage);
        graphs = true;
        if (!image.empty() || (notImage.empty() && !needsGraph))
            return image;
        HdPunkRaySurfaceGraph g;
        if (!HdPunkRay_CompileNormal(net.net, node, input, delegate, &g, why))
            return {};
        return " \"texture punkraynormalmap\" " +
               HdPunkRay_Quote(WriteGraph(g, input, "float", true));
    }

    std::string ImageNormalMap(const HdMaterialNode2 &node, const char *input, std::string *why) {
        const HdMaterialNode2 *up = net.Upstream(node, TfToken(input));
        for (int i = 0; up && i < 8 && TfStringStartsWith(up->nodeTypeId.GetString(), "ND_dot_");
             ++i)
            up = net.Upstream(*up, TfToken("in"));
        if (!up)
            return {};
        const std::string type = up->nodeTypeId.GetString();
        if (TfStringStartsWith(type, "ND_normal_"))  // the geometry's own normal
            return {};
        std::string tex;
        GfVec3f scale(2.f), bias(-1.f);
        if (type == "UsdUVTexture") {
            tex = Texture(node, input, false);
            auto vec4 = [&](const char *name, GfVec4f def) {
                const VtValue v = _Param(*up, name);
                return v.IsHolding<GfVec4f>() ? v.UncheckedGet<GfVec4f>() : def;
            };
            const GfVec4f s = vec4("scale", GfVec4f(1.f)), b = vec4("bias", GfVec4f(0.f));
            // (Texture() puts the first channel's scale on the pbrt texture.)
            const float first = std::fabs(s[0] - 1.f) > 1e-6f ? s[0] : 1.f;
            if (first == 0)
                return {};
            for (int i = 0; i < 3; ++i) {
                scale[i] = s[i] / first;
                bias[i] = b[i];
            }
        } else if (TfStringStartsWith(type, "ND_normalmap")) {
            for (const char *frame : {"normal", "tangent", "bitangent"})
                if (const HdMaterialNode2 *f = net.Upstream(*up, TfToken(frame)))
                    if (!TfStringStartsWith(f->nodeTypeId.GetString(),
                                            std::string("ND_") + frame + "_"))
                        *why = f->nodeTypeId.GetString() + " on the normal map's " + frame;
            const HdMaterialNode2 *in = net.Upstream(*up, TfToken("in"));
            if (!why->empty())
                return {};
            if (!in) {
                if (!_Param(*up, "in").IsEmpty())
                    *why = "a normal map without an image";
                return {};
            }
            if (net.Upstream(*up, TfToken("scale")))
                *why = "a varying normal map scale";
            if (!why->empty())
                return {};
            tex = Texture(*up, "in", false);
            GfVec2f k(1.f);
            const VtValue v = _Param(*up, "scale");
            if (v.IsHolding<GfVec2f>())
                k = v.UncheckedGet<GfVec2f>();
            else
                k = GfVec2f(_Float(*up, "scale", 1.f));
            scale = GfVec3f(2 * k[0], 2 * k[1], 2);
            bias = GfVec3f(-k[0], -k[1], -1);
        } else {
            *why = type;
            return {};
        }
        // (Texture() has said why when there's no image; point and volume
        // lookups and primvars aren't image textures.)
        if (tex.empty())
            return {};
        if (desc.textures.rfind("\"imagemap\"") == std::string::npos ||
            desc.textures.rfind("\"imagemap\"") < desc.textures.rfind(HdPunkRay_Quote(tex))) {
            *why = "a normal map that isn't an image";
            return {};
        }
        std::ostringstream os;
        os << " \"texture punkraynormalmap\" " << HdPunkRay_Quote(tex)
           << " \"float punkraynormalscale\" [" << scale[0] << " " << scale[1] << " "
           << scale[2] << "] \"float punkraynormalbias\" [" << bias[0] << " " << bias[1] << " "
           << bias[2] << "]";
        return os.str();
    }

    // The material's normal map. pbrt takes one for all lobes: the surface's
    // own, else the coat's; BSDF graphs: their BSDF nodes' if they agree.
    std::string MaterialNormalMap(const HdMaterialNode2 &surf, const std::string &id) {
        std::string params, why;
        bool differ = false;
        auto upstream = [&](const HdMaterialNode2 &n, const char *input) {
            SdfPath path;
            const HdMaterialNode2 *up = net.Upstream(n, TfToken(input), nullptr, &path);
            return up && !TfStringStartsWith(up->nodeTypeId.GetString(), "ND_normal_")
                       ? path : SdfPath();
        };
        if (TfStringStartsWith(surf.nodeTypeId.GetString(), "ND_surface")) {
            const HdMaterialNode2 *first = nullptr;
            SdfPath map;
            int plain = 0;
            for (const auto &n : net.net.nodes) {
                const std::string t = n.second.nodeTypeId.GetString();
                if (t.find("_bsdf") == std::string::npos)
                    continue;
                const SdfPath up = upstream(n.second, "normal");
                if (up.IsEmpty())
                    ++plain;
                else if (!first) {
                    first = &n.second;
                    map = up;
                } else if (up != map)
                    differ = true;
            }
            differ = differ || (first && plain);
            if (first)
                params = NormalMap(*first, "normal", &why);
        } else {
            const bool openpbr =
                TfStringStartsWith(surf.nodeTypeId.GetString(), "ND_open_pbr_surface");
            const char *base = openpbr ? "geometry_normal" : "normal",
                       *coat = openpbr ? "geometry_coat_normal" : "coat_normal";
            const SdfPath nb = upstream(surf, base), nc = upstream(surf, coat);
            const VtValue w = _Param(surf, openpbr ? "coat_weight" : "coat");
            const bool hasCoat = net.Upstream(surf, TfToken(openpbr ? "coat_weight" : "coat")) ||
                                 (w.IsHolding<float>() && w.UncheckedGet<float>() > 0);
            if (!nb.IsEmpty())
                params = NormalMap(surf, base, &why);
            else if (!nc.IsEmpty() && hasCoat)
                params = NormalMap(surf, coat, &why);
            differ = hasCoat && nb != nc;
        }
        if (!why.empty())
            PUNKRAY_WARN("hdPunkRay: %s: normal maps: %s; %s.", id.c_str(),
                         why.c_str(),
                         params.empty() ? "using the geometry's normals" : "ignored");
        if (!params.empty() && differ)
            PUNKRAY_WARN("hdPunkRay: %s: the material's layers have different normals; pbrt's "
                         "material has one for all of them.", id.c_str());
        // CLOSUREPLAN C8: bumps smaller than a pixel make the lobes wider.
        if (_Float(surf, "pbrt:filterNormals", 0) > 0 && !params.empty()) {
            if (params.find("punkraynormalscale") != std::string::npos)
                params += " \"string punkraynormalfilter\" \"lean\"";
            else
                PUNKRAY_WARN("hdPunkRay: %s: pbrt:filterNormals works on normal map images only, not on bump maps or "
                             "node graphs.", id.c_str());
        }
        return params;
    }
};

// ---------------------------------------------------------------------------
// MaterialX pbrlib BSDF graphs (ND_surface / ND_surface_unlit). The graph is
// reduced to one pbrt material: layer/mix/add nodes are resolved, each BSDF
// node becomes the closest pbrt material. Unauthored inputs take the pbrlib
// nodedef defaults (Hydra passes authored values only). Roughness on BSDF
// nodes is already GGX alpha.

std::string _String(const HdMaterialNode2 &n, const char *name, const char *def)
{
    VtValue v = _Param(n, name);
    if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
    if (v.IsHolding<TfToken>()) return v.UncheckedGet<TfToken>().GetString();
    return def;
}

bool _Is(const HdMaterialNode2 *n, const char *nodePrefix)
{
    return n && TfStringStartsWith(n->nodeTypeId.GetString(), nodePrefix);
}

// A medium coefficient given in RGB, as a three-band step spectrum
// (blue < 490 nm <= green < 590 nm <= red). pbrt renders spectrally and its
// smooth RGB upsampling leaks absorption into channels whose coefficient is
// 0 (honey's red: 0.39 instead of 1.0 transmittance through 10 units). The
// band edges were fitted to RGB-exact transmittance exp(-sigma d) over a set
// of colors and depths: mean error 0.019 vs 0.041, worst 0.06 vs 0.38.
// The working space of the material being synced (HdPunkRayMaterial::Sync sets
// it; materials may sync in parallel).
thread_local HdPunkRayWorkingSpace t_workingSpace;

std::string _MediumSpectrum(const char *name, const GfVec3f &c)
{
    std::ostringstream os;
    // The bands below were fitted to Rec.709 channels; other working spaces
    // use pbrt's own RGB upsampling in that space.
    if (t_workingSpace.aces) {
        os << " \"rgb " << name << "\" " << HdPunkRay_Rgb(c);
        return os.str();
    }
    os << " \"spectrum " << name << "\" [360 " << c[2] << " 489.9 " << c[2] << " 490 " << c[1]
       << " 589.9 " << c[1] << " 590 " << c[0] << " 830 " << c[0] << "]";
    return os.str();
}

// Subsurface random walk medium (pbrt patch 23): Chiang et al. 2016's remap
// from the multiple-scattering albedo (diffuse reflectance of the walk) and the
// mean free path to extinction and single-scattering albedo, with the
// anisotropy terms, as Cycles and Typhoon (radius used as the physical mean
// free path, no 1/(4 pi) shim).
static void _ChiangRemap(float albedo, float radius, float g, float *extinction, float *alpha)
{
    const float g2 = g * g, g3 = g2 * g, g4 = g3 * g, g5 = g4 * g, g6 = g5 * g, g7 = g6 * g;
    const float A = 1.8260523782f - 1.28451056436f * g - 1.79904629312f * g2 +
                    9.19393289202f * g3 - 22.8215585862f * g4 + 32.0234874259f * g5 -
                    23.6264803333f * g6 + 7.21067002658f * g7;
    const float B = 4.98511194385f +
                    0.127355959438f * std::exp(31.1491581433f * g - 201.847017512f * g2 +
                                               841.576016723f * g3 - 2018.09288505f * g4 +
                                               2731.71560286f * g5 - 1935.41424244f * g6 +
                                               559.009054474f * g7);
    const float C = 1.09686102424f - 0.394704063468f * g + 1.05258115941f * g2 -
                    8.83963712726f * g3 + 28.8643230661f * g4 - 46.8802913581f * g5 +
                    38.5402837518f * g6 - 12.7181042538f * g7;
    const float D = 0.496310210422f + 0.360146581622f * g - 2.15139309747f * g2 +
                    17.8896899217f * g3 - 55.2984010333f * g4 + 82.065982243f * g5 -
                    58.5106008578f * g6 + 15.8478295021f * g7;
    const float E = 4.23190299701f +
                    0.00310603949088f * std::exp(76.7316253952f * g - 594.356773233f * g2 +
                                                 2448.8834203f * g3 - 5576.68528998f * g4 +
                                                 7116.60171912f * g5 - 4763.54467887f * g6 +
                                                 1303.5318055f * g7);
    const float F = 2.40602999408f - 2.51814844609f * g + 9.18494908356f * g2 -
                    79.2191708682f * g3 + 259.082868209f * g4 - 403.613804597f * g5 +
                    302.85712436f * g6 - 87.4370473567f * g7;
    const float blend = std::pow(albedo, 0.25f);
    const float a = (1 - blend) * A * std::pow(std::atan(B * albedo), C) +
                    blend * D * std::pow(std::atan(E * albedo), F);
    *alpha = std::min(std::max(a, 0.f), 0.999999f);
    *extinction = (1 / std::max(radius, 1e-6f)) / std::max(1 - g, 1e-6f);
}

// "MakeNamedMedium" line for a subsurface interior (color = walk albedo,
// radius = mean free path per channel, in scene units).
std::string HdPunkRay_SubsurfaceMedium(const std::string &name, const GfVec3f &color,
                                    const GfVec3f &radius, float anisotropy)
{
    const float g = std::min(std::max(anisotropy, -0.99f), 0.99f);
    GfVec3f sigA, sigS;
    for (int i = 0; i < 3; ++i) {
        float ext, alpha;
        _ChiangRemap(std::min(std::max(color[i], 0.f), 1.f), radius[i], g, &ext, &alpha);
        sigS[i] = ext * alpha;
        sigA[i] = ext - sigS[i];
    }
    std::ostringstream m;
    m << "MakeNamedMedium " << HdPunkRay_Quote(name) << " \"string type\" \"homogeneous\""
      << _MediumSpectrum("sigma_a", sigA) << _MediumSpectrum("sigma_s", sigS)
      << " \"float scale\" 1 \"float g\" " << g << " \"bool punkraysss\" true\n";
    return m.str();
}

GfVec3f _Clamp01(GfVec3f c)
{
    for (int i = 0; i < 3; ++i)
        c[i] = std::min(std::max(c[i], 0.f), 1.f);
    return c;
}

struct _MtlxMapper {
    _Builder &b;
    const HdMaterialNode2 *vdf = nullptr;  // volume under a layer_vdf

    // layer_vdf (a BSDF with a volume below it): the BSDF part; the volume
    // becomes the interior medium of a transmissive result.
    const HdMaterialNode2 *ThroughVdf(const HdMaterialNode2 *n) {
        while (_Is(n, "ND_layer_vdf")) {
            if (!vdf)
                vdf = b.net.Upstream(*n, TfToken("base"));
            n = b.net.Upstream(*n, TfToken("top"));
        }
        return n;
    }

    static bool IsDiffuse(const HdMaterialNode2 *n) {
        return _Is(n, "ND_oren_nayar_diffuse_bsdf") || _Is(n, "ND_burley_diffuse_bsdf") ||
               _Is(n, "ND_subsurface_bsdf");
    }

    static bool IsDielectric(const HdMaterialNode2 *n, bool *reflects, bool *transmits) {
        if (!_Is(n, "ND_dielectric_bsdf"))
            return false;
        const std::string mode = _String(*n, "scatter_mode", "R");
        *reflects = mode.find('R') != std::string::npos;
        *transmits = mode.find('T') != std::string::npos;
        return true;
    }

    // MaterialX BSDF-node thin film (thinfilm_thickness in nm; 0 = none).
    float Film(const HdMaterialNode2 &n) {
        return std::max(_Float(n, "thinfilm_thickness", 0), 0.f);
    }

    // A pbrlib dielectric's thin film on a pbrt dielectric (patch 29).
    void DielectricFilm(std::ostringstream &os, const HdMaterialNode2 &n) {
        if (Film(n) > 0)
            os << " \"float filmweight\" 1 \"float filmthickness\" " << Film(n)
               << " \"float filmeta\" " << std::max(_Float(n, "thinfilm_ior", 1.5f), 1.f);
    }

    // A metal-only punkraylayered: the node's weight and its thin film.
    void MetalWeightAndFilm(std::ostringstream &os, const HdMaterialNode2 &n) {
        const float w = std::max(_Float(n, "weight", 1), 0.f);
        if (std::fabs(w - 1.f) > 1e-6f)
            os << " \"float metalscale\" " << w;
        os << " \"float filmweight\" 1 \"float filmthickness\" " << Film(n)
           << " \"float filmeta\" " << std::max(_Float(n, "thinfilm_ior", 1.5f), 1.f);
    }

    void Rough(std::ostringstream &os, const HdMaterialNode2 &n) {
        GfVec2f a = _Vec2(n, "roughness", GfVec2f(0.05f));
        os << " \"float uroughness\" " << std::max(a[0], 0.f) << " \"float vroughness\" "
           << std::max(a[1], 0.f) << " \"bool remaproughness\" false";
    }

    // Diffuse-like base color (color * weight); a texture on "color" wins.
    void DiffuseBase(const HdMaterialNode2 &n, HdPunkRayMaterialDesc &d) {
        d.baseColor = _Color(n, "color", GfVec3f(0.18f)) * _Float(n, "weight", 1);
        bool fromPrimvar = false;
        d.baseColorTexture = b.Texture(n, "color", true, &fromPrimvar);
        d.baseColorFromPrimvar = fromPrimvar;
    }

    // oren_nayar_diffuse_bsdf roughness, as the pbrt parameter `name`
    // (energy-preserving Oren-Nayar, pbrt patch 20; Typhoon uses EON whatever
    // energy_compensation says for the surface shaders, and here too).
    // burley_diffuse_bsdf (pbrt patch 33): Burley's diffuse with that roughness,
    // flagged by "bool punkrayburley" (diffuse) or "bool diffuseburley"
    // (punkraylayered). Written even at roughness 0, which isn't Lambert.
    static std::string DiffuseRough(const HdMaterialNode2 *n, const char *name) {
        const bool burley = _Is(n, "ND_burley_diffuse_bsdf");
        if (!burley && !_Is(n, "ND_oren_nayar_diffuse_bsdf"))
            return {};
        const float r = std::min(std::max(_Float(*n, "roughness", 0), 0.f), 1.f);
        if (r <= 0 && !burley)
            return {};
        std::ostringstream os;
        os << " \"float " << name << "\" " << r;
        if (burley)
            os << (std::string(name) == "roughness" ? " \"bool punkrayburley\" true"
                                                    : " \"bool diffuseburley\" true");
        return os.str();
    }

    // subsurface_bsdf as punkraylayered's base: a random walk in an interior
    // medium (pbrt patch 23). Returns the parameters to add (or nothing).
    std::string SubsurfaceBase(const HdMaterialNode2 *n, HdPunkRayMaterialDesc &d) {
        if (!_Is(n, "ND_subsurface_bsdf"))
            return {};
        const float w = std::min(std::max(_Float(*n, "weight", 1), 0.f), 1.f);
        d.baseColor = GfVec3f(0);
        d.baseColorTexture.clear();
        d.mediumName = b.prefix + "_sss";
        d.textures += HdPunkRay_SubsurfaceMedium(d.mediumName, _Color(*n, "color", GfVec3f(0.18f)),
                                              _Color(*n, "radius", GfVec3f(1)),
                                              _Float(*n, "anisotropy", 0));
        std::ostringstream os;
        os << " \"float subsurface\" " << w;
        return os.str();
    }

    // Dielectric reflection over a diffuse base (or over black).
    void Layered(const HdMaterialNode2 &spec, const HdMaterialNode2 *base,
                 HdPunkRayMaterialDesc &d) {
        std::ostringstream os;
        d.type = "punkraylayered";
        if (base)
            DiffuseBase(*base, d);
        else
            d.baseColor = GfVec3f(0);
        Rough(os, spec);
        os << " \"float eta\" " << _Float(spec, "ior", 1.5f);
        const float w = std::min(std::max(_Float(spec, "weight", 1), 0.f), 1.f);
        if (w != 1.f)
            os << " \"float specularweight\" " << w;
        GfVec3f tint = _Clamp01(_Color(spec, "tint", GfVec3f(1)));
        if (tint != GfVec3f(1))
            os << " \"rgb speculartint\" " << HdPunkRay_Rgb(tint);
        os << DiffuseRough(base, "diffuseroughness") << SubsurfaceBase(base, d);
        d.otherParams = os.str();
    }

    // Sheen over a diffuse base (or over nothing): punkraylayered without
    // specular. pbrlib's sheen roughness is the Charlie alpha.
    void Sheen(const HdMaterialNode2 &sheen, const HdMaterialNode2 *base,
               HdPunkRayMaterialDesc &d) {
        std::ostringstream os;
        d.type = "punkraylayered";
        if (base)
            DiffuseBase(*base, d);
        else
            d.baseColor = GfVec3f(0);
        os << " \"float specularweight\" 0 \"float sheenweight\" "
           << std::min(std::max(_Float(sheen, "weight", 1), 0.f), 1.f)
           << " \"rgb sheencolor\" " << HdPunkRay_Rgb(_Clamp01(_Color(sheen, "color", GfVec3f(1))))
           << " \"float sheenroughness\" "
           << std::min(std::max(_Float(sheen, "roughness", 0.3f), 0.f), 1.f)
           << " \"bool sheenontop\" true";
        os << DiffuseRough(base, "diffuseroughness") << SubsurfaceBase(base, d);
        d.otherParams = os.str();
    }

    // MaterialX chiang_hair_bsdf -> pbrt "hair" (pbrt patch 83: per-lobe v, s and
    // tints). A roughness input is (v, s) for its lobe: longitudinal variance
    // and MaterialX's azimuthal s (pbrt's s carries sqrt(pi/8) on top). The
    // helper nodes (chiang_hair_roughness, deon_hair_absorption_from_melanin,
    // chiang_hair_absorption_from_color) are evaluated from their constant
    // inputs; connected inputs below them aren't followed (a warning).
    static bool _HairConst(const HdMaterialNode2 &h, const char *what) {
        if (h.inputConnections.empty())
            return true;
        PUNKRAY_WARN("hdPunkRay: chiang hair: connected inputs on %s aren't followed yet; "
                     "using their values", what);
        return false;
    }

    GfVec2f HairRoughness(const HdMaterialNode2 &n, const std::string &input, GfVec2f def) {
        TfToken out;
        const HdMaterialNode2 *up = b.net.Upstream(n, TfToken(input), &out);
        GfVec2f r = _Vec2(n, input.c_str(), def);
        if (up && _Is(up, "ND_chiang_hair_roughness")) {
            _HairConst(*up, "chiang_hair_roughness");
            const float lr = std::min(std::max(_Float(*up, "longitudinal", 0.1f), 0.001f), 1.f);
            const float ar = std::min(std::max(_Float(*up, "azimuthal", 0.2f), 0.001f), 1.f);
            float v = 0.726f * lr + 0.812f * lr * lr + 3.7f * std::pow(lr, 20.f);
            v *= v;
            const float sv = 0.265f * ar + 1.194f * ar * ar + 5.372f * std::pow(ar, 22.f);
            float scale = 1;
            if (out == TfToken("roughness_TT"))
                scale = _Float(*up, "scale_TT", 0.5f);
            else if (out == TfToken("roughness_TRT"))
                scale = _Float(*up, "scale_TRT", 2.f);
            r = GfVec2f(v * scale * scale, sv);
        } else if (up) {
            PUNKRAY_WARN("hdPunkRay: chiang hair: %s from %s isn't supported; using its value",
                         input.c_str(), up->nodeTypeId.GetText());
        }
        return GfVec2f(std::min(std::max(r[0], 0.001f), 1.f), std::min(std::max(r[1], 0.001f), 1.f));
    }

    GfVec3f HairAbsorption(const HdMaterialNode2 &n) {
        const HdMaterialNode2 *up = b.net.Upstream(n, TfToken("absorption_coefficient"));
        if (up && _Is(up, "ND_deon_hair_absorption_from_melanin")) {
            _HairConst(*up, "deon_hair_absorption_from_melanin");
            // The pigment colours are lin_rec709 (the nodedef's colorspace):
            // to the working space, as Karma converts them.
            const GfVec3f eu = t_workingSpace.FromRec709(
                _Color(*up, "eumelanin_color", GfVec3f(0.657704f, 0.498077f, 0.254107f)));
            const GfVec3f ph = t_workingSpace.FromRec709(
                _Color(*up, "pheomelanin_color", GfVec3f(0.829444f, 0.67032f, 0.349938f)));
            const float c = _Float(*up, "melanin_concentration", 0.25f);
            const float red = _Float(*up, "melanin_redness", 0.5f);
            const float melanin = -std::log(std::max(1.f - c, 1e-4f));
            GfVec3f a;
            for (int i = 0; i < 3; ++i)
                a[i] = std::max(melanin * (1 - red) * -std::log(std::max(eu[i], 1e-6f)) +
                                    melanin * red * -std::log(std::max(ph[i], 1e-6f)),
                                0.f);
            return a;
        }
        if (up && _Is(up, "ND_chiang_hair_absorption_from_color")) {
            _HairConst(*up, "chiang_hair_absorption_from_color");
            const GfVec3f col = _Color(*up, "color", GfVec3f(1));
            const float bn = _Float(*up, "azimuthal_roughness", 0.2f);
            const float b2 = bn * bn, b4 = b2 * b2;
            const float fac = 5.969f - 0.215f * bn + 2.532f * b2 - 10.73f * b2 * bn +
                              5.574f * b4 + 0.245f * b4 * bn;
            GfVec3f a;
            for (int i = 0; i < 3; ++i) {
                const float l = std::log(std::min(std::max(col[i], 0.001f), 1.f)) / fac;
                a[i] = l * l;
            }
            return a;
        }
        if (up)
            PUNKRAY_WARN("hdPunkRay: chiang hair: absorption_coefficient from %s isn't "
                         "supported; using its value", up->nodeTypeId.GetText());
        GfVec3f a = _Color(n, "absorption_coefficient", GfVec3f(0));
        for (int i = 0; i < 3; ++i)
            a[i] = std::max(a[i], 0.f);
        return a;
    }

    void Hair(const HdMaterialNode2 &n, HdPunkRayMaterialDesc &d) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        d.type = "hair";
        d.writeReflectance = false;
        static const char *lobes[3] = {"R", "TT", "TRT"};
        static const GfVec2f defs[3] = {GfVec2f(0.1f), GfVec2f(0.05f), GfVec2f(0.2f)};
        for (int i = 0; i < 3; ++i) {
            const GfVec2f r = HairRoughness(n, std::string("roughness_") + lobes[i], defs[i]);
            os << " \"float v" << lobes[i] << "\" " << r[0] << " \"float s" << lobes[i]
               << "\" " << r[1] * 0.626657069f;
            const GfVec3f t = _Color(n, (std::string("tint_") + lobes[i]).c_str(), GfVec3f(1));
            if (t != GfVec3f(1))
                os << " \"rgb tint" << lobes[i] << "\" "
                   << HdPunkRay_Rgb(GfVec3f(std::max(t[0], 0.f), std::max(t[1], 0.f),
                                            std::max(t[2], 0.f)));
        }
        // cuticle_angle 0..1 -> MaterialX's alpha = c pi - pi/2; pbrt tilts the
        // other way, so its alpha (degrees) is the negative.
        const float alpha = -(_Float(n, "cuticle_angle", 0.5f) - 0.5f) * 180.f;
        os << " \"float eta\" " << _Float(n, "ior", 1.55f) << " \"float alpha\" " << alpha
           << " \"rgb sigma_a\" " << HdPunkRay_Rgb(HairAbsorption(n));
        d.otherParams = os.str();
    }

    void Map(const HdMaterialNode2 *n, HdPunkRayMaterialDesc &d) {
        std::ostringstream os;
        n = ThroughVdf(n);
        bool refl = false, trans = false;
        if (!n) {
            d.type = "diffuse";
            d.baseColor = GfVec3f(0);
        } else if (_Is(n, "ND_layer_bsdf")) {
            const HdMaterialNode2 *top = ThroughVdf(b.net.Upstream(*n, TfToken("top")));
            const HdMaterialNode2 *base = ThroughVdf(b.net.Upstream(*n, TfToken("base")));
            bool br = false, bt = false;
            if (IsDielectric(top, &refl, &trans) && refl) {
                if (!base || IsDiffuse(base)) {
                    Layered(*top, base, d);
                } else if (IsDielectric(base, &br, &bt) && bt) {
                    // Reflection on top of transmission: one glass interface.
                    // MaterialX layering also scales the transmission by the
                    // top's 1 - w E_R(wo), on top of the T lobe's own
                    // Fresnel (as Typhoon does): pbrt patch 17.
                    d.type = "dielectric";
                    // Transmission at the base's roughness, reflection at the
                    // top's when they differ.
                    Rough(os, *base);
                    {
                        const GfVec2f ta = _Vec2(*top, "roughness", GfVec2f(0.05f));
                        const GfVec2f ba = _Vec2(*base, "roughness", GfVec2f(0.05f));
                        if (ta != ba)
                            os << " \"float punkrayreflectionuroughness\" " << std::max(ta[0], 0.f)
                               << " \"float punkrayreflectionvroughness\" " << std::max(ta[1], 0.f);
                    }
                    os << " \"float eta\" " << _Float(*top, "ior", 1.5f) << " \"float punkraytopweight\" "
                       << std::min(std::max(_Float(*top, "weight", 1), 0.f), 1.f);
                    DielectricFilm(os, Film(*top) > 0 ? *top : *base);
                    const GfVec3f tint =
                        _Clamp01(_Color(*base, "tint", GfVec3f(1)) * _Float(*base, "weight", 1));
                    if (tint != GfVec3f(1))
                        os << " \"rgb transmissiontint\" " << HdPunkRay_Rgb(tint);
                    d.otherParams = os.str();
                } else if (_Is(base, "ND_conductor_bsdf")) {
                    d.type = "coatedconductor";
                    d.writeReflectance = false;
                    GfVec2f ia = _Vec2(*top, "roughness", GfVec2f(0.05f));
                    GfVec2f ca = _Vec2(*base, "roughness", GfVec2f(0.05f));
                    os << " \"float interface.uroughness\" " << ia[0]
                       << " \"float interface.vroughness\" " << ia[1]
                       << " \"float interface.eta\" " << _Float(*top, "ior", 1.5f)
                       << " \"float conductor.uroughness\" " << ca[0]
                       << " \"float conductor.vroughness\" " << ca[1]
                       << " \"rgb conductor.eta\" "
                       << HdPunkRay_Rgb(_Color(*base, "ior", GfVec3f(0.183f, 0.421f, 1.373f)))
                       << " \"rgb conductor.k\" "
                       << HdPunkRay_Rgb(_Color(*base, "extinction", GfVec3f(3.424f, 2.346f, 1.770f)))
                       << " \"bool remaproughness\" false"
                       // MaterialX's layer absorbs nothing. pbrt's coat does (thickness, .01
                       // by default) and stops after 10 bounces: together up to 24% dark.
                       << " \"float thickness\" 1e-6 \"integer maxdepth\" 1000";
                    d.otherParams = os.str();
                } else {
                    Map(base, d);
                }
            } else if (_Is(top, "ND_sheen_bsdf") && (!base || IsDiffuse(base))) {
                Sheen(*top, base, d);
            } else if (_Is(top, "ND_sheen_bsdf")) {
                Map(base, d);  // sheen over anything else: not translated
            } else {
                Map(top ? top : base, d);
            }
        } else if (_Is(n, "ND_mix_bsdf")) {
            const float mix = _Float(*n, "mix", 0);
            const HdMaterialNode2 *fg = b.net.Upstream(*n, TfToken("fg"));
            const HdMaterialNode2 *bg = b.net.Upstream(*n, TfToken("bg"));
            Map(mix >= 0.5f ? (fg ? fg : bg) : (bg ? bg : fg), d);
        } else if (_Is(n, "ND_add_bsdf")) {
            const HdMaterialNode2 *a = b.net.Upstream(*n, TfToken("in1"));
            Map(a ? a : b.net.Upstream(*n, TfToken("in2")), d);
        } else if (_Is(n, "ND_chiang_hair_bsdf")) {
            Hair(*n, d);
        } else if (_Is(n, "ND_sheen_bsdf")) {
            Sheen(*n, nullptr, d);
        } else if (_Is(n, "ND_subsurface_bsdf")) {
            d.type = "punkraylayered";
            d.otherParams = " \"float specularweight\" 0" + SubsurfaceBase(n, d);
        } else if (IsDiffuse(n)) {
            d.type = "diffuse";
            DiffuseBase(*n, d);
            d.otherParams = DiffuseRough(n, "roughness");
        } else if (_Is(n, "ND_translucent_bsdf")) {
            d.type = "diffusetransmission";
            d.baseColor = GfVec3f(0);
            os << " \"rgb transmittance\" "
               << HdPunkRay_Rgb(_Clamp01(_Color(*n, "color", GfVec3f(1)) * _Float(*n, "weight", 1)));
            d.otherParams = os.str();
        } else if (_Is(n, "ND_conductor_bsdf") && Film(*n) > 0) {
            // Thin film on a conductor: punkraylayered's metal lobe alone
            // (pbrt patch 28: the film over a complex-index substrate).
            d.type = "punkraylayered";
            d.writeReflectance = false;
            Rough(os, *n);
            os << " \"float specularweight\" 0 \"float metalweight\" 1"
               << " \"rgb metaleta\" " << HdPunkRay_Rgb(_Color(*n, "ior", GfVec3f(0.183f, 0.421f, 1.373f)))
               << " \"rgb metalk\" " << HdPunkRay_Rgb(_Color(*n, "extinction", GfVec3f(3.424f, 2.346f, 1.770f)));
            MetalWeightAndFilm(os, *n);
            d.otherParams = os.str();
        } else if (_Is(n, "ND_generalized_schlick_bsdf") && Film(*n) > 0) {
            // Thin film on a Schlick metal: the F82-tint metal lobe (color0,
            // color82; color90 and exponent are taken as 1 and 5).
            d.type = "punkraylayered";
            d.writeReflectance = false;
            Rough(os, *n);
            os << " \"float specularweight\" 0 \"float metalweight\" 1"
               << " \"rgb metalf0\" " << HdPunkRay_Rgb(_Clamp01(_Color(*n, "color0", GfVec3f(1))))
               << " \"rgb metalf82\" " << HdPunkRay_Rgb(_Clamp01(_Color(*n, "color82", GfVec3f(1))));
            MetalWeightAndFilm(os, *n);
            d.otherParams = os.str();
        } else if (_Is(n, "ND_conductor_bsdf")) {
            d.type = "conductor";
            d.writeReflectance = false;
            Rough(os, *n);
            os << " \"rgb eta\" " << HdPunkRay_Rgb(_Color(*n, "ior", GfVec3f(0.183f, 0.421f, 1.373f)))
               << " \"rgb k\" " << HdPunkRay_Rgb(_Color(*n, "extinction", GfVec3f(3.424f, 2.346f, 1.770f)));
            d.otherParams = os.str();
        } else if (_Is(n, "ND_generalized_schlick_bsdf")) {
            // A conductor whose normal-incidence reflectance is color0.
            d.type = "conductor";
            d.baseColor = _Color(*n, "color0", GfVec3f(1)) * _Float(*n, "weight", 1);
            Rough(os, *n);
            d.otherParams = os.str();
        } else if (IsDielectric(n, &refl, &trans)) {
            if (trans) {
                d.type = "dielectric";
                Rough(os, *n);
                os << " \"float eta\" " << _Float(*n, "ior", 1.5f);
                DielectricFilm(os, *n);
                d.otherParams = os.str();
            } else {
                Layered(*n, nullptr, d);
            }
        } else {
            PUNKRAY_WARN("hdPunkRay: unsupported MaterialX BSDF node %s, using diffuse",
                    n->nodeTypeId.GetText());
            d.type = "diffuse";
            d.baseColor = GfVec3f(0.18f);
        }
    }

    // Emission of an EDF graph: uniform_edf color; generalized_schlick_edf
    // scales its base by its cosine-weighted hemispherical average,
    // color0 + (color90 - color0) * 2 / ((e + 1)(e + 2)).
    GfVec3f Edf(const HdMaterialNode2 *n) {
        if (_Is(n, "ND_uniform_edf"))
            return _Color(*n, "color", GfVec3f(1));
        if (_Is(n, "ND_generalized_schlick_edf")) {
            const GfVec3f c0 = _Color(*n, "color0", GfVec3f(1));
            const GfVec3f c90 = _Color(*n, "color90", GfVec3f(1));
            const float e = std::max(_Float(*n, "exponent", 5), 0.f);
            const GfVec3f avg = c0 + (c90 - c0) * (2.f / ((e + 1) * (e + 2)));
            const GfVec3f base = Edf(b.net.Upstream(*n, TfToken("base")));
            return GfVec3f(avg[0] * base[0], avg[1] * base[1], avg[2] * base[2]);
        }
        if (_Is(n, "ND_add_edf"))
            return Edf(b.net.Upstream(*n, TfToken("in1"))) + Edf(b.net.Upstream(*n, TfToken("in2")));
        return GfVec3f(0);
    }

    // Returns false when `surf` isn't an ND_surface / ND_surface_unlit.
    bool MapSurface(const HdMaterialNode2 &surf, HdPunkRayMaterialDesc &d) {
        const std::string &type = surf.nodeTypeId.GetString();
        if (TfStringStartsWith(type, "ND_surface_unlit")) {
            d.type = "diffuse";
            d.baseColor = GfVec3f(0);
            d.emission = _Color(surf, "emission_color", GfVec3f(1)) * _Float(surf, "emission", 1);
            d.opacity = _Float(surf, "opacity", 1);
            return true;
        }
        if (type != "ND_surface")
            return false;
        Map(b.net.Upstream(surf, TfToken("bsdf")), d);
        // absorption_vdf / anisotropic_vdf: coefficients per unit length.
        if (d.type == "dielectric" &&
            (_Is(vdf, "ND_absorption_vdf") || _Is(vdf, "ND_anisotropic_vdf"))) {
            GfVec3f sigA = _Color(*vdf, "absorption", GfVec3f(0));
            GfVec3f sigS = _Is(vdf, "ND_anisotropic_vdf") ? _Color(*vdf, "scattering", GfVec3f(0))
                                                          : GfVec3f(0);
            const float g = _Is(vdf, "ND_anisotropic_vdf") ? _Float(*vdf, "anisotropy", 0) : 0;
            d.mediumName = b.prefix + "_interior";
            std::ostringstream m;
            m << "MakeNamedMedium " << HdPunkRay_Quote(d.mediumName)
              << " \"string type\" \"homogeneous\"" << _MediumSpectrum("sigma_a", sigA)
              << _MediumSpectrum("sigma_s", sigS) << " \"float scale\" 1 \"float g\" "
              << std::min(std::max(g, -0.99f), 0.99f) << "\n";
            d.textures += m.str();
        }
        d.emission = Edf(b.net.Upstream(surf, TfToken("edf")));
        d.opacity = _Float(surf, "opacity", 1);
        d.opacityTexture = b.Texture(surf, "opacity", false);
        return true;
    }
};

// ---------------------------------------------------------------------------
// CLOSUREPLAN C6: a graph of pbrlib nodes (HdPunkRay_ExpandClosures) as the text of pbrt's
// "punkrayclosure" (util/punkrayclosure.h in the pbrt fork): the same nodes under the same names, in
// the same order. Inputs left out take MaterialX's defaults there.

struct _ClosureWriter {
    _Builder &b;
    std::string text = {};
    std::vector<std::string> inputTextures = {};  // $0, $1, ...
    bool seeThrough = false;  // light can get in: glass, a leaf, subsurface
    bool refracts = false;
    std::vector<std::string> notes = {};

    // What light finds inside the object: pbrt has one medium per shape. The one with the largest
    // weight is taken.
    struct Inside {
        const HdMaterialNode2 *node;
        float weight, under;
    };
    std::vector<Inside> inside = {};

    struct Unsupported { std::string what; };

    // OpenPBR's and Standard Surface's colors are what is seen through the surface's own gloss (OpenPBR 1.1: E =
    // (1 - E_spec) C), so in a walk the albedo below is higher: "internal_reflection" in pbrt's closures.
    bool observed = false;
    float under = 0;  // the share of diffuse light from below that the gloss above sends back

    static float InternalReflection(float ior) {
        // Fresnel for light inside, over a cosine-weighted hemisphere.
        double sum = 0;
        const int n = 2000;
        for (int i = 0; i < n; ++i) {
            const double c = (i + .5) / n, s2 = (1 - c * c) * ior * ior;
            double f = 1;
            if (s2 < 1) {
                const double t = std::sqrt(1 - s2), p = (t - ior * c) / (t + ior * c), q = (c - ior * t) / (c + ior * t);
                f = (p * p + q * q) / 2;
            }
            sum += 2 * c * f / n;
        }
        return float(sum);
    }

    // The color that a color seen through the gloss needs below it.
    static GfVec3f Below(GfVec3f c, float k) {
        for (int i = 0; i < 3; ++i)
            c[i] = std::min(std::max(c[i], 0.f), 1.f), c[i] /= 1 - k * (1 - c[i]);
        return c;
    }

    std::string InsideIn() const { return under > 1e-4f ? " internal_reflection=" + Number(under) : std::string(); }

    enum class Kind { Float, Color, Vector };

    int count = 0;
    std::map<std::string, std::string> done = {}, textures = {};

    void Note(const std::string &s) {
        if (std::find(notes.begin(), notes.end(), s) == notes.end())
            notes.push_back(s);
    }

    static std::string Number(float v) { return TfStringPrintf("%.9g", std::isfinite(v) ? v : 0.f); }

    static bool Connected(const HdMaterialNode2 &n, const char *input) {
        auto c = n.inputConnections.find(TfToken(input));
        return c != n.inputConnections.end() && !c->second.empty();
    }

    std::string TextureInput(const std::string &tex) {
        inputTextures.push_back(tex);
        return "$" + std::to_string(inputTextures.size() - 1);
    }

    // The closure's text and its textures. Only those the text names: a weight that went into the color, say, is left
    // over, and pbrt stops at a parameter that nothing uses.
    std::string Closure(const std::string &out) const {
        const std::string all = text + out;
        std::string s = " \"string closure\" " + HdPunkRay_Quote(all);
        for (size_t i = 0; i < inputTextures.size(); ++i) {
            const std::string name = std::to_string(i), ref = "$" + name;
            for (size_t p = all.find(ref); p != std::string::npos; p = all.find(ref, p + 1)) {
                const size_t end = p + ref.size();
                if (end < all.size() && all[end] >= '0' && all[end] <= '9')
                    continue;  // $1 in $12
                s += " \"texture input" + name + "\" " + HdPunkRay_Quote(inputTextures[i]);
                break;
            }
        }
        return s;
    }

    // GGX alphas. A roughness image without anisotropy stays an image, squared.
    std::string Roughness(const HdMaterialNode2 &n) {
        const HdMaterialNode2 *up = b.net.Upstream(n, TfToken("roughness"));
        if ((_Is(up, "ND_open_pbr_anisotropy") || _Is(up, "ND_roughness_anisotropy")) &&
            !Connected(*up, "anisotropy") && _Float(*up, "anisotropy", 0) == 0) {
            std::string tex = b.Texture(*up, "roughness", false, nullptr, true);
            if (tex.empty()) {
                const float r = _Float(*up, "roughness", 0);
                return Number(r * r);
            }
            if (!b.alphaTextures.count(tex)) {
                const _Builder::Val v{tex, GfVec3f(1)};
                tex = b.Mul(v, v, false, "roughsq").tex;
            }
            return TextureInput(tex);
        }
        const std::string tex = b.Texture(n, "roughness", false);
        if (tex.empty())
            return {};
        Note("a varying roughness is the same in both directions (its anisotropy is left out)");
        return TextureInput(tex);
    }

    // An input as " key=value", or nothing where the default holds.
    std::string In(const HdMaterialNode2 &n, const char *input, Kind kind) {
        const TfToken name(input);
        std::string value;
        auto c = n.inputConnections.find(name);
        if (c != n.inputConnections.end() && !c->second.empty()) {
            const std::string key = c->second[0].upstreamNode.GetString() + "." +
                                    c->second[0].upstreamOutputName.GetString() +
                                    (kind == Kind::Color ? "|c" : kind == Kind::Vector ? "|v" : "|f");
            auto t = textures.find(key);
            if (t != textures.end())
                value = t->second;
            else {
                if (kind == Kind::Vector)
                    value = name == "roughness" ? Roughness(n) : std::string();
                else {
                    const std::string tex = b.Texture(n, input, kind == Kind::Color);
                    if (!tex.empty())
                        value = TextureInput(tex);
                }
                if (value.empty())
                    Note(std::string(input) + " can't vary here, or its graph can't be followed; using the input's value");
                textures[key] = value;
            }
        }
        if (value.empty()) {
            const VtValue v = _Param(n, input);
            if (v.IsEmpty())
                return {};
            if (kind == Kind::Float)
                value = Number(_Float(n, input, 0));
            else if (v.IsHolding<GfVec2f>() || v.IsHolding<GfVec2d>()) {
                const GfVec2f r = _Vec2(n, input, GfVec2f(0.f));
                value = Number(r[0]) + "," + Number(r[1]);
            } else {
                const GfVec3f r = _Color(n, input, GfVec3f(0.f));
                value = r[0] == r[1] && r[1] == r[2] ? Number(r[0])
                                                     : Number(r[0]) + "," + Number(r[1]) + "," + Number(r[2]);
            }
        }
        return std::string(" ") + input + "=" + value;
    }

    std::string Choice(const HdMaterialNode2 &n, const char *input) {
        const VtValue v = _Param(n, input);
        if (v.IsEmpty())
            return {};
        const std::string s = v.IsHolding<bool>() ? (v.UncheckedGet<bool>() ? "true" : "false") : _String(n, input, "");
        return s.empty() ? std::string() : std::string(" ") + input + "=" + s;
    }

    std::string aov;  // of the node being written

    std::string Emit(const std::string &type, const std::string &args) {
        const std::string name = "n" + std::to_string(count++);
        text += name + " = " + type + args + "; ";
        return name;
    }

    // An input that is the same everywhere.
    static bool Constant(const HdMaterialNode2 &n, const char *input, float def, float *v) {
        if (Connected(n, input))
            return false;
        *v = _Float(n, input, def);
        return true;
    }

    std::string Child(const HdMaterialNode2 &n, const char *input, bool bottom, float weight) {
        SdfPath path;
        const HdMaterialNode2 *up = b.net.Upstream(n, TfToken(input), nullptr, &path);
        return up ? Node(path, *up, bottom, weight) : std::string("none");
    }

    // Node n's name in the text. bottom: nothing of the surface lies below it, so a volume there is
    // the object's inside. weight: at most this share of the light meets it (constants only).
    std::string Node(const SdfPath &path, const HdMaterialNode2 &n, bool bottom, float weight) {
        const std::string key = path.GetString() + (bottom ? "|b" : "") + (under > 0 ? "|" + Number(under) : "");
        auto it = done.find(key);
        if (it != done.end())
            return it->second;
        // The light-path AOV that gets what this lobe reflects: coat for the coat of MaterialX's surface shaders
        // (its nodes keep their names), or the node's own pbrt:aov: coat, sheen or specular, or any other name, a label
        // for light path expressions (coat.varnish: both).
        std::string own = _String(n, "pbrt:aov", ""), part = own.substr(0, own.find('.'));
        if (part == "coat" || part == "sheen" || part == "specular")
            own = own.size() > part.size() ? own.substr(part.size() + 1) : std::string();
        else
            part = path.GetName().find("coat_bsdf") != std::string::npos ? "coat" : "";
        for (char c : own)
            if (!isalnum((unsigned char)c) && c != '_' && c != '-') {
                Note("pbrt:aov \"" + own + "\": a name has letters, digits, _ and - only; left out");
                own.clear();
                break;
            }
        aov = part.empty() && own.empty() ? std::string() : " aov=" + part + (own.empty() ? "" : "." + own);
        const std::string name = Write(n, bottom, weight);
        done[key] = name;
        return name;
    }

    std::string Write(const HdMaterialNode2 &n, bool bottom, float weight) {
        const std::string &t = n.nodeTypeId.GetString();
        auto is = [&](const char *prefix) { return TfStringStartsWith(t, prefix); };
        float w = 1;
        if (is("ND_mix_bsdf") || is("ND_mix_edf") || is("ND_mix_vdf")) {
            float m;
            if (Constant(n, "mix", 0, &m)) {
                if (m <= 0)
                    return Child(n, "bg", bottom, weight);
                if (m >= 1)
                    return Child(n, "fg", bottom, weight);
            } else
                m = .5f;
            const std::string fg = Child(n, "fg", bottom, weight * m), bg = Child(n, "bg", bottom, weight * (1 - m));
            return Emit("mix", " fg=" + fg + " bg=" + bg + In(n, "mix", Kind::Float));
        }
        if (is("ND_add_bsdf") || is("ND_add_edf") || is("ND_add_vdf")) {
            const std::string x = Child(n, "in1", bottom, weight), y = Child(n, "in2", bottom, weight);
            return Emit("add", " in1=" + x + " in2=" + y);
        }
        if (is("ND_multiply_bsdf") || is("ND_multiply_edf") || is("ND_multiply_vdf")) {
            const bool color = TfStringEndsWith(t, "C");
            if (!Connected(n, "in2")) {
                const GfVec3f c = color ? _Color(n, "in2", GfVec3f(1)) : GfVec3f(_Float(n, "in2", 1));
                if (c == GfVec3f(1))
                    return Child(n, "in1", bottom, weight);
            }
            const std::string x = Child(n, "in1", bottom, weight);
            // (Always a color to pbrt: a float is one in all three.)
            return Emit("multiply", " in1=" + x + In(n, "in2", color ? Kind::Color : Kind::Float));
        }
        if (is("ND_layer_vdf")) {
            if (bottom) {
                const HdMaterialNode2 *vdf = b.net.Upstream(n, TfToken("base"));
                if (vdf && weight > 0)
                    inside.push_back({vdf, weight, 0});
                return Child(n, "top", bottom, weight);
            }
            const std::string top = Child(n, "top", false, weight), base = Child(n, "base", false, weight);
            return base == "none" ? top : Emit("layer", " top=" + top + " base=" + base);
        }
        if (is("ND_layer_bsdf")) {
            const float before = under;
            // (OpenPBR's gloss is a mix with and without a thin film.)
            auto lobe = [&](const char *input) {
                const HdMaterialNode2 *l = b.net.Upstream(n, TfToken(input));
                while (_Is(l, "ND_layer_vdf") || _Is(l, "ND_mix_bsdf"))
                    l = b.net.Upstream(*l, TfToken(_Is(l, "ND_layer_vdf") ? "top" : _Float(*l, "mix", 0) >= 1 ? "fg" : "bg"));
                return l;
            };
            const HdMaterialNode2 *gloss = lobe("top");
            if (observed && _Is(gloss, "ND_generalized_schlick_bsdf"))
                under = 0;
            else if (observed && _Is(gloss, "ND_dielectric_bsdf"))
                under = std::min(std::max(_Float(*gloss, "weight", 1), 0.f), 1.f) *
                        InternalReflection(std::max(_Float(*gloss, "ior", 1.5f), 1.f));
            // Glass whose two lobes differ in roughness: closures have one border there.
            const HdMaterialNode2 *through = lobe("base");
            if (_Is(gloss, "ND_dielectric_bsdf") && _Is(through, "ND_dielectric_bsdf") &&
                _String(*through, "scatter_mode", "R") == "T" && _Float(*through, "weight", 1) > 0 &&
                !Connected(*gloss, "roughness") && !Connected(*through, "roughness")) {
                const GfVec2f d = _Vec2(*gloss, "roughness", GfVec2f(.05f)) - _Vec2(*through, "roughness", GfVec2f(.05f));
                if (std::abs(d[0]) + std::abs(d[1]) > 1e-3f)
                    throw Unsupported{"a different roughness for what glass reflects and lets through"};
            }
            const std::string base = Child(n, "base", bottom, weight);
            under = before;
            const std::string top = Child(n, "top", bottom && base == "none", weight);
            return top == "none" ? base : base == "none" ? top : Emit("layer", " top=" + top + " base=" + base);
        }

        // EDFs.
        if (is("ND_uniform_edf"))
            return Emit("uniform", In(n, "color", Kind::Color));
        if (is("ND_conical_edf"))
            return Emit("conical", In(n, "color", Kind::Color) + In(n, "inner_angle", Kind::Float) +
                                       In(n, "outer_angle", Kind::Float));
        if (is("ND_generalized_schlick_edf")) {
            const std::string base = Child(n, "base", bottom, weight);
            return Emit("generalized_schlick_edf", In(n, "color0", Kind::Color) + In(n, "color90", Kind::Color) +
                                                       In(n, "exponent", Kind::Float) + " base=" + base);
        }

        // VDFs between layers.
        if (is("ND_absorption_vdf"))
            return Emit("absorption", In(n, "absorption", Kind::Vector));
        if (is("ND_anisotropic_vdf")) {
            if (!Connected(n, "absorption") && !Connected(n, "scattering") &&
                _Color(n, "absorption", GfVec3f(0)) == GfVec3f(0) && _Color(n, "scattering", GfVec3f(0)) == GfVec3f(0))
                return "none";
            return Emit("anisotropic", In(n, "absorption", Kind::Vector) + In(n, "scattering", Kind::Vector) +
                                           In(n, "anisotropy", Kind::Float));
        }

        // BSDFs. (One of weight 0 isn't there.)
        if (Constant(n, "weight", 1, &w) && w <= 0)
            return "none";
        const float share = weight * std::min(w, 1.f);
        const std::string weightIn = In(n, "weight", Kind::Float);
        const std::string film = Connected(n, "thinfilm_thickness") || _Float(n, "thinfilm_thickness", 0) > 0
                                     ? In(n, "thinfilm_thickness", Kind::Float) + In(n, "thinfilm_ior", Kind::Float)
                                     : std::string();
        const std::string facets = film + Choice(n, "retroreflective") + Choice(n, "distribution");
        const bool transmits = _String(n, "scatter_mode", "R").find('T') != std::string::npos;
        // Glass on top of something (LAMA's dielectric over a diffuse): the light that its surface lets
        // through goes on to what lies below by itself, so the transmitting lobe has nothing to add.
        const bool covers = transmits && !bottom;
        if (covers && _String(n, "scatter_mode", "R") == "T") {
            if (Connected(n, "tint") || _Color(n, "tint", GfVec3f(1)) != GfVec3f(1))
                Note("the transmission tint of glass on top of other layers is left out; its absorption isn't");
            return "none";
        }
        const std::string mode = covers ? " scatter_mode=R" : Choice(n, "scatter_mode");
        // Seen through a gloss, the color is weight x color (OpenPBR), not a part w of the surface.
        if (is("ND_oren_nayar_diffuse_bsdf") && under > 0 && (Connected(n, "weight") || w != 1)) {
            const _Builder::Val c = b.Mul(b.In(n, "color", true, _Color(n, "color", GfVec3f(.18f))),
                                                  b.In(n, "weight", false, GfVec3f(_Float(n, "weight", 1))), true, "seen");
            const GfVec3f v = c.c;
            return Emit("oren_nayar_diffuse", aov + " color=" + (c.tex.empty() ? Number(v[0]) + "," + Number(v[1]) + "," + Number(v[2])
                                                                         : TextureInput(c.tex)) +
                                                  In(n, "roughness", Kind::Float) + InsideIn());
        }
        if (is("ND_oren_nayar_diffuse_bsdf"))
            return Emit("oren_nayar_diffuse", weightIn + In(n, "color", Kind::Color) + In(n, "roughness", Kind::Float) + InsideIn() + aov);
        if (is("ND_burley_diffuse_bsdf"))
            return Emit("burley_diffuse", weightIn + In(n, "color", Kind::Color) + In(n, "roughness", Kind::Float) + InsideIn() + aov);
        if (is("ND_translucent_bsdf")) {
            seeThrough = true;
            // A leaf of OpenPBR or Standard Surface has their gloss on both sides.
            return Emit("translucent", weightIn + aov + In(n, "color", Kind::Color) + InsideIn() +
                                           (under > 1e-4f ? " back_reflection=" + Number(under) : std::string()));
        }
        if (is("ND_dielectric_bsdf")) {
            seeThrough |= transmits && bottom, refracts |= transmits && bottom;
            return Emit("dielectric", weightIn + In(n, "tint", Kind::Color) + In(n, "ior", Kind::Float) +
                                          In(n, "roughness", Kind::Vector) + facets + mode + aov);
        }
        if (is("ND_conductor_bsdf"))
            return Emit("conductor", weightIn + In(n, "ior", Kind::Color) + In(n, "extinction", Kind::Color) +
                                         In(n, "roughness", Kind::Vector) + facets + aov);
        if (is("ND_generalized_schlick_bsdf")) {
            seeThrough |= transmits && bottom, refracts |= transmits && bottom;
            return Emit("generalized_schlick", weightIn + In(n, "color0", Kind::Color) + In(n, "color82", Kind::Color) +
                                                   In(n, "color90", Kind::Color) + In(n, "exponent", Kind::Float) +
                                                   In(n, "roughness", Kind::Vector) + facets + mode + aov);
        }
        if (is("ND_subsurface_bsdf")) {
            const GfVec3f r = _Color(n, "radius", GfVec3f(1));
            if (!Connected(n, "radius") && std::max({r[0], r[1], r[2]}) <= 0)  // (no way in: a diffuse surface)
                return Emit("oren_nayar_diffuse", weightIn + In(n, "color", Kind::Color) + InsideIn() + aov);
            seeThrough = true;
            inside.push_back({&n, share, under});
            // (Color, radius and anisotropy are the medium's: Interior.)
            return Emit("subsurface", weightIn + aov);
        }
        if (is("ND_sheen_bsdf"))
            return Emit("sheen", weightIn + In(n, "color", Kind::Color) + In(n, "roughness", Kind::Float) + Choice(n, "mode") + aov);
        throw Unsupported{t};
    }

    // The medium inside the object, if any.
    void Interior(HdPunkRayMaterialDesc *d) {
        const Inside *most = nullptr;
        for (const Inside &i : inside) {
            const bool sss = _Is(i.node, "ND_subsurface_bsdf");
            if (!sss && _Color(*i.node, "absorption", GfVec3f(0)) == GfVec3f(0) &&
                _Color(*i.node, "scattering", GfVec3f(0)) == GfVec3f(0) && !Connected(*i.node, "absorption") &&
                !Connected(*i.node, "scattering"))
                continue;
            if (most && most->node != i.node)
                Note("the object has more than one kind of inside (subsurface, colored glass); pbrt takes the one with the "
                     "largest weight");
            if (!most || i.weight > most->weight)
                most = &i;
        }
        if (!most)
            return;
        const HdMaterialNode2 &n = *most->node;
        for (const char *input : {"color", "radius", "anisotropy", "absorption", "scattering"})
            if (Connected(n, input))
                Note(std::string(input) + " of the object's inside can't vary; using the input's value");
        if (_Is(&n, "ND_subsurface_bsdf")) {
            d->mediumName = b.prefix + "_sss";
            d->textures += HdPunkRay_SubsurfaceMedium(d->mediumName, Below(_Color(n, "color", GfVec3f(0.18f)), most->under),
                                                   _Color(n, "radius", GfVec3f(1)), _Float(n, "anisotropy", 0));
            return;
        }
        d->mediumName = b.prefix + "_interior";
        GfVec3f a = _Color(n, "absorption", GfVec3f(0)), s = _Color(n, "scattering", GfVec3f(0));
        for (int i = 0; i < 3; ++i)
            a[i] = std::max(a[i], 0.f), s[i] = std::max(s[i], 0.f);
        d->textures += "MakeNamedMedium " + HdPunkRay_Quote(d->mediumName) + " \"string type\" \"homogeneous\"" +
                       _MediumSpectrum("sigma_a", a) + _MediumSpectrum("sigma_s", s) + " \"float scale\" 1 \"float g\" " +
                       Number(std::min(std::max(_Float(n, "anisotropy", 0), -0.99f), 0.99f)) + "\n";
    }

    // Emission that is one color in all directions and places: no texture needed.
    bool PlainEmission(const HdMaterialNode2 *n, GfVec3f *c) {
        *c = GfVec3f(0);
        if (!n)
            return true;
        const std::string &t = n->nodeTypeId.GetString();
        auto child = [&](const char *input, GfVec3f *v) { return PlainEmission(b.net.Upstream(*n, TfToken(input)), v); };
        if (_Is(n, "ND_uniform_edf")) {
            *c = _Color(*n, "color", GfVec3f(1));
            return !Connected(*n, "color");
        }
        GfVec3f x, y;
        float m;
        if (_Is(n, "ND_multiply_edf")) {
            if (Connected(*n, "in2") || !child("in1", &x))
                return false;
            *c = GfCompMult(x, TfStringEndsWith(t, "C") ? _Color(*n, "in2", GfVec3f(1)) : GfVec3f(_Float(*n, "in2", 1)));
            return true;
        }
        if (_Is(n, "ND_add_edf")) {
            if (!child("in1", &x) || !child("in2", &y))
                return false;
            *c = x + y;
            return true;
        }
        if (_Is(n, "ND_mix_edf") && Constant(*n, "mix", 0, &m)) {
            m = std::min(std::max(m, 0.f), 1.f);
            if ((m > 0 && !child("fg", &x)) || (m < 1 && !child("bg", &y)))
                return false;
            *c = x * m + y * (1 - m);
            return true;
        }
        return false;
    }
};

}  // namespace

// Karma's hmtlxcomplementcolor: the same luminance, chromaticity mirrored
// through the D65 white point (grey stays grey).
static GfVec3f _ComplementColor(const GfVec3f &c)
{
    const float X = 0.412391f * c[0] + 0.357584f * c[1] + 0.180481f * c[2];
    const float Y = 0.212639f * c[0] + 0.715169f * c[1] + 0.0721923f * c[2];
    const float Z = 0.0193308f * c[0] + 0.119195f * c[1] + 0.950532f * c[2];
    const float s = X + Y + Z;
    if (s == 0)
        return GfVec3f(0);
    const float x = 2 * 0.3127f - X / s, y = 2 * 0.329f - Y / s;
    if (y <= 0)
        return GfVec3f(0);
    const float X2 = x * Y / y, Z2 = (1 - x - y) * Y / y;
    return GfVec3f(3.24097f * X2 - 1.53738f * Y - 0.498611f * Z2,
                   -0.969244f * X2 + 1.87597f * Y + 0.0415551f * Z2,
                   0.0556301f * X2 - 0.203977f * Y + 1.05697f * Z2);
}

// Karma's ND_blackbody (linear Rec.709 by kelvin), measured from Karma CPU
// (Houdini 22.0.508) on unlit quads, 2026-11-25. It has MaterialX's chromaticity
// from ~2000 K up but not its luminance-1 normalization: the luminance grows
// about as T^4 until the largest channel reaches 20, which then caps it.
static const float _karmaBlackbody[][4] = {
    {0, 0, 0, 0}, {100, 8.88109e-06, -8.9407e-07, -5.96046e-08},
    {200, 0.000138283, -1.20401e-05, -1.01328e-06},
    {300, 0.000679016, -5.10812e-05, -5.126e-06},
    {400, 0.00208092, -0.000131011, -1.62721e-05},
    {500, 0.00492096, -0.000246048, -4.01139e-05},
    {600, 0.00988007, -0.000359058, -8.38041e-05},
    {700, 0.0177155, -0.000387907, -0.000156522}, {800, 0.0292206, -0.000193834, -0.000269175},
    {900, 0.0451965, 0.000432014, -0.000434875}, {1000, 0.0664673, 0.0017786, -0.000668049},
    {1100, 0.0938721, 0.00422668, -0.000985146}, {1200, 0.128052, 0.00826263, -0.00140667},
    {1300, 0.169678, 0.0144882, -0.00195122}, {1400, 0.21936, 0.0236206, -0.00264359},
    {1500, 0.277344, 0.0365295, -0.00350952}, {1600, 0.344238, 0.0541992, -0.00457382},
    {1700, 0.420898, 0.0772095, -0.00517654}, {1800, 0.508789, 0.105469, -0.00355148},
    {1900, 0.607422, 0.140747, -0.000140071}, {2000, 0.717773, 0.18396, 0.00570679},
    {2100, 0.84082, 0.235962, 0.0147324}, {2200, 0.977051, 0.297607, 0.0278015},
    {2300, 1.12695, 0.369873, 0.0457458}, {2400, 1.29297, 0.454102, 0.0696411},
    {2500, 1.47363, 0.550781, 0.100586}, {2600, 1.67188, 0.661621, 0.139893},
    {2700, 1.8877, 0.787598, 0.188721}, {2800, 2.12109, 0.929688, 0.248901},
    {2900, 2.375, 1.08984, 0.321533}, {3000, 2.64844, 1.26758, 0.408691},
    {3250, 3.42969, 1.80371, 0.70166}, {3500, 4.35547, 2.48633, 1.12793},
    {3750, 5.44531, 3.33789, 1.72363}, {4000, 6.71094, 4.38281, 2.5293},
    {4250, 8.17188, 5.64844, 3.58984}, {4500, 9.84375, 7.16016, 4.94531},
    {4750, 11.75, 8.94531, 6.64844}, {5000, 13.9141, 11.0312, 8.75781},
    {5250, 16.3594, 13.4453, 11.3203}, {5500, 19.0938, 16.2344, 14.4141},
    {5750, 20, 17.5156, 16.3125}, {6000, 20, 18, 17.5156}, {6250, 20, 18.4531, 18.7031},
    {6500, 20, 18.875, 19.8594}, {6750, 19.0781, 18.375, 20}, {7000, 18.125, 17.8125, 20},
    {7250, 17.2969, 17.2969, 20}, {7500, 16.5625, 16.8438, 20}, {7750, 15.9062, 16.4219, 20},
    {8000, 15.3203, 16.0312, 20}, {8250, 14.7891, 15.6875, 20}, {8500, 14.3125, 15.3672, 20},
    {8750, 13.875, 15.0781, 20}, {9000, 13.4766, 14.8047, 20}, {9250, 13.1172, 14.5547, 20},
    {9500, 12.7891, 14.3203, 20}, {9750, 12.4844, 14.1094, 20}, {10000, 12.2031, 13.9062, 20},
    {11000, 11.2656, 13.2266, 20}, {12000, 10.5547, 12.6953, 20},
    {13000, 10.0078, 12.2656, 20}, {14000, 9.5625, 11.9219, 20}, {15000, 9.20312, 11.6328, 20},
    {16000, 8.90625, 11.3984, 20}, {17000, 8.65625, 11.1875, 20},
    {18000, 8.44531, 11.0156, 20}, {19000, 8.26562, 10.8594, 20},
    {20000, 8.10156, 10.7266, 20}};

// Karma pyro shader (kma_pyroshader) -> pbrt nanovdb medium parameters (pbrt
// patch 35). Its MaterialX graph, with the defaults Hydra can't see (the
// internal ramps: identity intensity, black -> (1, 0.327, 0.1) fire color):
//   extinction = density x densityscale x complement(absorpcolor)
//   scattering = extinction x smokecolor x smokeint, absorption = the rest
//   fire emission (per unit length) = color(T) x fireintscale x
//     clamp((T - lo) / (hi - lo)) over fireintrange, color a ramp over
//     firecolorrange or blackbody(T x firetempscale)
// Unsupported options (color remaps, scatter emission, masks, Cd tint, shadow
// density tweaks, constant emission) warn once and are ignored.
bool HdPunkRay_PyroVolume(const HdMaterialNetwork2 &net, const HdMaterialNode2 &n,
                       SdfPath const &id, HdPunkRayMaterialDesc *d)
{
    auto has = [&](const char *p) { return n.parameters.count(TfToken(p)) > 0; };
    if (!has("enablesmoke") || !has("densityscale") || !has("firetempscale"))
        return false;
    auto num = [&](const char *p, float def) -> float {
        auto it = n.parameters.find(TfToken(p));
        if (it == n.parameters.end())
            return def;
        const VtValue &v = it->second;
        if (v.IsHolding<float>())
            return v.UncheckedGet<float>();
        if (v.IsHolding<int>())
            return float(v.UncheckedGet<int>());
        if (v.IsHolding<double>())
            return float(v.UncheckedGet<double>());
        return def;
    };
    auto col = [&](const char *p, GfVec3f def) -> GfVec3f {
        auto it = n.parameters.find(TfToken(p));
        return it != n.parameters.end() && it->second.IsHolding<GfVec3f>()
                   ? it->second.UncheckedGet<GfVec3f>()
                   : def;
    };
    auto range = [&](const char *p) -> GfVec2f {
        auto it = n.parameters.find(TfToken(p));
        return it != n.parameters.end() && it->second.IsHolding<GfVec2f>()
                   ? it->second.UncheckedGet<GfVec2f>()
                   : GfVec2f(0, 1);
    };
    // The field an input reads (its upstream geompropvalue's geomprop).
    auto field = [&](const char *input, const char *def) -> TfToken {
        auto it = n.inputConnections.find(TfToken(input));
        if (it != n.inputConnections.end() && !it->second.empty()) {
            auto up = net.nodes.find(it->second[0].upstreamNode);
            if (up != net.nodes.end()) {
                auto g = up->second.parameters.find(TfToken("geomprop"));
                if (g != up->second.parameters.end() && g->second.IsHolding<std::string>())
                    return TfToken(g->second.UncheckedGet<std::string>());
            }
        }
        return TfToken(def);
    };

    std::vector<std::string> ignored;
    for (const char *p : {"smokecolor_remapmode", "absorpcolor_remapmode", "shadowcolor_remapmode",
                          "density_enablecontrolscale", "enablescatter", "fireenablemask",
                          "tintwithcd", "mixusingalpha", "usesecondaryanisotropy",
                          "useanisotropyroughness"})
        if (num(p, 0) != 0)
            ignored.push_back(p);
    if (num("shadowint", 1) != 1 || col("shadowcolor", GfVec3f(1)) != GfVec3f(1))
        ignored.push_back("shadowint/shadowcolor");
    if (col("emission", GfVec3f(0)) != GfVec3f(0))
        ignored.push_back("emission");
    if (!ignored.empty())
        PUNKRAY_WARN("hdPunkRay: %s: Karma pyro options not translated: %s", id.GetText(),
                TfStringJoin(ignored, ", ").c_str());

    const bool smoke = num("enablesmoke", 1) != 0;
    const bool fire = num("enablefire", 0) != 0;
    GfVec3f ext = _ComplementColor(col("absorpcolor", GfVec3f(1)));
    for (int i = 0; i < 3; ++i)
        ext[i] = std::max(ext[i], 0.f);
    GfVec3f sigS(0), sigA(0);
    if (smoke) {
        const GfVec3f sc = col("smokecolor", GfVec3f(1)) * num("smokeint", 1);
        for (int i = 0; i < 3; ++i) {
            sigS[i] = ext[i] * std::max(sc[i], 0.f);
            sigA[i] = std::max(ext[i] - sigS[i], 0.f);
        }
    }
    std::ostringstream os;
    // RGB (pbrt's smooth upsampling): tinted smoke with multiple scattering
    // is within ~5% of Karma; the three-band spectra of the other media were
    // worse here (blue 0.96 -> 0.87).
    os << " \"rgb sigma_a\" " << HdPunkRay_Rgb(sigA) << " \"rgb sigma_s\" " << HdPunkRay_Rgb(sigS)
       << " \"float scale\" " << std::max(num("densityscale", 1), 0.f) << " \"float g\" "
       << std::min(std::max(num("anisotropy", 0), -0.99f), 0.99f) << " \"bool punkraypyro\" true";
    if (num("density_remapmode", 0) != 0) {
        const GfVec2f r = range("density_sourcerange");
        os << " \"float punkraydensityrange\" [" << r[0] << " " << r[1] << "]";
    }
    if (fire) {
        const GfVec2f ir = range("fireintrange"), cr = range("firecolorrange");
        os << " \"bool punkrayfire\" true \"float punkrayfireintscale\" " << num("fireintscale", 1)
           << " \"float punkrayfireintrange\" [" << ir[0] << " " << ir[1] << "]"
           << " \"integer punkrayfirecolormode\" " << int(num("firecolormode", 0))
           << " \"float punkrayfirecolorrange\" [" << cr[0] << " " << cr[1] << "]"
           << " \"float punkrayfiretempscale\" " << num("firetempscale", 2500);
        if (int(num("firecolormode", 0)) == 1) {
            os << " \"float punkrayfirebbtable\" [";
            // Karma puts these Rec.709 numbers into ACEScg as they are, so its fire
            // is redder than a black body. Converted, they are one (2000 K, g/r: 0.436,
            // the spectrum 0.446, Karma 0.256).
            for (const float(&e)[4] : _karmaBlackbody) {
                const GfVec3f c = t_workingSpace.FromRec709(GfVec3f(e[1], e[2], e[3]));
                os << " " << e[0] << " " << c[0] << " " << c[1] << " " << c[2];
            }
            os << " ]";
        }
    }
    d->volumeParams = os.str();
    d->densityField = field("density", "density");
    d->fireField = fire ? field("fireint", "temperature") : TfToken();
    return true;
}

// MaterialX volume shading (ND_volume and its VDFs and EDFs; CLOSUREPLAN V7). Karma
// (22.0.508) renders none of it, so this follows MaterialX's definition: absorption and
// scattering per unit length, the EDF radiance emitted per unit length. Every input is
// worked out as constant + slope x one field of the volume, which pbrt's media take as
// they are. What doesn't fit that form is named in a warning.
namespace {

struct _Linear {
    GfVec3f k{0, 0, 0}, s{0, 0, 0};
    TfToken field;       // empty: constant
    float outside = 0;   // the field's value where there is no field (a mesh)
};

struct _VolumeShading {
    _Linear absorption, emission;
    std::vector<std::pair<_Linear, float>> lobes;  // scattering, anisotropy
};

struct _VolumeGraph {
    _Net net;
    std::set<std::string> notes;

    _Linear Add(const _Linear &a, const _Linear &b, float sign = 1) {
        if (!a.field.IsEmpty() && !b.field.IsEmpty() && a.field != b.field) {
            notes.insert("a sum of two fields (" + a.field.GetString() + ", " + b.field.GetString() +
                         "): only the first counts");
            return a;
        }
        _Linear r = a.field.IsEmpty() ? b : a;
        r.k = a.k + sign * b.k;
        r.s = a.s + sign * b.s;
        return r;
    }
    _Linear Mul(const _Linear &a, const _Linear &b) {
        if (!a.field.IsEmpty() && !b.field.IsEmpty()) {
            notes.insert("a product of fields (" + a.field.GetString() + ", " + b.field.GetString() +
                         "): only the first counts");
            return a;
        }
        const _Linear &f = a.field.IsEmpty() ? b : a, &c = a.field.IsEmpty() ? a : b;
        _Linear r = f;
        r.k = GfCompMult(f.k, c.k);
        r.s = GfCompMult(f.s, c.k);
        return r;
    }
    static _Linear Const(GfVec3f v) { _Linear r; r.k = v; return r; }
    _Linear OneMinus(const _Linear &a) { return Add(Const(GfVec3f(1)), a, -1); }

    _Linear Input(const HdMaterialNode2 &n, const char *name, float def, int depth = 0) {
        if (const HdMaterialNode2 *up = net.Upstream(n, TfToken(name)))
            return Node(*up, def, depth + 1);
        const VtValue v = _Param(n, name);
        return Const(v.IsHolding<GfVec3f>() ? v.UncheckedGet<GfVec3f>()
                                            : GfVec3f(_Float(n, name, def)));
    }
    _Linear Node(const HdMaterialNode2 &n, float def, int depth) {
        const std::string &t = n.nodeTypeId.GetString();
        if (depth < 64) {
            if (TfStringStartsWith(t, "ND_geompropvalue")) {
                std::string field;
                int width = 1;
                GfVec4f outside(0);
                _PrimvarReader(n, &field, &width, &outside);
                if (width == 1) {
                    _Linear r;
                    r.s = GfVec3f(1);
                    r.field = TfToken(field);
                    r.outside = outside[0];
                    return r;
                }
                notes.insert("the field \"" + field + "\" read as a colour or vector");
                return Const(GfVec3f(def));
            }
            if (_Is(&n, "ND_constant_"))
                return Input(n, "value", 0, depth);
            if (_Is(&n, "ND_convert_") || _Is(&n, "ND_dot_"))
                return Input(n, "in", 0, depth);
            if (_Is(&n, "ND_add_"))
                return Add(Input(n, "in1", 0, depth), Input(n, "in2", 0, depth));
            if (_Is(&n, "ND_subtract_"))
                return Add(Input(n, "in1", 0, depth), Input(n, "in2", 0, depth), -1);
            if (_Is(&n, "ND_multiply_"))
                return Mul(Input(n, "in1", 0, depth), Input(n, "in2", 1, depth));
            if (_Is(&n, "ND_mix_")) {
                const _Linear m = Input(n, "mix", 0, depth);
                return Add(Mul(Input(n, "fg", 0, depth), m),
                           Mul(Input(n, "bg", 0, depth), OneMinus(m)));
            }
            if (_Is(&n, "ND_divide_")) {
                _Linear d = Input(n, "in2", 1, depth);
                if (d.field.IsEmpty()) {
                    for (int i = 0; i < 3; ++i)
                        d.k[i] = d.k[i] != 0 ? 1 / d.k[i] : 0;
                    return Mul(Input(n, "in1", 0, depth), d);
                }
            }
        }
        notes.insert(t);
        return Const(GfVec3f(def));
    }

    void Scale(_VolumeShading *v, const _Linear &f) {
        v->absorption = Mul(v->absorption, f);
        v->emission = Mul(v->emission, f);
        for (auto &l : v->lobes)
            l.first = Mul(l.first, f);
    }
    _VolumeShading Sum(_VolumeShading a, const _VolumeShading &b) {
        a.absorption = Add(a.absorption, b.absorption);
        a.emission = Add(a.emission, b.emission);
        for (auto const &l : b.lobes) {
            auto same = std::find_if(a.lobes.begin(), a.lobes.end(),
                                     [&](auto const &x) { return x.second == l.second; });
            if (same == a.lobes.end())
                a.lobes.push_back(l);
            else
                same->first = Add(same->first, l.first);
        }
        return a;
    }
    // The VDF, EDF or volume shader on an input.
    _VolumeShading Shading(const HdMaterialNode2 &n, const char *input, int depth = 0) {
        const HdMaterialNode2 *up = net.Upstream(n, TfToken(input));
        return up && depth < 64 ? Closure(*up, depth + 1) : _VolumeShading();
    }
    _VolumeShading Closure(const HdMaterialNode2 &n, int depth = 0) {
        _VolumeShading r;
        const bool mix = _Is(&n, "ND_mix_"), add = _Is(&n, "ND_add_"),
                   multiply = _Is(&n, "ND_multiply_");
        if (_Is(&n, "ND_volumematerial"))
            return Shading(n, "volumeshader", depth);
        if (_Is(&n, "ND_dot_"))
            return Shading(n, "in", depth);
        if (_Is(&n, "ND_volume"))
            return Sum(Shading(n, "vdf", depth), Shading(n, "edf", depth));
        if (_Is(&n, "ND_absorption_vdf") || _Is(&n, "ND_anisotropic_vdf")) {
            r.absorption = Input(n, "absorption", 0);
            if (_Is(&n, "ND_anisotropic_vdf")) {
                if (net.Upstream(n, TfToken("anisotropy")))
                    notes.insert("an anisotropy that varies");
                r.lobes.push_back({Input(n, "scattering", 0),
                                   std::min(std::max(_Float(n, "anisotropy", 0), -.99f), .99f)});
            }
        } else if (_Is(&n, "ND_uniform_edf")) {
            r.emission = Input(n, "color", 1);
        } else if (add) {
            r = Sum(Shading(n, "in1", depth), Shading(n, "in2", depth));
        } else if (multiply) {
            r = Shading(n, "in1", depth);
            Scale(&r, Input(n, "in2", 1));
        } else if (mix) {
            const _Linear m = Input(n, "mix", 0);
            r = Shading(n, "fg", depth);
            _VolumeShading bg = Shading(n, "bg", depth);
            Scale(&r, m);
            Scale(&bg, OneMinus(m));
            r = Sum(r, bg);
        } else
            notes.insert(n.nodeTypeId.GetString());
        return r;
    }
};

GfVec3f _NotNegative(GfVec3f c)
{
    for (int i = 0; i < 3; ++i)
        c[i] = std::isfinite(c[i]) ? std::max(c[i], 0.f) : 0.f;
    return c;
}

}  // namespace

// Whether `node` (the network's volume terminal) is MaterialX volume shading. Fills what
// a Volume prim takes (volumeParams, its fields) and, as `inside`, the evenly filled
// interior of a mesh.
static bool _MaterialXVolume(const HdMaterialNetwork2 &net, const HdMaterialNode2 &node,
                             const std::string &mediumName, HdPunkRayMaterialDesc *d,
                             HdPunkRayMaterialDesc *inside)
{
    if (!_Is(&node, "ND_volume") && node.nodeTypeId.GetString().find("volumeshader") == std::string::npos)
        return false;
    _VolumeGraph graph{_Net{net}, {}};
    const _VolumeShading v = graph.Closure(node);
    auto luminance = [](const GfVec3f &c) { return .2126f * c[0] + .7152f * c[1] + .0722f * c[2]; };
    // `coefficient`: a constant + slope x field as the one colour the medium takes.
    auto shade = [&](auto coefficient, std::string *sigmas, std::string *phase, float *g) {
        GfVec3f sigS(0);
        // Two lobes as they are; more are merged from the least different on.
        std::vector<std::pair<float, float>> lobes;  // anisotropy, weight
        for (auto const &l : v.lobes) {
            const GfVec3f c = _NotNegative(coefficient(l.first));
            sigS += c;
            if (luminance(c) > 0)
                lobes.push_back({l.second, luminance(c)});
        }
        std::sort(lobes.begin(), lobes.end());
        if (lobes.size() > 2)
            graph.notes.insert("more than two anisotropies: the nearest are averaged");
        while (lobes.size() > 2) {
            size_t j = 0;
            for (size_t i = 1; i + 1 < lobes.size(); ++i)
                if (lobes[i + 1].first - lobes[i].first < lobes[j + 1].first - lobes[j].first)
                    j = i;
            const float w = lobes[j].second + lobes[j + 1].second;
            lobes[j].first = (lobes[j].first * lobes[j].second +
                              lobes[j + 1].first * lobes[j + 1].second) / w;
            lobes[j].second = w;
            lobes.erase(lobes.begin() + j + 1);
        }
        *g = lobes.empty() ? 0 : lobes[0].first;
        if (lobes.size() == 2)
            *phase = TfStringPrintf(" \"string phase\" \"doublehg\" \"float g2\" %.9g \"float phaseweight\" %.9g",
                                    lobes[1].first,
                                    lobes[1].second / (lobes[0].second + lobes[1].second));
        *sigmas = _MediumSpectrum("sigma_a", _NotNegative(coefficient(v.absorption))) +
                  _MediumSpectrum("sigma_s", sigS);
    };
    std::string sigmas, phase;
    float g = 0;

    // A mesh: no fields, their defaults count.
    bool reads = !v.absorption.field.IsEmpty() || !v.emission.field.IsEmpty();
    for (auto const &l : v.lobes)
        reads |= !l.first.field.IsEmpty();
    shade([](const _Linear &c) { return c.k + c.outside * c.s; }, &sigmas, &phase, &g);
    std::ostringstream m;
    m << "MakeNamedMedium " << HdPunkRay_Quote(mediumName) << " \"string type\" \"homogeneous\"" << sigmas
      << " \"float scale\" 1 \"float g\" " << g << phase;
    const GfVec3f glow = _NotNegative(v.emission.k + v.emission.outside * v.emission.s);
    if (glow != GfVec3f(0))
        m << " \"rgb Le\" " << HdPunkRay_Rgb(glow) << " \"bool punkrayglow\" true";
    m << "\n";
    inside->type = "interface";
    inside->writeReflectance = false;
    inside->mediumName = mediumName;
    inside->textures = m.str();
    inside->mediumReadsFields = reads;

    // A volume: what reads no field goes by the density.
    auto used = [](const _Linear &c) { return c.k != GfVec3f(0) || c.s != GfVec3f(0); };
    auto fieldOf = [](const _Linear &c) { return c.field.IsEmpty() ? TfToken("density") : c.field; };
    TfToken field;
    for (auto const &l : v.lobes)
        if (used(l.first) && field.IsEmpty())
            field = fieldOf(l.first);
    if (field.IsEmpty())
        field = used(v.absorption) || !used(v.emission) ? fieldOf(v.absorption) : fieldOf(v.emission);
    auto slope = [&](const _Linear &c) {
        if (used(c) && !c.field.IsEmpty() && c.k != GfVec3f(0))
            graph.notes.insert("a constant added to the field \"" + c.field.GetString() + "\"");
        return c.field.IsEmpty() ? c.k : c.s;
    };
    phase.clear();
    shade([&](const _Linear &c) {
        if (used(c) && fieldOf(c) != field) {
            graph.notes.insert("absorption and scattering from different fields (only \"" +
                               field.GetString() + "\" counts)");
            return GfVec3f(0);
        }
        return slope(c);
    }, &sigmas, &phase, &g);
    std::ostringstream os;
    os << sigmas << " \"float scale\" 1 \"float g\" " << g << " \"bool punkraypyro\" true";
    d->densityField = field;
    const GfVec3f e = _NotNegative(slope(v.emission));
    if (e != GfVec3f(0)) {
        // Fire of one colour whose strength is the field's value (up to a million).
        os << " \"bool punkrayfire\" true \"float punkrayfireintscale\" 1e6"
              " \"float punkrayfireintrange\" [0 1e6] \"integer punkrayfirecolormode\" 0"
              " \"rgb punkrayfirecolor0\" " << HdPunkRay_Rgb(e)
           << " \"rgb punkrayfirecolor1\" " << HdPunkRay_Rgb(e);
        d->fireField = fieldOf(v.emission);
    }
    d->volumeParams = os.str();
    d->volumePhase = phase;
    d->volumeNotes.assign(graph.notes.begin(), graph.notes.end());
    d->volumeMaterialX = true;
    return true;
}

HdPunkRayMaterial::HdPunkRayMaterial(SdfPath const &id, HdPunkRayRenderDelegate *delegate)
    : HdMaterial(id), _delegate(delegate) {}

// GetMaterialRenderContexts() order for the material being fetched on this
// thread: the normal one, or the universal context (UsdPreviewSurface) first.
static thread_local bool t_previewContexts = false;

bool HdPunkRay_PreviewContexts() { return t_previewContexts; }

void HdPunkRayMaterial::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam,
                          HdDirtyBits *dirtyBits)
{
    static_cast<HdPunkRayRenderParam *>(renderParam)->Edit();
    ++_textVersion;  // SCENEAPI step 13: geoms' cached text is stale
    t_workingSpace = _delegate ? _delegate->GetWorkingSpace() : HdPunkRayWorkingSpace();
    // Both versions of the material, so pbrt:materialPreview can switch
    // without fetching materials again (Hydra resolves the render context
    // when the material is fetched; GetMaterialRenderContexts reads the flag).
    VtValue res = sceneDelegate->GetMaterialResource(GetId());
    t_previewContexts = true;
    VtValue previewRes = sceneDelegate->GetMaterialResource(GetId());
    t_previewContexts = false;
    HdPunkRayMaterialDesc result = _Build(res);
    HdPunkRayMaterialDesc preview = previewRes == res ? result : _Build(previewRes);
    // The Karma pyro shader is recognized as the one node it is in the
    // universal network; its kma network arrives flattened into plain
    // MaterialX nodes. Both versions take the pyro volume from either.
    for (auto *d : {&result, &preview}) {
        const HdPunkRayMaterialDesc &o = d == &result ? preview : result;
        if ((d->volumeParams.empty() || (d->volumeMaterialX && !o.volumeMaterialX)) && !o.volumeParams.empty()) {
            d->volumeParams = o.volumeParams;
            d->densityField = o.densityField;
            d->fireField = o.fireField;
            d->volumePhase = o.volumePhase;
            d->volumeNotes = o.volumeNotes;
            d->volumeMaterialX = o.volumeMaterialX;
        }
    }
    if (!result.volumeNotes.empty())
        PUNKRAY_WARN("hdPunkRay: %s: not in Punk Ray's volumes: %s", GetId().GetText(),
                     TfStringJoin(result.volumeNotes, ", ").c_str());
    {
        std::lock_guard<std::mutex> l(_mutex);
        _desc = result;
        _previewDesc = preview;
        _resource = res;
        _space = t_workingSpace;
        _closureDescs.clear();
        _layering.clear();
        if (res.IsHolding<HdMaterialNetworkMap>())
            for (auto const &kv : res.UncheckedGet<HdMaterialNetworkMap>().map)
                for (auto const &node : kv.second.nodes)
                    for (auto const &p : node.parameters)
                        if (p.first == "pbrt:layering")
                            _layering = TfStringify(p.second);
    }
    *dirtyBits = HdMaterial::Clean;
}

HdPunkRayMaterialDesc HdPunkRayMaterial::GetDesc() const
{
    const bool preview =
        _delegate && _delegate->GetSetting<bool>(HdPunkRaySettingsTokens->materialPreview, false);
    // CLOSUREPLAN C0b: pbrt's rough lobes with single scattering only, as before patch 231.
    // (punkraylayered isn't concerned: its metal lobe has its own compensation.)
    const bool single = _delegate && !_delegate->GetSetting<bool>(
                                         HdPunkRaySettingsTokens->energyConservation, true);
    HdPunkRayMaterialDesc desc;
    {
        std::lock_guard<std::mutex> l(_mutex);
        desc = preview ? _previewDesc : _desc;
        // CLOSUREPLAN C6: the material's own choice, else the render setting's.
        std::string layering = _layering;
        if (layering.empty() && _delegate)
            layering = _delegate->GetSetting<std::string>(HdPunkRaySettingsTokens->layering, "exact");
        if (_desc.foamAmount > 0)
            layering = "exact";  // (foam is a layer that light is followed through)
        if (!preview && (layering == "exact" || layering == "albedo")) {
            // (The GPU takes smaller materials than the CPU.)
            std::string device = HdPunkRay_Getenv("DEVICE");
            if (device.empty() && _delegate)
                device = _delegate->GetSetting<std::string>(HdPunkRaySettingsTokens->device, "cpu");
            const bool gpu = device == "gpu";
            const std::string key = layering + (gpu ? " gpu" : "");
            auto c = _closureDescs.find(key);
            if (c == _closureDescs.end()) {
                t_workingSpace = _space;
                c = _closureDescs.emplace(key, _BuildClosure(_resource, _desc, layering, gpu)).first;
            }
            desc = c->second;
        }
    }
    if (single && (desc.type == "conductor" || desc.type == "dielectric" ||
                   desc.type == "coateddiffuse" || desc.type == "coatedconductor"))
        desc.otherParams += " \"string punkraymicrofacet\" \"single\"";
    return desc;
}

void HdPunkRayMaterial::_BuildDisplacement(HdMaterialNetworkMap const &map,
                                        HdPunkRayMaterialDesc *result) const
{
    HdMaterialNetwork2 net2 = HdConvertToHdMaterialNetwork2(map);
    auto term = net2.terminals.find(HdMaterialTerminalTokens->displacement);
    if (term == net2.terminals.end())
        return;
    auto it = net2.nodes.find(term->second.upstreamNode);
    if (it == net2.nodes.end())
        return;
    const HdMaterialNode2 &disp = it->second;
    const std::string type = disp.nodeTypeId.GetString();
    const bool vector = TfStringStartsWith(type, "ND_displacement_vector3");
    if (!vector && !TfStringStartsWith(type, "ND_displacement_float") &&
        type != "UsdPreviewSurface")
        return;
    const std::string pfx = TfMakeValidIdentifier(GetId().GetString()) + "_disp";
    _Builder b{_Net{net2}, pfx, HdPunkRayMaterialDesc{}, 0, _delegate, false};
    // Procedural graphs (anything the image folding below doesn't cover):
    // compiled for pbrt's graph evaluator (pbrt patch 41).
    auto procedural = [&]() {
        std::string program, error;
        std::vector<std::string> images;
        std::vector<std::pair<std::string, int>> primvars;
        if (type == "UsdPreviewSurface" ||
            !HdPunkRay_CompileDisplacementGraph(net2, disp, _delegate, &program, &images, &primvars,
                                             &error)) {
            if (HdPunkRay_HasEnv("DEBUG"))
                fprintf(stderr, "hdPunkRay %s: displacement graph not supported: %s\n",
                        GetId().GetText(), error.c_str());
            return;
        }
        result->displacementGraph = program;
        result->displacementGraphImages = images;
        result->displacementGraphPrimvars = primvars;
        result->displacementVector = vector;
        if (HdPunkRay_HasEnv("DEBUG"))
            fprintf(stderr, "hdPunkRay %s: procedural displacement: %s\n", GetId().GetText(),
                    program.c_str());
    };
    if (vector) {
        // value = a * rgb + c per component, folding constant vector3 (or
        // vector3 by float) multiply / add / subtract nodes.
        std::function<bool(const HdMaterialNode2 &, const char *, GfVec3d *, GfVec3d *,
                           std::string *)>
            fold3 = [&](const HdMaterialNode2 &node, const char *input, GfVec3d *a,
                        GfVec3d *c, std::string *tex) -> bool {
            *tex = b.Texture(node, input, false);
            if (!tex->empty()) {
                *a = GfVec3d(1);
                *c = GfVec3d(0);
                return true;
            }
            const HdMaterialNode2 *up = b.net.Upstream(node, TfToken(input));
            if (!up)
                return false;
            const std::string t = up->nodeTypeId.GetString();
            const bool mul = TfStringStartsWith(t, "ND_multiply_vector3");
            const bool add = TfStringStartsWith(t, "ND_add_vector3");
            const bool sub = TfStringStartsWith(t, "ND_subtract_vector3");
            if (!mul && !add && !sub)
                return false;
            auto connected = [&](const char *in) {
                return up->inputConnections.count(TfToken(in)) > 0;
            };
            const bool first = connected("in1");
            if (first == connected("in2"))
                return false;
            const GfVec3f kf = _Color(*up, first ? "in2" : "in1", GfVec3f(mul ? 1.f : 0.f));
            const GfVec3d k(kf);
            GfVec3d ia, ic;
            if (!fold3(*up, first ? "in1" : "in2", &ia, &ic, tex))
                return false;
            for (int i = 0; i < 3; ++i) {
                if (mul) {
                    (*a)[i] = ia[i] * k[i];
                    (*c)[i] = ic[i] * k[i];
                } else if (add) {
                    (*a)[i] = ia[i];
                    (*c)[i] = ic[i] + k[i];
                } else if (first) {
                    (*a)[i] = ia[i];
                    (*c)[i] = ic[i] - k[i];
                } else {
                    (*a)[i] = -ia[i];
                    (*c)[i] = k[i] - ic[i];
                }
            }
            return true;
        };
        GfVec3d a(1), c(0);
        std::string tex;
        if (!fold3(disp, "displacement", &a, &c, &tex) ||
            disp.inputConnections.count(TfToken("scale"))) {
            procedural();
            return;
        }
        const double scale = _Float(disp, "scale", 1.f);
        a *= scale;
        c *= scale;
        result->displacementTexture = tex;
        result->displacementVector = true;
        result->displacementVectorScale = GfVec3f(a);
        result->displacementVectorBias = GfVec3f(c);
        result->textures += b.desc.textures;
        return;
    }
    // value = a * texture + c, folding constant multiply / add / subtract nodes.
    std::function<bool(const HdMaterialNode2 &, const char *, double *, double *, std::string *)>
        fold = [&](const HdMaterialNode2 &node, const char *input, double *a, double *c,
                   std::string *tex) -> bool {
        *tex = b.Texture(node, input, false);
        if (!tex->empty()) {
            *a = 1;
            *c = 0;
            // UsdUVTexture: scale is on the pbrt texture, bias added here.
            const HdMaterialNode2 *up = b.net.Upstream(node, TfToken(input));
            if (up && up->nodeTypeId == "UsdUVTexture") {
                VtValue bias = _Param(*up, "bias");
                if (bias.IsHolding<GfVec4f>())
                    *c = bias.UncheckedGet<GfVec4f>()[0];
            }
            return true;
        }
        const HdMaterialNode2 *up = b.net.Upstream(node, TfToken(input));
        if (!up)
            return false;
        const std::string t = up->nodeTypeId.GetString();
        auto connected = [&](const char *in) {
            return up->inputConnections.count(TfToken(in)) > 0;
        };
        const bool mul = TfStringStartsWith(t, "ND_multiply_float");
        const bool add = TfStringStartsWith(t, "ND_add_float");
        const bool sub = TfStringStartsWith(t, "ND_subtract_float");
        if (!mul && !add && !sub)
            return false;
        const bool first = connected("in1");
        if (first == connected("in2"))
            return false;  // both or neither connected
        const char *other = first ? "in2" : "in1";
        const double k = _Float(*up, other, mul ? 1.f : 0.f);
        double ia, ic;
        if (!fold(*up, first ? "in1" : "in2", &ia, &ic, tex))
            return false;
        if (mul) {
            *a = ia * k;
            *c = ic * k;
        } else if (add) {
            *a = ia;
            *c = ic + k;
        } else if (first) {  // in1 - k
            *a = ia;
            *c = ic - k;
        } else {  // k - in2
            *a = -ia;
            *c = k - ic;
        }
        return true;
    };
    double a = 1, c = 0;
    std::string tex;
    if (!fold(disp, "displacement", &a, &c, &tex) ||
        disp.inputConnections.count(TfToken("scale"))) {
        procedural();
        return;
    }
    if (type != "UsdPreviewSurface") {
        const double scale = _Float(disp, "scale", 1.f);
        a *= scale;
        c *= scale;
    }
    if (std::fabs(a) < 1e-12)
        return;
    result->displacementTexture = tex;
    result->displacementScale = float(a);
    result->displacementOffset = float(c / a);
    result->textures += b.desc.textures;
}

// CLOSUREPLAN V4: a refracting material as water: its index (per wavelength) in
// place of the shader's, its body (pbrt's medium "water") in place of the
// shader's colour and interior. Roughness and bumps stay.
static void _MakeWater(HdPunkRayMaterialDesc *d, std::string const &params, SdfPath const &id)
{
    static const char *const types[] = {"pure", "I", "IA", "IB", "II", "III", "1C", "3C", "5C", "7C", "9C"};
    if (std::find(std::begin(types), std::end(types), d->water) == std::end(types)) {
        PUNKRAY_WARN("hdPunkRay: %s: pbrt:water \"%s\" isn't a kind of water (pure, I, IA, IB, II, III, 1C, 3C, "
                     "5C, 7C, 9C); ignored.", id.GetText(), d->water.c_str());
        d->water.clear();
        return;
    }
    if (d->type != "dielectric") {
        PUNKRAY_WARN("hdPunkRay: %s: pbrt:water needs a refracting material (transmission 1, not thin walled); "
                     "ignored.", id.GetText());
        d->water.clear();
        return;
    }
    static const std::regex own(
        " \"(float|rgb|spectrum|texture) (eta|transmissiontint|punkraytopweight)\" (\\[[^\\]]*\\]|\"[^\"]*\"|[^ ]+)");
    d->otherParams = std::regex_replace(d->otherParams, own, "") + " \"spectrum eta\" \"water\"";
    if (d->mediumName.empty())
        d->mediumName = TfMakeValidIdentifier(id.GetString()) + "_interior";
    std::istringstream lines(d->textures);
    std::string kept;
    const std::string made = "MakeNamedMedium " + HdPunkRay_Quote(d->mediumName);
    for (std::string line; std::getline(lines, line);)
        if (!TfStringStartsWith(line, made))
            kept += line + "\n";
    d->textures = kept + made + " \"string type\" \"water\" \"string watertype\" \"" + d->water + "\"" + params + "\n";
}

HdPunkRayMaterialDesc HdPunkRayMaterial::_Build(VtValue const &res) const
{
    HdPunkRayMaterialDesc result = HdPunkRay_DefaultMaterial();
    HdPunkRayMaterialDesc volume;  // volume shading (pyro), merged into result
    if (res.IsHolding<HdMaterialNetworkMap>()) {
        bool isVolume = false;
        HdMaterialNetwork2 net2 =
            HdConvertToHdMaterialNetwork2(res.UncheckedGet<HdMaterialNetworkMap>(), &isVolume);
        if (HdPunkRay_HasEnv("DUMP_MATERIALS")) {
            // The network as Hydra delivers it (after nodegraph flattening).
            fprintf(stderr, "hdPunkRay material %s\n", GetId().GetText());
            for (auto const &t : net2.terminals)
                fprintf(stderr, "  terminal %s -> %s\n", t.first.GetText(),
                        t.second.upstreamNode.GetText());
            for (auto const &kv : net2.nodes) {
                fprintf(stderr, "  node %s %s\n", kv.first.GetText(),
                        kv.second.nodeTypeId.GetText());
                for (auto const &p : kv.second.parameters)
                    fprintf(stderr, "    %s = %s\n", p.first.GetText(),
                            TfStringify(p.second).c_str());
                for (auto const &c : kv.second.inputConnections)
                    for (auto const &cn : c.second)
                        fprintf(stderr, "    %s <- %s.%s\n", c.first.GetText(),
                                cn.upstreamNode.GetText(), cn.upstreamOutputName.GetText());
            }
        }
        _FoldConstants(&net2, _delegate);
        auto term = net2.terminals.find(HdMaterialTerminalTokens->surface);
        const HdMaterialNode2 *surf = nullptr;
        if (term != net2.terminals.end()) {
            auto it = net2.nodes.find(term->second.upstreamNode);
            if (it != net2.nodes.end())
                surf = &it->second;
        }
        // Houdini/MaterialX networks may put a ND_surfacematerial in front.
        if (surf && TfStringStartsWith(surf->nodeTypeId.GetString(), "ND_surfacematerial")) {
            _Net n{net2};
            surf = n.Upstream(*surf, TfToken("surfaceshader"));
        }
        // Karma pyro shader (kma:volume): Hydra delivers its nodegraph as one
        // node with the shader's own parameters; map those to pbrt's nanovdb
        // medium (see HdPunkRay_PyroVolume).
        for (auto const &kv : net2.nodes)
            if (HdPunkRay_PyroVolume(net2, kv.second, GetId(), &volume))
                break;
        // MaterialX volume shading. Without a surface, a mesh is an invisible
        // boundary ("interface") around an evenly filled interior.
        HdPunkRayMaterialDesc inside;
        bool hasInside = false;
        if (volume.volumeParams.empty()) {
            auto vt = net2.terminals.find(HdMaterialTerminalTokens->volume);
            if (vt != net2.terminals.end())
                if (const HdMaterialNode2 *n = _Net{net2}.Node(vt->second.upstreamNode))
                    hasInside = _MaterialXVolume(net2, *n, TfMakeValidIdentifier(GetId().GetString()) +
                                                 "_interior", &volume, &inside);
        }
        if (!surf && hasInside) {
            result = inside;
        } else if (surf) {
            std::string pfx = TfMakeValidIdentifier(GetId().GetString());
            _Builder b{_Net{net2}, pfx, HdPunkRayMaterialDesc{}, 0, _delegate};
            b.warnDropped = true;
            const std::string type = surf->nodeTypeId.GetString();
            // MaterialX BSDF-node graphs (ND_surface) go through their own mapper.
            const bool mtlxGraph = _MtlxMapper{b}.MapSurface(*surf, b.desc);
            if (mtlxGraph) {
                result = b.desc;
                const size_t had = b.desc.textures.size();
                if (result.type != "interface") {
                    result.otherParams += b.MaterialNormalMap(*surf, GetId().GetString());
                    result.textures += b.desc.textures.substr(had);
                }
            } else {

            // Gather the generic inputs for the supported surface types.
            GfVec3f base(0.18f), emission(0.f);
            float metallic = 0, rough = 0.5f, transmission = 0, ior = 1.5f, opacity = 1;
            float specWeight = 1;
            GfVec3f specTint(1.f);
            // Transmission: tint, interior medium (depth > 0), extra roughness.
            GfVec3f transColor(1.f), transScatter(0.f);
            float transDepth = 0, transAniso = 0, transExtraRough = 0;
            bool tintWithMedium = true;  // standard_surface tints the BTDF too
            // Sheen (standard_surface sheen: under the specular layer; OpenPBR
            // fuzz: on top) and thin walls (straight transmission).
            float sheenW = 0, sheenRough = 0.3f;
            GfVec3f sheenColor(1.f);
            bool sheenOnTop = false, thinWalled = false;
            // Coat: a GGX dielectric layer on top; coatTint (coat color)
            // multiplies everything below it, and so does OpenPBR's darkening,
            // which pbrt computes per shading point (coatDark = its weight).
            float coatW = 0, coatRough = 0, coatIor = 1.5f, coatDark = 0;
            // With a varying coat weight: the coat-independent specular
            // roughness and the fully coated one (>= 0 when the coat changes
            // it), and coat_darkening (OpenPBR; times the weight).
            float roughUncoated = -1, roughCoated = -1, coatDarkK = 0;
            float iorUncoated = -1, iorCoated = -1;  // OpenPBR: specular IOR without / under the coat
            GfVec3f coatTint(1.f);
            // Metal inside punkraylayered (patch 18), mixed by metalness:
            // OpenPBR F82-tint, standard_surface artistic IOR. Other shaders
            // keep pbrt's conductor.
            bool layeredMetal = false, metalF82 = false;
            GfVec3f metalBase(0.8f), metalEdge(1.f);
            // Diffuse roughness: energy-preserving Oren-Nayar (patch 20).
            float diffRough = 0;
            float metalScale = 1;
            // Rough glass with microfacet multiple-scattering compensation
            // (patch 21): OpenPBR, as Typhoon (not standard_surface).
            bool glassMultiScatter = false;
            // standard_surface glass is MaterialX's layer(specular R over
            // transmission T): T keeps its own 1 - F and also pays the top's
            // 1 - w E_R(wo), as Typhoon (pbrt patch 17's punkraytopweight).
            float glassTopWeight = 0;
            // Dispersion (OpenPBR): Abbe number of the glass, 0 for none.
            float dispAbbe = 0;
            // Thin film on the specular layer (patch 22; punkraylayered only):
            // weight, thickness in nm, film IOR.
            float filmW = 0, filmNm = 0, filmIor = 1.4f;
            // Subsurface (patch 23): weight, walk albedo, mean free path,
            // anisotropy. A random walk in an interior medium for closed
            // (not thin-walled) surfaces; thin walls blend the albedo.
            float sssW = 0, sssAniso = 0;
            float thinReflect = 0;  // thin walls: standard_surface transmits all of it
            GfVec3f sssColor(0.8f), sssRadius(1.f);
            bool sssWalk = false;
            // No specular lobe at all (specular weight or color 0, or ior 1,
            // i.e. no Fresnel reflection): a plain Lambertian "diffuse".
            bool noSpecular = false;
            const char *baseIn = nullptr, *roughIn = nullptr, *opacityIn = nullptr;
            // Inputs that may vary (images, primvars): pbrt takes textures for
            // these; formulas that combine them with others (coat roughening
            // the specular, darkening, IOR) use their constant values.
            const char *baseWIn = nullptr, *metalIn = nullptr, *specWIn = nullptr,
                       *specColorIn = nullptr, *coatIn = nullptr, *coatColorIn = nullptr,
                       *coatRoughIn = nullptr, *sheenIn = nullptr, *sheenColorIn = nullptr,
                       *sheenRoughIn = nullptr, *diffRoughIn = nullptr, *transColorIn = nullptr,
                       *emitColorIn = nullptr, *emitWIn = nullptr;
            if (type == "UsdPreviewSurface") {
                base = _Color(*surf, "diffuseColor", GfVec3f(0.18f));
                metallic = _Float(*surf, "metallic", 0);
                rough = _Float(*surf, "roughness", 0.5f);
                ior = _Float(*surf, "ior", 1.5f);
                opacity = _Float(*surf, "opacity", 1);
                emission = _Color(*surf, "emissiveColor", GfVec3f(0));
                baseIn = "diffuseColor"; roughIn = "roughness"; opacityIn = "opacity";
                metalIn = "metallic"; coatIn = "clearcoat"; coatRoughIn = "clearcoatRoughness";
                emitColorIn = "emissiveColor";
                // Clearcoat: a white GGX coat of IOR 1.5 (UsdPreviewSurface spec).
                coatW = std::min(std::max(_Float(*surf, "clearcoat", 0), 0.f), 1.f);
                coatRough = _Float(*surf, "clearcoatRoughness", 0.01f);
                coatIor = 1.5f;
                // Metal: the metal lobe of punkraylayered with F0 = diffuseColor
                // and a white edge (the spec's Schlick Fresnel), constant or
                // varying metallic alike.
                layeredMetal = metalF82 = true;
                metalBase = base;
                metalEdge = GfVec3f(1.f);
                const bool specWorkflow = _Float(*surf, "useSpecularWorkflow", 0) > 0.5f;
                noSpecular = (specWorkflow &&
                              _Color(*surf, "specularColor", GfVec3f(0)) == GfVec3f(0)) ||
                             (!specWorkflow && std::fabs(ior - 1.f) < 1e-4f);
                if (specWorkflow && !noSpecular) {
                    // Specular workflow: specularColor is F0. Use the eta with
                    // that mean F0 and keep the hue as a tint.
                    GfVec3f f0 = _Color(*surf, "specularColor", GfVec3f(0));
                    float m = std::min(std::max((f0[0] + f0[1] + f0[2]) / 3.f, 1e-4f), 0.99f);
                    float s = std::sqrt(m);
                    ior = (1 + s) / (1 - s);
                    specTint = f0 / m;
                }
            } else if (TfStringStartsWith(type, "ND_standard_surface")) {
                base = _Color(*surf, "base_color", GfVec3f(0.8f)) * _Float(*surf, "base", 1);
                metallic = _Float(*surf, "metalness", 0);
                rough = _Float(*surf, "specular_roughness", 0.2f);
                transmission = _Float(*surf, "transmission", 0);
                ior = _Float(*surf, "specular_IOR", 1.5f);
                opacity = _Float(*surf, "opacity", 1);
                emission = _Color(*surf, "emission_color", GfVec3f(1)) * _Float(*surf, "emission", 0);
                baseIn = "base_color"; roughIn = "specular_roughness"; opacityIn = "opacity";
                baseWIn = "base"; metalIn = "metalness"; specWIn = "specular";
                specColorIn = "specular_color"; coatIn = "coat"; coatColorIn = "coat_color";
                coatRoughIn = "coat_roughness"; sheenIn = "sheen"; sheenColorIn = "sheen_color";
                sheenRoughIn = "sheen_roughness"; diffRoughIn = "diffuse_roughness";
                transColorIn = "transmission_color";
                emitColorIn = "emission_color"; emitWIn = "emission";
                sssW = std::min(std::max(_Float(*surf, "subsurface", 0), 0.f), 1.f);
                sssColor = _Color(*surf, "subsurface_color", GfVec3f(1));
                sssRadius = _Color(*surf, "subsurface_radius", GfVec3f(1)) *
                            _Float(*surf, "subsurface_scale", 1);
                sssAniso = _Float(*surf, "subsurface_anisotropy", 0);
                specWeight = _Float(*surf, "specular", 1);
                specTint = _Color(*surf, "specular_color", GfVec3f(1));
                transColor = _Color(*surf, "transmission_color", GfVec3f(1));
                transDepth = _Float(*surf, "transmission_depth", 0);
                transScatter = _Color(*surf, "transmission_scatter", GfVec3f(0));
                transAniso = _Float(*surf, "transmission_scatter_anisotropy", 0);
                transExtraRough = _Float(*surf, "transmission_extra_roughness", 0);
                sheenW = _Float(*surf, "sheen", 0);
                sheenColor = _Color(*surf, "sheen_color", GfVec3f(1));
                sheenRough = _Float(*surf, "sheen_roughness", 0.3f);
                thinWalled = _Float(*surf, "thin_walled", 0) > 0.5f;
                diffRough = _Float(*surf, "diffuse_roughness", 0);
                filmNm = std::max(_Float(*surf, "thin_film_thickness", 0), 0.f);
                filmW = filmNm > 0 ? 1.f : 0.f;
                filmIor = std::max(_Float(*surf, "thin_film_IOR", 1.5f), 1.f);
                glassTopWeight = std::min(std::max(specWeight, 0.f), 1.f);
                layeredMetal = true;
                metalBase = _Color(*surf, "base_color", GfVec3f(0.8f)) * _Float(*surf, "base", 1);
                metalEdge = _Color(*surf, "specular_color", GfVec3f(1)) * _Float(*surf, "specular", 1);
                coatW = std::min(std::max(_Float(*surf, "coat", 0), 0.f), 1.f);
                if (coatW > 0 || surf->inputConnections.count(TfToken("coat"))) {
                    coatRough = _Float(*surf, "coat_roughness", 0.1f);
                    coatIor = _Float(*surf, "coat_IOR", 1.5f);
                    const GfVec3f cc = _Clamp01(_Color(*surf, "coat_color", GfVec3f(1)));
                    coatTint = GfVec3f(1.f) * (1 - coatW) + cc * coatW;
                    // coat_affect_color: base^(1 + coat * affect).
                    const float gamma =
                        1 + coatW * std::min(std::max(_Float(*surf, "coat_affect_color", 0), 0.f), 1.f);
                    for (int i = 0; i < 3; ++i)
                        base[i] = std::pow(std::max(base[i], 0.f), gamma);
                    // coat_affect_roughness pushes the specular toward rough.
                    const float affect =
                        std::min(std::max(_Float(*surf, "coat_affect_roughness", 0), 0.f), 1.f) *
                        std::min(std::max(coatRough, 0.f), 1.f);
                    roughUncoated = rough;
                    roughCoated = rough * (1 - affect) + affect;
                    const float mix = affect * coatW;
                    rough = rough * (1 - mix) + mix;
                }
                noSpecular = specWeight <= 0.f && _Float(*surf, "coat", 0) <= 0.f;
            } else if (TfStringStartsWith(type, "ND_open_pbr_surface")) {
                base = _Color(*surf, "base_color", GfVec3f(0.8f)) * _Float(*surf, "base_weight", 1);
                metallic = _Float(*surf, "base_metalness", 0);
                rough = _Float(*surf, "specular_roughness", 0.3f);
                transmission = _Float(*surf, "transmission_weight", 0);
                ior = _Float(*surf, "specular_ior", 1.5f);
                opacity = _Float(*surf, "geometry_opacity", 1);
                emission = _Color(*surf, "emission_color", GfVec3f(1)) *
                           _Float(*surf, "emission_luminance", 0);
                baseIn = "base_color"; roughIn = "specular_roughness"; opacityIn = "geometry_opacity";
                baseWIn = "base_weight"; metalIn = "base_metalness"; specWIn = "specular_weight";
                specColorIn = "specular_color"; coatIn = "coat_weight"; coatColorIn = "coat_color";
                coatRoughIn = "coat_roughness"; sheenIn = "fuzz_weight"; sheenColorIn = "fuzz_color";
                sheenRoughIn = "fuzz_roughness"; diffRoughIn = "base_diffuse_roughness";
                transColorIn = "transmission_color";
                emitColorIn = "emission_color"; emitWIn = "emission_luminance";
                sssW = std::min(std::max(_Float(*surf, "subsurface_weight", 0), 0.f), 1.f);
                sssColor = _Color(*surf, "subsurface_color", GfVec3f(0.8f));
                {
                    const GfVec3f sc = _Color(*surf, "subsurface_radius_scale", GfVec3f(1, 0.5f, 0.25f));
                    const float r = _Float(*surf, "subsurface_radius", 1);
                    sssRadius = GfVec3f(r * sc[0], r * sc[1], r * sc[2]);
                }
                sssAniso = _Float(*surf, "subsurface_scatter_anisotropy", 0);
                thinReflect = std::min(std::max((1 - sssAniso) / 2, 0.f), 1.f);
                specWeight = _Float(*surf, "specular_weight", 1);
                specTint = _Color(*surf, "specular_color", GfVec3f(1));
                transColor = _Color(*surf, "transmission_color", GfVec3f(1));
                transDepth = _Float(*surf, "transmission_depth", 0);
                transScatter = _Color(*surf, "transmission_scatter", GfVec3f(0));
                transAniso = _Float(*surf, "transmission_scatter_anisotropy", 0);
                tintWithMedium = false;  // OpenPBR: the medium carries the color
                sheenW = _Float(*surf, "fuzz_weight", 0);
                sheenColor = _Color(*surf, "fuzz_color", GfVec3f(1));
                sheenRough = _Float(*surf, "fuzz_roughness", 0.5f);
                sheenOnTop = true;
                thinWalled = _Float(*surf, "geometry_thin_walled", 0) > 0.5f;
                diffRough = _Float(*surf, "base_diffuse_roughness", 0);
                glassMultiScatter = true;
                {
                    const float scale = std::min(
                        std::max(_Float(*surf, "transmission_dispersion_scale", 0), 0.f), 1.f);
                    const float abbe =
                        std::max(_Float(*surf, "transmission_dispersion_abbe_number", 20), 0.f);
                    dispAbbe = scale > 0 ? abbe / scale : 0;
                }
                filmW = std::min(std::max(_Float(*surf, "thin_film_weight", 0), 0.f), 1.f);
                filmNm = std::max(_Float(*surf, "thin_film_thickness", 0.5f), 0.f) * 1000;
                filmIor = std::max(_Float(*surf, "thin_film_ior", 1.4f), 1.f);
                layeredMetal = metalF82 = true;
                metalBase = _Color(*surf, "base_color", GfVec3f(0.8f)) * _Float(*surf, "base_weight", 1);
                // MaterialX: the metal BSDF is weighted by specular_weight and
                // its edge color is specular_color * specular_weight.
                metalScale = std::max(specWeight, 0.f);
                metalEdge = _Color(*surf, "specular_color", GfVec3f(1)) * std::min(metalScale, 1.f);
                coatW = std::min(std::max(_Float(*surf, "coat_weight", 0), 0.f), 1.f);
                if (coatW > 0 || surf->inputConnections.count(TfToken("coat_weight"))) {
                    // OpenPBR spec: the coat roughens the specular below,
                    // r' = (r^4 + 2 c^4)^(1/4), and the specular's IOR becomes
                    // relative to the coat's, both blended by the coat weight.
                    coatRough = _Float(*surf, "coat_roughness", 0);
                    coatIor = std::max(_Float(*surf, "coat_ior", 1.6f), 1.f);
                    const float r4 = std::pow(std::max(rough, 0.f), 4.f);
                    const float c4 = std::pow(std::max(coatRough, 0.f), 4.f);
                    roughUncoated = rough;
                    roughCoated = std::pow(std::min(1.f, 2 * c4 + r4), 0.25f);
                    rough = rough * (1 - coatW) + roughCoated * coatW;
                    const float iorS = std::max(ior, 1.f);
                    iorUncoated = iorS;
                    iorCoated = std::max(iorS / coatIor, coatIor / iorS);
                    ior = iorS * (1 - coatW) + iorCoated * coatW;
                    // Darkening from light trapped under the coat,
                    // (1 - K) / (1 - E K) blended by weight * coat_darkening:
                    // pbrt evaluates it per shading point from the (textured)
                    // base, the metal F0 and the subsurface share.
                    coatDarkK = std::min(std::max(_Float(*surf, "coat_darkening", 1), 0.f), 1.f);
                    coatDark = coatW * coatDarkK;
                    const GfVec3f cc = _Clamp01(_Color(*surf, "coat_color", GfVec3f(1)));
                    for (int i = 0; i < 3; ++i)
                        coatTint[i] = 1 - coatW + cc[i] * coatW;
                }
                noSpecular = specWeight <= 0.f && _Float(*surf, "coat_weight", 0) <= 0.f;
            } else {
                // Unknown shader: look for common names, else grey diffuse.
                base = _Color(*surf, "base_color", _Color(*surf, "diffuseColor", GfVec3f(0.5f)));
                PUNKRAY_WARN("hdPunkRay: unsupported surface shader %s on %s, using diffuse",
                        type.c_str(), GetId().GetText());
            }

            // Thin walls: no walk, subsurface reflects (the share thinReflect) and
            // transmits diffusely, as in MaterialX.
            const bool thinSSS = sssW > 0 && thinWalled;
            if (sssW > 0 && !thinSSS) {
                if (std::max({sssRadius[0], sssRadius[1], sssRadius[2]}) <= 0) {
                    base = base * (1 - sssW) + sssColor * sssW;
                    if (sssW >= 0.5f)
                        baseIn = "subsurface_color";
                } else {
                    // The diffuse base keeps 1 - w (a base texture stays
                    // unscaled unless the walk takes it all).
                    base *= 1 - sssW;
                    sssWalk = true;
                    if (sssW > 0.999f)
                        baseIn = nullptr;
                }
            }
            // Coat darkening (OpenPBR): its weight, and the subsurface albedo
            // the walk (or the thin wall) took out of the diffuse reflectance.
            // (The darkening weight itself: darkening() below.)
            std::string coatDarkParams;
            if (coatDarkK > 0) {
                if (sssWalk)
                    coatDarkParams += " \"rgb coatdarkeningadd\" " +
                                      HdPunkRay_Rgb(_Clamp01(sssColor * sssW));
                else if (thinSSS)
                    coatDarkParams += " \"rgb coatdarkeningadd\" " +
                                      HdPunkRay_Rgb(_Clamp01(sssColor * (sssW * (1 - thinReflect))));
            }
            bool fromPrimvar = false;
            std::string baseTex = baseIn ? b.Texture(*surf, baseIn, true, &fromPrimvar) : "";
            std::string roughTex = roughIn ? b.Texture(*surf, roughIn, false, nullptr, true) : "";
            if (!roughTex.empty() && !b.alphaTextures.count(roughTex)) {
                // An image's roughness r: GGX alpha = r^2, as for constants (the image times itself).
                const _Builder::Val v{roughTex, GfVec3f(1)};
                roughTex = b.Mul(v, v, false, "roughsq").tex;
                b.alphaTextures.insert(roughTex);
            }
            std::string opacityTex = opacityIn ? b.Texture(*surf, opacityIn, false) : "";

            // Varying inputs (constants where they don't vary).
            using Val = _Builder::Val;
            const float baseWC = baseWIn ? _Float(*surf, baseWIn, 1) : 1.f;
            const float baseK = sssWalk ? 1 - sssW : 1.f;  // the walk's share
            const Val vBaseW = b.In(*surf, baseWIn, false, GfVec3f(baseWC));
            const Val vMetal =
                b.In(*surf, metalIn, false, GfVec3f(std::min(std::max(metallic, 0.f), 1.f)));
            const Val vSpecW = b.In(*surf, specWIn, false, GfVec3f(specWeight));
            const Val vSpecColor = b.In(*surf, specColorIn, true, _Clamp01(specTint));
            const Val vCoat = b.In(*surf, coatIn, false, GfVec3f(coatW));
            const Val vCoatColor = b.In(
                *surf, coatColorIn, true,
                _Clamp01(coatColorIn ? _Color(*surf, coatColorIn, GfVec3f(1)) : GfVec3f(1)));
            const Val vCoatRough = b.In(*surf, coatRoughIn, false,
                                        GfVec3f(std::pow(std::min(std::max(coatRough, 0.f), 1.f), 2.f)),
                                        true);
            const Val vSheen = b.In(*surf, sheenIn, false, GfVec3f(std::min(std::max(sheenW, 0.f), 1.f)));
            const Val vSheenColor = b.In(*surf, sheenColorIn, true, _Clamp01(sheenColor));
            const Val vSheenRough = b.In(*surf, sheenRoughIn, false,
                                         GfVec3f(std::min(std::max(sheenRough, 0.f), 1.f)));
            const Val vDiffRough = b.In(*surf, diffRoughIn, false,
                                        GfVec3f(std::min(std::max(diffRough, 0.f), 1.f)));
            const Val vTransColor = b.In(*surf, transColorIn, true, _Clamp01(transColor));
            // Base color x weight (no subsurface or thin-wall share).
            Val vBase;
            if (!baseTex.empty()) {
                vBase.tex = baseTex;
                vBase.c = base;
            } else {
                const float k = baseWC * baseK;
                vBase.c = k > 1e-6f ? base / k : base;
            }
            vBase = b.Mul(vBase, vBaseW, true, "base");
            const bool coatOn = coatW > 0 || vCoat.Varies();
            const bool sheenOn = sheenW > 0 || vSheen.Varies();

            HdPunkRayMaterialDesc &d = b.desc;
            d.baseColor = base;
            d.baseColorTexture = baseTex;
            if (vBase.Varies())
                d.baseColorTexture = b.Mul(vBase, Val{"", GfVec3f(baseK)}, true, "refl").tex;
            d.baseColorFromPrimvar = fromPrimvar;
            Val vThin;  // diffuse transmission
            if (thinSSS) {
                const Val color = b.In(*surf, "subsurface_color", true, _Clamp01(sssColor));
                const Val refl = b.Mix(Val{vBase.tex, vBase.Varies() ? vBase.c : base},
                                       b.Mul(color, Val{"", GfVec3f(thinReflect)}, true, "thinr"),
                                       Val{"", GfVec3f(sssW)}, true, "thinrefl");
                d.baseColor = refl.c;
                d.baseColorTexture = refl.tex;
                if (sssW >= 0.5f)
                    d.baseColorFromPrimvar = false;
                vThin = b.Mul(color, Val{"", GfVec3f(sssW * (1 - thinReflect))}, true, "thint");
            }
            d.emission = emission;
            {
                // Emission color x weight (luminance), varying when either is.
                const float wC = emitWIn ? _Float(*surf, emitWIn, 0) : 1.f;
                const GfVec3f cC = emitColorIn ? _Color(*surf, emitColorIn, GfVec3f(1)) : GfVec3f(0);
                const Val vEC = b.In(*surf, emitColorIn, true, cC);
                const Val vEW = b.In(*surf, emitWIn, false, GfVec3f(wC));
                if (vEC.Varies() || vEW.Varies())
                    d.emissionTexture = b.Mul(vEC, vEW, true, "emit").tex;
            }
            d.opacity = std::min(std::max(opacity, 0.f), 1.f);
            d.opacityTexture = opacityTex;
            std::ostringstream other;
            auto roughParam = [&](const char *name) {
                // USD/MaterialX roughness r means GGX alpha = r^2; pbrt's
                // "remaproughness" (alpha = sqrt(r)) is always off.
                if (!roughTex.empty()) {
                    other << " \"texture " << name << "\" " << HdPunkRay_Quote(roughTex);
                    if (b.alphaTextures.count(roughTex))
                        other << " \"bool remaproughness\" false";
                }
                else if (vCoat.Varies() && roughCoated >= 0) {
                    // The coat roughens the specular by its (varying) weight:
                    // GGX alpha blended between uncoated and coated.
                    const float r0 = std::min(std::max(roughUncoated, 0.f), 1.f);
                    const float r1 = std::min(std::max(roughCoated, 0.f), 1.f);
                    other << _Builder::Param(name,
                                             b.Mix(Val{"", GfVec3f(r0 * r0)}, Val{"", GfVec3f(r1 * r1)},
                                                   vCoat, false, "coatrough"),
                                             false)
                          << " \"bool remaproughness\" false";
                }
                else {
                    float r = std::min(std::max(rough, 0.f), 1.f);
                    other << " \"float " << name << "\" " << r * r
                          << " \"bool remaproughness\" false";
                }
            };
            // Coat: weight, roughness (alpha), IOR, tint lerp(1, color, weight)
            // (times OpenPBR's darkening, per shading point in pbrt).
            // The specular IOR blended by a varying coat weight (OpenPBR).
            auto layeredEta = [&]() -> std::string {
                if (!vCoat.Varies() || iorCoated <= 0)
                    return {};
                return _Builder::Param("punkrayeta",
                                       b.Mix(Val{"", GfVec3f(iorUncoated)}, Val{"", GfVec3f(iorCoated)},
                                             vCoat, false, "eta"),
                                       false);
            };
            // OpenPBR darkening weight = coat weight x coat_darkening.
            auto darkening = [&]() -> std::string {
                if (coatDarkK <= 0)
                    return {};
                if (vCoat.Varies())
                    return _Builder::Param(
                        "coatdarkening", b.Mul(vCoat, Val{"", GfVec3f(coatDarkK)}, false, "dark"),
                        false);
                return coatDark > 0 ? " \"float coatdarkening\" " + TfStringify(coatDark)
                                    : std::string();
            };
            auto coatParams = [&]() {
                const Val tint = (vCoat.Varies() || vCoatColor.Varies())
                                     ? b.Mix(Val{"", GfVec3f(1.f)}, vCoatColor, vCoat, true, "coattint")
                                     : Val{"", _Clamp01(coatTint)};
                return _Builder::Param("coatweight", vCoat, false) +
                       _Builder::Param("coatroughness", vCoatRough, false) +
                       " \"float coateta\" " + TfStringify(coatIor) +
                       _Builder::Param("coattint", tint, true) + darkening() + coatDarkParams;
            };
            if (layeredMetal && (metallic > 0 || vMetal.Varies()) &&
                (metallic >= 0.5f || transmission < 0.5f)) {
                d.type = "punkraylayered";
                roughParam("roughness");
                other << " \"float eta\" " << ior << layeredEta();
                if (noSpecular || metallic >= 1.f)
                    specWeight = 0;
                if (vSpecW.Varies() && specWeight > 0)
                    other << _Builder::Param("specularweight", vSpecW, false);
                else if (std::fabs(specWeight - 1.f) > 1e-6f)
                    other << " \"float specularweight\" " << std::min(std::max(specWeight, 0.f), 1.f);
                if (vSpecColor.Varies())
                    other << _Builder::Param("speculartint", vSpecColor, true);
                else if (specTint != GfVec3f(1.f))
                    other << " \"rgb speculartint\" " << HdPunkRay_Rgb(_Clamp01(specTint));
                other << _Builder::Param("metalweight", vMetal, false);
                if (std::fabs(metalScale - 1.f) > 1e-6f)
                    other << " \"float metalscale\" " << metalScale;
                // The edge color: specular color x weight (OpenPBR clamps the
                // weight to 1 there; pbrt's albedo spectra clamp to [0, 1]).
                const bool edgeVaries = specColorIn && (vSpecColor.Varies() || vSpecW.Varies());
                if (metalF82 || vBase.Varies() || edgeVaries) {
                    // F0 = base color (textured or primvar if so), F82 tint = edge.
                    const Val f0 = vBase.Varies() ? vBase : Val{"", _Clamp01(metalBase)};
                    const Val edge = edgeVaries ? b.Mul(vSpecColor, vSpecW, true, "edge")
                                                : Val{"", _Clamp01(metalEdge)};
                    other << _Builder::Param("metalf0", f0, true)
                          << _Builder::Param("metalf82", edge, true);
                } else {
                    // Artistic IOR (Gulbrandsen 2014): n between
                    // (1+sqrt r)/(1-sqrt r) and (1-r)/(1+r) by edge tint g,
                    // k from r and n.
                    GfVec3f n, k;
                    for (int i = 0; i < 3; ++i) {
                        const float r = std::min(std::max(metalBase[i], 0.f), 0.99f);
                        const float g = std::min(std::max(metalEdge[i], 0.f), 1.f);
                        const float sr = std::sqrt(r);
                        const float nMin = (1 - r) / (1 + r), nMax = (1 + sr) / (1 - sr);
                        n[i] = nMax * (1 - g) + nMin * g;
                        const float k2 = ((n[i] + 1) * (n[i] + 1) * r - (n[i] - 1) * (n[i] - 1)) /
                                         std::max(1 - r, 1e-6f);
                        k[i] = std::sqrt(std::max(k2, 0.f));
                    }
                    other << " \"rgb metaleta\" " << HdPunkRay_Rgb(n) << " \"rgb metalk\" " << HdPunkRay_Rgb(k);
                }
                if (sheenOn) {
                    other << _Builder::Param("sheenweight", vSheen, false)
                          << _Builder::Param("sheencolor", vSheenColor, true)
                          << _Builder::Param("sheenroughness", vSheenRough, false);
                    if (sheenOnTop)
                        other << " \"bool sheenontop\" true";
                }
                if (coatOn)
                    other << coatParams();
            } else if (metallic >= 0.5f) {
                d.type = "conductor";
                roughParam("roughness");
            } else if (transmission >= 0.5f && !thinWalled) {
                d.type = "dielectric";
                if (dispAbbe > 0) {
                    // Dispersion: two-term Cauchy n(l) = B + C / l^2 through
                    // n_d (589.3 nm) with V = (n_d - 1) / (n_F - n_C), as
                    // Typhoon. pbrt traces a non-constant eta at the hero
                    // wavelength only.
                    const double lD = 0.5893, lF = 0.4861, lC = 0.6563;  // um
                    const double C = (ior - 1.0) * (lC * lC * lF * lF / (lC * lC - lF * lF)) / dispAbbe;
                    const double B = ior - C / (lD * lD);
                    other << " \"spectrum eta\" [";
                    for (int nm = 360; nm <= 830; nm += 10) {
                        const double l = nm * 1e-3;
                        other << " " << nm << " " << std::max(B + C / (l * l), 1.0);
                    }
                    other << " ]";
                } else
                    other << " \"float eta\" " << ior;
                // MaterialX: the reflection stays at specular_roughness, only
                // the transmission gets the extra roughness (pbrt dielectric
                // "punkrayreflectionroughness", alpha like "roughness").
                const float reflRough = std::min(std::max(rough, 0.f), 1.f);
                rough = std::min(std::max(rough + transExtraRough, 0.f), 1.f);
                roughParam("roughness");
                if (roughTex.empty() && rough != reflRough)
                    other << " \"float punkrayreflectionroughness\" " << reflRough * reflRough;
                if (glassMultiScatter && rough > 0)
                    other << " \"bool punkraymultiscatter\" true";
                if (glassTopWeight > 0)
                    other << " \"float punkraytopweight\" " << glassTopWeight;
                // Interior medium, MaterialX's conversion: extinction
                // -ln(color) / depth, scattering scatter / depth, absorption
                // the difference shifted so that no channel is negative.
                const bool medium = transDepth > 1e-6f;
                if (medium) {
                    GfVec3f sigS, sigA;
                    float minA = 1e30f;
                    for (int i = 0; i < 3; ++i) {
                        const float c = std::min(std::max(transColor[i], 1e-6f), 1.f);
                        sigS[i] = std::max(transScatter[i], 0.f) / transDepth;
                        sigA[i] = -std::log(c) / transDepth - sigS[i];
                        minA = std::min(minA, sigA[i]);
                    }
                    if (minA < 0)
                        sigA -= GfVec3f(minA);
                    d.mediumName = pfx + "_interior";
                    std::ostringstream m;
                    m << "MakeNamedMedium " << HdPunkRay_Quote(d.mediumName)
                      << " \"string type\" \"homogeneous\"" << _MediumSpectrum("sigma_a", sigA)
                      << _MediumSpectrum("sigma_s", sigS) << " \"float scale\" 1"
                      << " \"float g\" " << std::min(std::max(transAniso, -0.99f), 0.99f) << "\n";
                    d.textures += m.str();
                }
                if ((!medium || tintWithMedium) && vTransColor.Varies())
                    other << _Builder::Param("transmissiontint", vTransColor, true);
                else if ((!medium || tintWithMedium) && transColor != GfVec3f(1.f))
                    other << " \"rgb transmissiontint\" " << HdPunkRay_Rgb(_Clamp01(transColor));
            } else if (noSpecular && !sheenOn && !coatOn && !sssWalk && !thinSSS &&
                       !(thinWalled && transmission > 0)) {
                d.type = "diffuse";
            } else {
                d.type = "punkraylayered";
                roughParam("roughness");
                other << " \"float eta\" " << ior << layeredEta();
                if (noSpecular)
                    specWeight = 0;
                if (coatOn)
                    other << coatParams();
                if (sheenOn) {
                    other << _Builder::Param("sheenweight", vSheen, false)
                          << _Builder::Param("sheencolor", vSheenColor, true)
                          << _Builder::Param("sheenroughness", vSheenRough, false);
                    if (sheenOnTop)
                        other << " \"bool sheenontop\" true";
                }
                // Thin wall: transmission passes straight through (eta 1),
                // under the specular layer; the diffuse base takes the rest.
                if (thinWalled && transmission > 0) {
                    const float t = std::min(transmission, 1.f);
                    vThin = b.Mul(vThin, Val{"", GfVec3f(1 - t)}, true, "thint");
                    d.baseColor *= 1 - t;
                    if (!d.baseColorTexture.empty())
                        d.baseColorTexture =
                            b.Mul(Val{d.baseColorTexture, d.baseColor}, Val{"", GfVec3f(1 - t)},
                                  true, "thin").tex;
                    other << _Builder::Param("transmittance",
                                             b.Mul(vTransColor, Val{"", GfVec3f(t)}, true, "trans"),
                                             true);
                }
                if (vSpecW.Varies() && specWeight > 0)
                    other << _Builder::Param("specularweight", vSpecW, false);
                else if (std::fabs(specWeight - 1.f) > 1e-6f)
                    other << " \"float specularweight\" " << std::min(std::max(specWeight, 0.f), 1.f);
                if (vSpecColor.Varies()) {
                    other << _Builder::Param("speculartint", vSpecColor, true);
                } else if (specTint != GfVec3f(1.f)) {
                    GfVec3f t = specTint;
                    for (int i = 0; i < 3; ++i)
                        t[i] = std::min(std::max(t[i], 0.f), 1.f);
                    other << " \"rgb speculartint\" " << HdPunkRay_Rgb(t);
                }
            }
            diffRough = std::min(std::max(diffRough, 0.f), 1.f);
            if ((diffRough > 0 || vDiffRough.Varies()) && d.type == "diffuse")
                other << _Builder::Param("roughness", vDiffRough, false);
            else if ((diffRough > 0 || vDiffRough.Varies()) && d.type == "punkraylayered")
                other << _Builder::Param("diffuseroughness", vDiffRough, false);
            if (thinSSS && d.type == "punkraylayered")
                other << _Builder::Param("diffusetransmittance", vThin, true);
            if (sssWalk && d.type == "punkraylayered" && d.mediumName.empty()) {
                other << " \"float subsurface\" " << sssW;
                d.mediumName = pfx + "_sss";
                d.textures += HdPunkRay_SubsurfaceMedium(d.mediumName, sssColor, sssRadius, sssAniso);
            }
            if (filmW > 0 && filmNm > 0 && (d.type == "punkraylayered" || d.type == "dielectric"))
                other << " \"float filmweight\" " << filmW << " \"float filmthickness\" " << filmNm
                      << " \"float filmeta\" " << filmIor;
            if (d.type != "interface")
                other << b.MaterialNormalMap(*surf, GetId().GetString());
            // GPUPLAN L17 step 4: a node graph on the opacity. The shape's
            // "alpha" on the CPU; the GPU's traversal can't run graphs, so
            // there the material tests it ("punkrayopacity", punkraylayered
            // only, and not together with emission, which is added before
            // the test). The same on both, so the images agree.
            if (b.graphTextures.count(d.opacityTexture)) {
                const bool emits = d.emission[0] > 0 || d.emission[1] > 0 || d.emission[2] > 0 ||
                                   !d.emissionTexture.empty();
                if (d.type == "punkraylayered" && !emits)
                    other << " \"texture punkrayopacity\" " << HdPunkRay_Quote(d.opacityTexture);
                else {
                    PUNKRAY_WARN("hdPunkRay: %s: the node graph on input %s can't be used %s; "
                                 "using the input's value",
                                 GetId().GetText(), opacityIn,
                                 emits ? "on a surface that emits light" : "with this kind of material");
                    d.opacityTexture.clear();
                }
            }
            d.otherParams = other.str();
            // Inputs driven by images or primvars that pbrt takes as constants
            // here (IOR, thin film, subsurface, emission, transmission weight,
            // ...): their constant value is used. Warn once per material.
            {
                const char *handled[] = {baseIn,      roughIn,      opacityIn,   baseWIn,
                                         metalIn,     specWIn,      specColorIn, coatIn,
                                         coatColorIn, coatRoughIn,  sheenIn,     sheenColorIn,
                                         sheenRoughIn, diffRoughIn, transColorIn,
                                         emitColorIn, emitWIn,
                                         thinSSS ? "subsurface_color" : nullptr};
                std::vector<std::string> fixed, graphs;
                for (const auto &c : surf->inputConnections) {
                    bool ok = false;
                    for (const char *h : handled)
                        ok = ok || (h && c.first == h);
                    if (ok || c.second.empty())
                        continue;
                    const HdMaterialNode2 *up = b.net.Node(c.second[0].upstreamNode);
                    if (TfStringEndsWith(c.first.GetString(), "normal"))
                        continue;  // MaterialNormalMap
                    if (up && !_IsTextureNode(*up) && !_IsPrimvarNode(*up) &&
                        (TfStringStartsWith(up->nodeTypeId.GetString(), "ND_convert") ||
                         TfStringStartsWith(up->nodeTypeId.GetString(), "ND_dot")))
                        up = b.net.Upstream(*up, TfToken("in"));
                    if (up && (_IsTextureNode(*up) || _IsPrimvarNode(*up)))
                        fixed.push_back(c.first.GetString());
                    else if (up && TfStringStartsWith(up->nodeTypeId.GetString(), "ND_"))
                        graphs.push_back(c.first.GetString() + " (" +
                                         up->nodeTypeId.GetString() + ")");
                }
                if (!graphs.empty())
                    PUNKRAY_WARN("hdPunkRay: %s: node graphs on %s aren't supported; using the "
                                 "inputs' values.",
                                 GetId().GetText(), TfStringJoin(graphs, ", ").c_str());
                if (!fixed.empty()) {
                    PUNKRAY_WARN("hdPunkRay: %s: %s vary (images or primvars) but are constant in "
                            "pbrt's material; using their constant values.",
                            GetId().GetText(), TfStringJoin(fixed, ", ").c_str());
                    if (HdPunkRay_HasEnv("DEBUG"))  // (hython drops Tf warnings)
                        fprintf(stderr, "hdPunkRay %s: constant in pbrt, not varied: %s\n",
                                GetId().GetText(), TfStringJoin(fixed, ", ").c_str());
                }
            }
            result = d;
            }  // !mtlxGraph
        }
    }

    // True displacement (pbrt patch 39): the displacement terminal's height
    // texture with constant scale/offset (MaterialX ND_displacement_float, or
    // UsdPreviewSurface's displacement input).
    if (res.IsHolding<HdMaterialNetworkMap>())
        _BuildDisplacement(res.UncheckedGet<HdMaterialNetworkMap>(), &result);
    // Infrared reflectance: inputs pbrt:irReflectance / pbrt:irEdge on the
    // surface shader (or the Material's terminal node).
    if (res.IsHolding<HdMaterialNetworkMap>()) {
        std::ostringstream water;
        for (auto const &kv : res.UncheckedGet<HdMaterialNetworkMap>().map)
            for (auto const &node : kv.second.nodes)
                for (auto const &p : node.parameters) {
                    if (p.first == "pbrt:water") {
                        if (p.second.IsHolding<std::string>())
                            result.water = p.second.UncheckedGet<std::string>();
                        else if (p.second.IsHolding<TfToken>())
                            result.water = p.second.UncheckedGet<TfToken>().GetString();
                        continue;
                    }
                    if (p.first == "pbrt:foamAttribute") {  // CLOSUREPLAN V6
                        if (p.second.IsHolding<std::string>())
                            result.foamAttribute = p.second.UncheckedGet<std::string>();
                        else if (p.second.IsHolding<TfToken>())
                            result.foamAttribute = p.second.UncheckedGet<TfToken>().GetString();
                        continue;
                    }
                    if (p.first == "pbrt:reflectanceSpectrum") {  // GPUPLAN L9.2
                        if (p.second.IsHolding<SdfAssetPath>()) {
                            const SdfAssetPath &a = p.second.UncheckedGet<SdfAssetPath>();
                            result.reflectanceSpectrum =
                                a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
                        } else if (p.second.IsHolding<std::string>())
                            result.reflectanceSpectrum = p.second.UncheckedGet<std::string>();
                        continue;
                    }
                    float f;
                    if (p.second.IsHolding<float>()) f = p.second.UncheckedGet<float>();
                    else if (p.second.IsHolding<double>()) f = (float)p.second.UncheckedGet<double>();
                    else continue;
                    if (p.first == "pbrt:irReflectance")
                        result.irReflectance = f;
                    else if (p.first == "pbrt:irEdge")
                        result.irEdge = std::min(std::max(f, 400.f), 1100.f);
                    else if (p.first == "pbrt:foamAmount")
                        result.foamAmount = std::min(std::max(f, 0.f), 1.f);
                    else if (p.first == "pbrt:foamThickness")
                        result.foamThickness = std::max(f, 0.f);
                    else if (p.first == "pbrt:foamBubbleSize" && f > 0)
                        result.foamBubbleSize = f;
                    else if (p.first == "pbrt:foamLiquid")
                        result.foamLiquid = f;
                    else if (p.first == "pbrt:waterChlorophyll")
                        water << " \"float chlorophyll\" " << std::max(f, 0.f);
                    else if (p.first == "pbrt:waterDissolved")
                        water << " \"float dissolved\" " << std::max(f, 0.f);
                    else if (p.first == "pbrt:waterSediment")
                        water << " \"float sediment\" " << std::max(f, 0.f);
                    else if (p.first == "pbrt:waterMetersPerUnit" && f > 0)
                        water << " \"float metersperunit\" " << f;
                }
        if (!result.water.empty())
            _MakeWater(&result, water.str(), GetId());
    }
    result.volumeParams = volume.volumeParams;
    result.densityField = volume.densityField;
    result.fireField = volume.fireField;
    result.volumePhase = volume.volumePhase;
    result.volumeNotes = volume.volumeNotes;
    result.volumeMaterialX = volume.volumeMaterialX;
    return result;
}

// CLOSUREPLAN V6: patches of foam over a surface: bubbles with a little water between them, as a layer.
static std::string _AddFoam(_ClosureWriter *w, std::string const &base, HdPunkRayMaterialDesc const &d)
{
    _Builder &b = w->b;
    auto num = [](float v) { return _ClosureWriter::Number(v); };
    std::string amount = num(d.foamAmount);
    if (!d.foamAttribute.empty()) {
        std::string tex = b.PrimvarTexture(d.foamAttribute, 1, GfVec4f(0.f), "foam", false);
        if (d.foamAmount != 1) {
            b.desc.textures += "Texture " + HdPunkRay_Quote(tex + "_amount") + " \"float\" \"scale\" \"texture tex\" " +
                               HdPunkRay_Quote(tex) + " \"float scale\" " + num(d.foamAmount) + "\n";
            tex += "_amount";
        }
        amount = w->TextureInput(tex);
    }
    const std::string liquid = b.prefix + "_foamwater";
    b.desc.textures += "Texture " + HdPunkRay_Quote(liquid) +
                       " \"spectrum\" \"constant\" \"spectrum value\" \"water-absorption\"\n";
    // (An index of 1: nothing but the top that a medium needs.) Metres, as the absorption is per metre.
    const std::string air = w->Emit("dielectric", " ior=1 roughness=0,0 scatter_mode=RT"),
                      foam = w->Emit("foam", " absorption=" + w->TextureInput(liquid) + " diameter=" +
                                                 num(d.foamBubbleSize * 1e-3f) + " liquid=" + num(d.foamLiquid)),
                      layer = w->Emit("layer", " top=" + air + " base=" + foam + " thickness=" + num(d.foamThickness * 1e-3f)),
                      over = w->Emit("layer", " top=" + layer + " base=" + base);
    return w->Emit("mix", " fg=" + over + " bg=" + base + " mix=" + amount);
}

HdPunkRayMaterialDesc HdPunkRayMaterial::_BuildClosure(VtValue const &res, HdPunkRayMaterialDesc const &plain,
                                                 std::string const &layering, bool gpu) const
{
    if (!res.IsHolding<HdMaterialNetworkMap>() || plain.type == "interface" || plain.type == "hair" ||
        (!plain.water.empty() && plain.type == "dielectric" && plain.foamAmount <= 0))
        return plain;
    const bool water = !plain.water.empty() && plain.type == "dielectric";
    HdMaterialNetworkMap const &map = res.UncheckedGet<HdMaterialNetworkMap>();
    const HdMaterialNetwork2 net = HdConvertToHdMaterialNetwork2(map);
    // The surface shader, behind an ND_surfacematerial or not.
    auto shader = [](const HdMaterialNetwork2 &net, SdfPath *path) -> const HdMaterialNode2 * {
        const HdMaterialNode2 *n = _Net{net}.Node(*path);
        if (_Is(n, "ND_surfacematerial"))
            n = _Net{net}.Upstream(*n, TfToken("surfaceshader"), nullptr, path);
        return n;
    };
    auto term = net.terminals.find(HdMaterialTerminalTokens->surface);
    if (term == net.terminals.end())
        return plain;
    SdfPath top = term->second.upstreamNode;
    const HdMaterialNode2 *surf = shader(net, &top);
    // (A UsdPreviewSurface has no such graph, and an unlit surface no layers.)
    if (!surf || !TfStringStartsWith(surf->nodeTypeId.GetString(), "ND_") || _Is(surf, "ND_surface_unlit")) {
        if (plain.foamAmount > 0)
            PUNKRAY_WARN("hdPunkRay: %s: foam needs a MaterialX surface; ignored.", GetId().GetText());
        return plain;
    }
    const std::string id = GetId().GetString(), type = surf->nodeTypeId.GetString();
    auto standard = [&](const std::string &why) {
        PUNKRAY_WARN("hdPunkRay: %s: rendered with the standard material, not as layers: %s", id.c_str(), why.c_str());
        if (HdPunkRay_HasEnv("DUMP_MATERIALS"))  // (hython shows no Tf warnings)
            fprintf(stderr, "hdPunkRay not layers %s: %s\n", id.c_str(), why.c_str());
        return plain;
    };
    if (plain.irReflectance >= 0 || !plain.reflectanceSpectrum.empty())
        return standard("it has an infrared reflectance or a measured spectrum");

    // Without this pbrt would stop at a material it can't take, and there would be no picture at all.
    auto fits = [&](const std::string &closure, std::string *why) {
#ifdef PUNKRAY_CLOSURE_CHECK
        return HdPunkRay_ClosureFits(closure, gpu, why);
#else
        return true;
#endif
    };

    // For albedo scaling the graph keeps its approximations, unless light gets into the material: those
    // pbrt follows through the layers all the same.
    for (bool walk = layering != "albedo";; walk = true) {
        HdMaterialNetwork2 graph = net;
        SdfPath path = top;
        // Standard Surface's MaterialX graph leaves transmission_depth and _scatter out: colored glass is the
        // standard material's medium there, not a tint.
        const bool filled = _Is(surf, "ND_standard_surface") && !plain.mediumName.empty() &&
                            _Float(*surf, "transmission", 0) > 0 && _Float(*surf, "transmission_depth", 0) > 0 &&
                            _Float(*surf, "subsurface", 0) <= 0;
        if (filled) {
            graph.nodes[top].parameters[TfToken("transmission_color")] = VtValue(GfVec3f(1));
            graph.nodes[top].inputConnections.erase(TfToken("transmission_color"));
        }
        std::string why;
        if (!HdPunkRay_ExpandClosures(&graph, &path, walk, _delegate, &why))
            return standard(why);
        const HdMaterialNode2 *s = shader(graph, &path);
        if (!s || s->nodeTypeId != TfToken("ND_surface"))
            return standard(type + " has no BSDF graph");

        _Builder b{_Net{graph}, TfMakeValidIdentifier(id) + "_c", HdPunkRayMaterialDesc{}, 0, _delegate};
        b.warnDropped = true;
        _ClosureWriter w{b};
        w.observed = walk && (_Is(surf, "ND_open_pbr_surface") || _Is(surf, "ND_standard_surface"));
        std::string root;
        try {
            if (water) {
                // The same surface as _MakeWater's: water's index per wavelength, the shader's roughness.
                static const std::regex rough("\"float roughness\" ([-+.eE0-9]+)");
                std::smatch m;
                const std::string r = std::regex_search(plain.otherParams, m, rough) ? m[1].str() : "0";
                if (plain.otherParams.find("\"texture roughness\"") != std::string::npos)
                    w.Note("water with foam on it is smooth: a roughness that varies isn't supported there");
                const std::string n = b.prefix + "_water";
                b.desc.textures += "Texture " + HdPunkRay_Quote(n) +
                                   " \"spectrum\" \"constant\" \"spectrum value\" \"water\"\n";
                root = w.Emit("dielectric", " ior=" + w.TextureInput(n) + " roughness=" + r + "," + r + " scatter_mode=RT");
                w.seeThrough = w.refracts = true;
            } else
                root = w.Child(*s, "bsdf", true, 1);
            if (plain.foamAmount > 0)
                root = _AddFoam(&w, root, plain);
        } catch (const _ClosureWriter::Unsupported &u) {
            return standard(u.what + " isn't supported in layers");
        }
        if (!walk && w.seeThrough)
            continue;
        const bool thin = _Float(*s, "thin_walled", 0) > .5f || _Float(*surf, "thin_walled", 0) > .5f;
        if (thin && w.refracts)
            return standard("clear glass with thin walls isn't supported in layers yet");
        if (w.refracts && _Float(*surf, "transmission_dispersion_scale", 0) > 0)
            return standard("dispersion isn't supported in layers yet");

        if (!fits(w.text + "out bsdf=" + root, &why))
            return standard(why + (gpu ? " (on the GPU)" : ""));

        HdPunkRayMaterialDesc d;
        d.type = "punkrayclosure";
        d.writeReflectance = false;
        d.baseColor = plain.baseColor;
        d.uvPrimvar = plain.uvPrimvar;
        // (pbrt:transmitAovs off: passes seen through glass stop here.)
        d.otherParams = w.Closure("out bsdf=" + root + (_Float(*surf, "pbrt:transmitAovs", 1) > 0 ? "" : " aovs=stop"));
        if (layering == "albedo")
            d.otherParams += " \"string layering\" \"albedo\"";
        w.Interior(&b.desc);
        if ((filled || water) && b.desc.mediumName.empty()) {
            std::istringstream lines(plain.textures);
            for (std::string line; std::getline(lines, line);)
                if (TfStringStartsWith(line, "MakeNamedMedium " + HdPunkRay_Quote(plain.mediumName)))
                    b.desc.textures += line + "\n", b.desc.mediumName = plain.mediumName;
        }

        // Emission: one color, or a texture made from the EDFs.
        const HdMaterialNode2 *edf = b.net.Upstream(*s, TfToken("edf"));
        if (!w.PlainEmission(edf, &d.emission)) {
            d.emission = GfVec3f(0);
            _ClosureWriter e{b};
            try {
                const std::string light = e.Child(*s, "edf", true, 1);
                if (light != "none") {
                    if (!fits(e.text + "out edf=" + light, &why))
                        return standard("the light it emits: " + why + (gpu ? " (on the GPU)" : ""));
                    d.emissionTexture = b.prefix + "_glow";
                    b.desc.textures += "Texture " + HdPunkRay_Quote(d.emissionTexture) +
                                       " \"spectrum\" \"punkrayclosureemission\"" + e.Closure("out edf=" + light) + "\n";
                }
            } catch (const _ClosureWriter::Unsupported &u) {
                w.Note(u.what + " (light it emits) isn't supported");
            }
            w.notes.insert(w.notes.end(), e.notes.begin(), e.notes.end());
        }

        // Opacity and the normal map: read from the shader itself.
        _Builder o{_Net{net}, TfMakeValidIdentifier(id) + "_o", HdPunkRayMaterialDesc{}, 0, _delegate};
        o.warnDropped = true;
        const char *in = TfStringStartsWith(type, "ND_open_pbr_surface") ? "geometry_opacity"
                         : TfStringStartsWith(type, "ND_standard_surface") || type == "ND_surface" ? "opacity" : nullptr;
        if (in) {
            d.opacity = plain.opacity;
            d.opacityTexture = o.Texture(*surf, in, false);
        } else {
            d.opacity = _Float(*s, "opacity", 1);
            d.opacityTexture = b.Texture(*s, "opacity", false);
        }
        if (o.graphTextures.count(d.opacityTexture) || b.graphTextures.count(d.opacityTexture))
            return standard("a node graph on its opacity isn't supported in layers yet");
        d.otherParams += o.MaterialNormalMap(*surf, id);

        d.textures = b.desc.textures + o.desc.textures;
        d.mediumName = b.desc.mediumName;
        d.surfacePrimvars = b.desc.surfacePrimvars;
        for (auto const &pv : o.desc.surfacePrimvars)
            if (std::find(d.surfacePrimvars.begin(), d.surfacePrimvars.end(), pv) == d.surfacePrimvars.end())
                d.surfacePrimvars.push_back(pv);
        for (const std::string &note : w.notes) {
            PUNKRAY_WARN("hdPunkRay: %s: layers: %s", id.c_str(), note.c_str());
            if (HdPunkRay_HasEnv("DUMP_MATERIALS"))
                fprintf(stderr, "hdPunkRay layers note %s: %s\n", id.c_str(), note.c_str());
        }
        _BuildDisplacement(map, &d);
        d.volumeParams = plain.volumeParams;
        d.densityField = plain.densityField;
        d.fireField = plain.fireField;
        d.volumePhase = plain.volumePhase;
        d.volumeNotes = plain.volumeNotes;
        d.volumeMaterialX = plain.volumeMaterialX;
        if (HdPunkRay_HasEnv("DUMP_MATERIALS"))
            fprintf(stderr, "hdPunkRay layers %s: %s\n", id.c_str(), d.otherParams.c_str());
        return d;
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
