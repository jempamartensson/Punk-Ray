// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// Procedural displacement (pbrt patch 41): compiles the MaterialX graph that
// drives a displacement node into pbrt's punkraygraph register program
// (src/pbrt/util/punkraygraph.h in the pbrt fork). Nodes are implemented
// directly (math, geometry, noise, image) or expanded through their stdlib
// nodegraph; unauthored inputs take the nodedef defaults (values or default
// geomprops), all from mtlxStdlib.inc (tools/make_mtlx_defaults.py).

#include "hdPunkRay.h"

#include "pxr/usd/sdf/assetPath.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/tf/pathUtils.h"
#include "pxr/base/tf/stringUtils.h"

#include <filesystem>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

struct PortRow {
    const char *nodedef, *node, *port, *type, *value, *geomprop;
    bool isOutput;
};
const PortRow kPorts[] = {
#define HDPUNKRAY_MTLX_PORTS
#include "mtlxStdlib.inc"
#undef HDPUNKRAY_MTLX_PORTS
};
struct GraphRow {
    const char *nodedef, *node, *category, *type, *input, *value, *nodename, *output,
        *interfacename;
};
const GraphRow kGraphs[] = {
#define HDPUNKRAY_MTLX_GRAPHS
#include "mtlxStdlib.inc"
#undef HDPUNKRAY_MTLX_GRAPHS
};

struct Port {
    std::string name, type, value, geomprop;
};
struct NodeDef {
    std::string name, category;
    std::vector<Port> inputs, outputs;
    const Port *Input(const std::string &n) const {
        for (const Port &p : inputs)
            if (p.name == n)
                return &p;
        return nullptr;
    }
};
struct GInput {
    std::string name, type, value, nodename, output, interfacename;
};
struct GNode {
    std::string name, category, type;
    std::vector<GInput> inputs;
};
struct GOutput {
    std::string name, type, nodename, output;
};
struct NodeGraph {
    std::vector<GNode> nodes;
    std::vector<GOutput> outputs;
    const GNode *Node(const std::string &n) const {
        for (const GNode &g : nodes)
            if (g.name == n)
                return &g;
        return nullptr;
    }
};

struct Library {
    std::unordered_map<std::string, NodeDef> defs;
    std::unordered_map<std::string, std::vector<const NodeDef *>> byCategory;
    std::unordered_map<std::string, NodeGraph> graphs;  // by nodedef
};

const Library &Lib()
{
    static const Library lib = [] {
        Library l;
        for (const PortRow &r : kPorts) {
            NodeDef &d = l.defs[r.nodedef];
            d.name = r.nodedef;
            d.category = r.node;
            (r.isOutput ? d.outputs : d.inputs).push_back({r.port, r.type, r.value, r.geomprop});
        }
        for (auto &kv : l.defs)
            l.byCategory[kv.second.category].push_back(&kv.second);
        for (const GraphRow &r : kGraphs) {
            NodeGraph &g = l.graphs[r.nodedef];
            if (!*r.node) {  // graph output
                g.outputs.push_back({r.input, r.type, r.nodename, r.output});
            } else if (*r.category) {  // node row
                g.nodes.push_back({r.node, r.category, r.type, {}});
            } else if (!g.nodes.empty()) {
                g.nodes.back().inputs.push_back(
                    {r.input, r.type, r.value, r.nodename, r.output, r.interfacename});
            }
        }
        return l;
    }();
    return lib;
}

int Width(const std::string &type)
{
    if (type == "vector2") return 2;
    if (type == "vector3" || type == "color3") return 3;
    if (type == "vector4" || type == "color4") return 4;
    return 1;
}

bool IsNumeric(const std::string &type)
{
    return type == "float" || type == "integer" || type == "boolean" || type == "vector2" ||
           type == "vector3" || type == "color3" || type == "vector4" || type == "color4";
}

using V4 = std::array<float, 4>;

// A compiled value: a register, or a string (uniform string/filename input).
struct Val {
    int reg = -1;
    int width = 1;
    bool isString = false;
    std::string str;
    bool isConst = false;
    V4 constVal{0, 0, 0, 0};
    bool ok() const { return isString || reg >= 0; }
};

struct CompileError {
    std::string what;
};

[[noreturn]] void Fail(const std::string &what)
{
    throw CompileError{what};
}

V4 ParseValue(const std::string &s, const std::string &type)
{
    if (type == "boolean")
        return s == "true" ? V4{1, 1, 1, 1} : V4{0, 0, 0, 0};
    std::vector<float> f;
    for (const std::string &t : TfStringSplit(s, ","))
        f.push_back(float(std::atof(t.c_str())));
    if (f.empty())
        f.push_back(0.f);
    if (f.size() == 1)
        return V4{f[0], f[0], f[0], f[0]};
    V4 v{0, 0, 0, 0};
    for (size_t i = 0; i < f.size() && i < 4; ++i)
        v[i] = f[i];
    return v;
}

class Compiler {
  public:
    Compiler(const HdMaterialNetwork2 &net, HdPunkRayRenderDelegate *delegate,
             bool surface = false, bool foldOnly = false)
        : _net(net), _delegate(delegate), _surface(surface), _foldOnly(foldOnly) {}

    // A normal (GPUPLAN L17 step 3): the hit's tangents are known, and bump
    // maps' heights are programs of their own.
    bool normal = false;
    std::vector<std::string> heights;
    int WorldFrame(const char *op) { return Emit(op, {1}, 3).reg; }
    // x t + y b + z n, normalized.
    Val FromTangentSpace(int v, int sx, int sy, int t, int b, int n)
    {
        const int x = Emit("mul", {Emit("ext", {v, 0}, 1).reg, sx}, 1).reg;
        const int y = Emit("mul", {Emit("ext", {v, 1}, 1).reg, sy}, 1).reg;
        const int z = Emit("ext", {v, 2}, 1).reg;
        const int xy = Emit("add", {Emit("mul", {t, x}, 3).reg, Emit("mul", {b, y}, 3).reg}, 3).reg;
        return Emit("norm", {Emit("add", {xy, Emit("mul", {n, z}, 3).reg}, 3).reg, 3}, 3);
    }

    // Surface inputs (GPUPLAN L17): images with their color space.
    std::vector<HdPunkRaySurfaceGraph::Image> surfaceImages;

    std::ostringstream code;
    std::vector<std::string> images;
    std::vector<std::pair<std::string, int>> primvars;

    int PrimvarSlot(const std::string &name, int width)
    {
        for (size_t i = 0; i < primvars.size(); ++i)
            if (primvars[i].first == name && primvars[i].second == width)
                return int(i);
        primvars.push_back({name, width});
        return int(primvars.size() - 1);
    }
    int nextReg = 0;

    int NewReg() { return nextReg++; }

    Val Const(V4 v, int width)
    {
        auto it = _consts.find(v);
        Val r;
        r.width = width;
        r.isConst = true;
        r.constVal = v;
        if (it != _consts.end()) {
            r.reg = it->second;
            return r;
        }
        r.reg = NewReg();
        _consts[v] = r.reg;
        _constRegs[r.reg] = v;
        code << "c " << r.reg << " " << v[0] << " " << v[1] << " " << v[2] << " " << v[3]
             << ";";
        return r;
    }
    Val ConstF(float f) { return Const(V4{f, f, f, f}, 1); }

    // Surface inputs: an operation on constants is done here (as pbrt's
    // evaluator does it), so a constant graph is a constant.
    std::optional<V4> Fold(const std::string &op, const std::vector<int> &a) const
    {
        if (!_surface)
            return {};
        static const std::map<std::string, int> regs = {
            {"abs", 1},  {"sign", 1}, {"floor", 1}, {"ceil", 1}, {"round", 1}, {"fract", 1},
            {"sqrt", 1}, {"sin", 1},  {"cos", 1},   {"exp", 1},  {"ln", 1},    {"add", 2},
            {"sub", 2},  {"mul", 2},  {"div", 2},   {"pow", 2},  {"min", 2},   {"max", 2},
            {"clamp", 3}, {"mix", 3}, {"ext", 1},   {"cvt", 1},  {"dot", 2},   {"ifgt", 4},
            {"ifge", 4}, {"ifeq", 4}, {"comb", -1}};
        auto it = regs.find(op);
        if (it == regs.end())
            return {};
        const int n = it->second < 0 ? int(a.size()) : it->second;
        std::vector<V4> x;
        for (int i = 0; i < n; ++i) {
            auto c = _constRegs.find(a[i]);
            if (c == _constRegs.end())
                return {};
            x.push_back(c->second);
        }
        V4 r{0, 0, 0, 0};
        auto each = [&](auto f) {
            for (int k = 0; k < 4; ++k)
                r[k] = f(k);
        };
        if (op == "abs") each([&](int k) { return std::fabs(x[0][k]); });
        else if (op == "sign") each([&](int k) { return x[0][k] > 0 ? 1.f : x[0][k] < 0 ? -1.f : 0.f; });
        else if (op == "floor") each([&](int k) { return std::floor(x[0][k]); });
        else if (op == "ceil") each([&](int k) { return std::ceil(x[0][k]); });
        else if (op == "round") each([&](int k) { return std::round(x[0][k]); });
        else if (op == "fract") each([&](int k) { return x[0][k] - std::floor(x[0][k]); });
        else if (op == "sqrt") each([&](int k) { return std::sqrt(x[0][k]); });
        else if (op == "sin") each([&](int k) { return std::sin(x[0][k]); });
        else if (op == "cos") each([&](int k) { return std::cos(x[0][k]); });
        else if (op == "exp") each([&](int k) { return std::exp(x[0][k]); });
        else if (op == "ln") each([&](int k) { return std::log(x[0][k]); });
        else if (op == "add") each([&](int k) { return x[0][k] + x[1][k]; });
        else if (op == "sub") each([&](int k) { return x[0][k] - x[1][k]; });
        else if (op == "mul") each([&](int k) { return x[0][k] * x[1][k]; });
        else if (op == "div") each([&](int k) { return x[0][k] / x[1][k]; });
        else if (op == "pow") each([&](int k) { return std::pow(x[0][k], x[1][k]); });
        else if (op == "min") each([&](int k) { return std::min(x[0][k], x[1][k]); });
        else if (op == "max") each([&](int k) { return std::max(x[0][k], x[1][k]); });
        else if (op == "clamp")
            each([&](int k) { return std::min(std::max(x[0][k], x[1][k]), x[2][k]); });
        else if (op == "mix")
            each([&](int k) { return x[1][k] + (x[0][k] - x[1][k]) * x[2][k]; });
        else if (op == "ext") each([&](int) { return x[0][std::clamp(a[1], 0, 3)]; });
        else if (op == "cvt") {
            if (a[1] == 1)
                each([&](int) { return x[0][0]; });
            else
                each([&](int k) { return k < a[1] ? x[0][k] : (k == 3 && a[2] == 4) ? 1.f : 0.f; });
        } else if (op == "dot") {
            float d = 0;
            for (int k = 0; k < std::clamp(a[2], 1, 4); ++k)
                d += x[0][k] * x[1][k];
            each([&](int) { return d; });
        } else if (op == "comb") {
            for (int k = 0; k < n && k < 4; ++k)
                r[k] = x[k][0];
        } else {
            const float p = x[0][0], q = x[1][0];
            r = x[(op == "ifgt" ? p > q : op == "ifge" ? p >= q : p == q) ? 2 : 3];
        }
        // (Lanes a value doesn't have may be 0 / 0.)
        for (float &f : r)
            if (!std::isfinite(f))
                f = 0;
        return r;
    }

    Val Emit(const char *op, std::initializer_list<int> args, int width)
    {
        if (std::optional<V4> f = Fold(op, args))
            return Const(*f, width);
        if (_surface) {
            // What a hit doesn't have (PunkRayGraphShader in pbrt's textures.h).
            const std::string o = op;
            const bool object = args.size() == 1 && *args.begin() == 0;
            if (o == "pos" && object)  // the points, as a primvar
                return Emit("pv", {PrimvarSlot(HdPunkRay_ObjectPPrimvar, 3), ConstF(0).reg}, 3);
            if (o == "nrm" && object)
                Fail("object-space normals aren't supported on surface inputs");
            if ((o == "tan3" || o == "btan") && normal && object)
                Fail("object-space tangents aren't supported on surface inputs");
            if ((o == "tan3" || o == "btan") && !normal)
                Fail("tangents aren't supported on surface inputs");
            if (o == "ext" && _alphaRegs.count(*args.begin()) && *(args.begin() + 1) == 3)
                Fail("an image's alpha isn't supported in node graphs");
        }
        Val r;
        r.reg = NewReg();
        r.width = width;
        code << op << " " << r.reg;
        for (int a : args)
            code << " " << a;
        code << ";";
        return r;
    }

    // ---- Hydra nodes --------------------------------------------------------

    using Resolver = std::function<Val(const std::string &)>;

    Val HydraOutput(const HdMaterialNode2 &node, const std::string &output)
    {
        auto key = std::make_pair((const void *)&node, output);
        auto it = _memo.find(key);
        if (it != _memo.end())
            return it->second;
        const std::string nodedef = node.nodeTypeId.GetString();
        if (_surface && TfStringStartsWith(nodedef, "Usd"))
            return _memo[key] = UsdNode(node, nodedef, output);
        auto d = Lib().defs.find(nodedef);
        if (d == Lib().defs.end())
            Fail("unknown node " + nodedef);
        Resolver in = [this, &node, def = &d->second](const std::string &name) {
            auto c = node.inputConnections.find(TfToken(name));
            if (c != node.inputConnections.end() && !c->second.empty()) {
                const HdMaterialConnection2 &conn = c->second.front();
                auto up = _net.nodes.find(conn.upstreamNode);
                if (up == _net.nodes.end())
                    Fail("missing upstream node " + conn.upstreamNode.GetString());
                return HydraOutput(up->second, conn.upstreamOutputName.GetString());
            }
            auto p = node.parameters.find(TfToken(name));
            if (p != node.parameters.end()) {
                const Port *port = def->Input(name);
                return FromVtValue(p->second, port ? port->type : std::string("float"));
            }
            return Default(*def, name);
        };
        const HdMaterialNode2 *outer = _graphNode;
        _graphNode = &node;
        Val v = CompileNode(d->second, in, output.empty() ? "out" : output, &node);
        _graphNode = outer;
        _memo[key] = v;
        return v;
    }

    // UsdPreviewSurface's own nodes (surface inputs).
    Val UsdNode(const HdMaterialNode2 &node, const std::string &type, const std::string &output)
    {
        auto input = [&](const char *name, const Val &def) -> Val {
            auto c = node.inputConnections.find(TfToken(name));
            if (c != node.inputConnections.end() && !c->second.empty()) {
                auto up = _net.nodes.find(c->second.front().upstreamNode);
                if (up == _net.nodes.end())
                    Fail("missing upstream node");
                return HydraOutput(up->second, c->second.front().upstreamOutputName.GetString());
            }
            auto p = node.parameters.find(TfToken(name));
            return p == node.parameters.end() ? def : FromVtValue(p->second, "float");
        };
        auto token = [&](const char *name) {
            auto p = node.parameters.find(TfToken(name));
            return p == node.parameters.end() ? std::string() : Str(FromVtValue(p->second, "string"));
        };
        if (TfStringStartsWith(type, "UsdPrimvarReader_")) {
            const std::string name = token("varname"), t = type.substr(type.rfind('_') + 1);
            const int w = t == "float2" ? 2 : t == "float4" ? 4 : (t == "float" || t == "int") ? 1 : 3;
            if (name.empty() || t == "string" || t == "matrix")
                Fail("unsupported " + type);
            if (w == 2 && (name == "st" || name == "uv"))
                return Emit("uv", {}, 2);
            return Emit("pv", {PrimvarSlot(name, w), R(input("fallback", ConstF(0)), "fallback")}, w);
        }
        if (type == "UsdTransform2d") {  // scale, rotate (counterclockwise), translate
            Val s = Emit("mul", {R(input("in", Emit("uv", {}, 2)), "in"),
                                 R(input("scale", Const(V4{1, 1, 0, 0}, 2)), "scale")}, 2);
            Val angle = Emit("mul", {R(input("rotation", ConstF(0)), "rotation"), ConstF(-1).reg}, 1);
            Val t = Emit("rot2", {s.reg, angle.reg}, 2);
            return Emit("add", {t.reg, R(input("translation", ConstF(0)), "translation")}, 2);
        }
        if (type != "UsdUVTexture")
            Fail("unsupported node " + type);
        const bool color = output == "rgb";
        const int lane = output == "r" ? 0 : output == "g" ? 1 : output == "b" ? 2 : -1;
        if (!color && lane < 0)
            Fail("an image's alpha isn't supported in node graphs");
        std::string space = token("sourceColorSpace");
        if (space.empty())
            space = token("colorSpace:file");
        // (As _Builder::Texture: "auto" decodes 8-bit colours, not data.)
        auto wrap = [&](const char *name) {
            const std::string m = token(name);
            return m == "clamp" ? 1 : m == "black" ? 2 : m == "mirror" ? 3 : 0;
        };
        Val img = ImageLookup(token("file"), color && space != "raw" ? "sRGB" : "linear",
                              !color || space == "raw" ? "" : space == "sRGB" ? "srgb" : "file",
                              R(input("st", Emit("uv", {}, 2)), "st"), Const(V4{0, 0, 0, 0}, 3).reg,
                              3, wrap("wrapS"), wrap("wrapT"));
        Val m = Emit("mul", {img.reg, R(input("scale", ConstF(1)), "scale")}, 3);
        Val v = Emit("add", {m.reg, R(input("bias", ConstF(0)), "bias")}, 3);
        return color ? v : Emit("ext", {v.reg, lane}, 1);
    }

    // Image `file` in a surface graph. `space` as pbrt's "punkraygraphspaces".
    Val ImageLookup(std::string file, std::string encoding, std::string space, int st, int def,
                    int W, int uwrap, int vwrap)
    {
        if (_foldOnly)
            Fail("an image");
        if (TfStringStartsWith(file, "op:")) {  // COPs hold linear working-space values
            file = _delegate ? _delegate->GetHoudiniImage(file) : std::string();
            encoding = "linear";
            space = "";
        } else if (!file.empty() && _delegate) {
            const std::string ext = TfStringToLower(TfGetExtension(file));
            if (ext == "tx" || ext == "tif" || ext == "tiff" || ext == "rat") {
                const std::string c = _delegate->GetConvertedImage(file);
                if (!c.empty())
                    file = c;
            }
        }
        if (file.empty())
            Fail("an image without a file");
        if (!HdPunkRay_SupportedImage(file))
            Fail("unsupported image format: " + file);
        const bool tiled = HdPunkRay_TileToken(file) != nullptr;
        if (tiled ? HdPunkRay_ListTiles(file).empty() : !std::filesystem::exists(file))
            Fail("image file not found: " + file);
        if (tiled)
            uwrap = vwrap = 0;
        const bool clamp = uwrap != 0 && vwrap != 0;
        int index = -1;
        for (size_t i = 0; i < surfaceImages.size(); ++i) {
            const auto &im = surfaceImages[i];
            if (im.file == file && im.encoding == encoding && im.space == space && im.clamp == clamp)
                index = int(i);
        }
        if (index < 0) {
            index = int(surfaceImages.size());
            surfaceImages.push_back({file, encoding, space, clamp});
        }
        Val v = Emit("img", {index, st, def, W, uwrap, vwrap}, W);
        if (W == 4)
            _alphaRegs.insert(v.reg);
        return v;
    }

    Val FromVtValue(const VtValue &v, const std::string &type)
    {
        if (v.IsHolding<float>())
            return ConstF(v.UncheckedGet<float>());
        if (v.IsHolding<double>())
            return ConstF(float(v.UncheckedGet<double>()));
        if (v.IsHolding<int>())
            return ConstF(float(v.UncheckedGet<int>()));
        if (v.IsHolding<bool>())
            return ConstF(v.UncheckedGet<bool>() ? 1.f : 0.f);
        if (v.IsHolding<GfVec2f>()) {
            GfVec2f c = v.UncheckedGet<GfVec2f>();
            return Const(V4{c[0], c[1], 0, 0}, 2);
        }
        if (v.IsHolding<GfVec3f>()) {
            GfVec3f c = v.UncheckedGet<GfVec3f>();
            return Const(V4{c[0], c[1], c[2], 0}, 3);
        }
        if (v.IsHolding<GfVec4f>()) {
            GfVec4f c = v.UncheckedGet<GfVec4f>();
            return Const(V4{c[0], c[1], c[2], c[3]}, 4);
        }
        Val s;
        s.isString = true;
        if (v.IsHolding<std::string>())
            s.str = v.UncheckedGet<std::string>();
        else if (v.IsHolding<TfToken>())
            s.str = v.UncheckedGet<TfToken>().GetString();
        else if (v.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath &a = v.UncheckedGet<SdfAssetPath>();
            s.str = a.GetResolvedPath().empty() ? a.GetAssetPath() : a.GetResolvedPath();
        } else if (IsNumeric(type)) {
            Fail("unsupported value type for a " + type + " input");
        }
        return s;
    }

    Val Default(const NodeDef &def, const std::string &name)
    {
        const Port *p = def.Input(name);
        if (!p) {
            Val none;
            return none;
        }
        if (!p->geomprop.empty())
            return GeomProp(p->geomprop, p->type);
        if (!IsNumeric(p->type)) {
            Val s;
            s.isString = true;
            s.str = p->value;
            return s;
        }
        return Const(ParseValue(p->value, p->type), Width(p->type));
    }

    Val GeomProp(const std::string &g, const std::string &type)
    {
        if (g == "UV0")
            return Emit("uv", {}, 2);
        const int space = TfStringEndsWith(g, "world") ? 1 : 0;
        if (TfStringStartsWith(g, "P"))
            return Emit("pos", {space}, 3);
        if (TfStringStartsWith(g, "N"))
            return Emit("nrm", {space}, 3);
        if (TfStringStartsWith(g, "T"))
            return Emit("tan3", {space}, 3);
        if (TfStringStartsWith(g, "B"))
            return Emit("btan", {space}, 3);
        Fail("unsupported default geomprop " + g);
    }

    // ---- nodes -------------------------------------------------------------

    // Compile `def` with inputs from `in`; `hd` is the Hydra node (for
    // metadata such as colorSpace:file), or null inside nodegraphs.
    Val CompileNode(const NodeDef &def, const Resolver &in, const std::string &output,
                    const HdMaterialNode2 *hd)
    {
        auto g = Lib().graphs.find(def.name);
        if (g != Lib().graphs.end() && !Native(def))
            return Expand(def, g->second, in, output);
        return Primitive(def, in, output, hd);
    }

    // Categories implemented directly even when a nodegraph exists.
    static bool Native(const NodeDef &def)
    {
        static const char *native[] = {"noise2d",   "noise3d",   "fractal2d", "fractal3d",
                                       "smoothstep", "convert",  "separate2", "separate3",
                                       "separate4", "distance"};
        for (const char *n : native)
            if (def.category == n)
                return true;
        return false;
    }

    Val Expand(const NodeDef &def, const NodeGraph &graph, const Resolver &outer,
               const std::string &output)
    {
        auto memo = std::make_shared<std::map<std::string, Val>>();
        std::function<Val(const std::string &, const std::string &)> nodeOut;
        nodeOut = [&, memo](const std::string &nodeName, const std::string &out) -> Val {
            const std::string key = nodeName + "." + out;
            auto it = memo->find(key);
            if (it != memo->end())
                return it->second;
            const GNode *gn = graph.Node(nodeName);
            if (!gn)
                Fail("nodegraph of " + def.name + ": no node " + nodeName);
            const NodeDef &nd = Resolve(*gn);
            Resolver in = [&, gn, ndp = &nd](const std::string &name) -> Val {
                for (const GInput &i : gn->inputs) {
                    if (i.name != name)
                        continue;
                    if (!i.nodename.empty())
                        return nodeOut(i.nodename, i.output.empty() ? "out" : i.output);
                    if (!i.interfacename.empty()) {
                        Val v = outer(i.interfacename);
                        if (v.ok())
                            return v;
                        return Default(def, i.interfacename);
                    }
                    if (!IsNumeric(i.type)) {
                        Val s;
                        s.isString = true;
                        s.str = i.value;
                        return s;
                    }
                    return Const(ParseValue(i.value, i.type), Width(i.type));
                }
                return Default(*ndp, name);
            };
            Val v = CompileNode(nd, in, out, nullptr);
            (*memo)[key] = v;
            return v;
        };
        for (const GOutput &o : graph.outputs)
            if (o.name == output) {
                if (o.nodename.empty()) {  // output connected straight to an interface input
                    Fail("nodegraph of " + def.name + ": unsupported output");
                }
                return nodeOut(o.nodename, o.output.empty() ? "out" : o.output);
            }
        Fail("nodegraph of " + def.name + ": no output " + output);
    }

    // The nodedef of a nodegraph node: its category, output type and the
    // types of the inputs it sets.
    const NodeDef &Resolve(const GNode &gn)
    {
        auto c = Lib().byCategory.find(gn.category);
        if (c == Lib().byCategory.end())
            Fail("unknown node category " + gn.category);
        const NodeDef *best = nullptr;
        for (const NodeDef *d : c->second) {
            if (gn.type != "multioutput" &&
                (d->outputs.empty() || d->outputs.front().type != gn.type))
                continue;
            bool match = true;
            for (const GInput &i : gn.inputs) {
                const Port *p = d->Input(i.name);
                if (!p || (!i.type.empty() && p->type != i.type)) {
                    match = false;
                    break;
                }
            }
            if (match) {
                best = d;
                break;
            }
        }
        if (!best)
            Fail("no nodedef for " + gn.category + " (" + gn.type + ")");
        return *best;
    }

    int R(const Val &v, const char *what)
    {
        if (v.reg < 0)
            Fail(std::string("input ") + what + " is not numeric");
        return v.reg;
    }

    std::string Str(const Val &v)
    {
        return v.isString ? v.str : std::string();
    }

    int IntConst(const Val &v, const char *what)
    {
        if (!v.isConst)
            Fail(std::string("input ") + what + " must be constant");
        return int(v.constVal[0]);
    }

    Val Primitive(const NodeDef &def, const Resolver &in, const std::string &output,
                  const HdMaterialNode2 *hd)
    {
        const std::string &c = def.category;
        const std::string outType = def.outputs.empty() ? "float" : def.outputs.front().type;
        if (!IsNumeric(outType) && c != "separate2" && c != "separate3" && c != "separate4")
            Fail(def.name + ": unsupported output type " + outType);
        const int W = Width(outType);
        auto I = [&](const char *name) { return R(in(name), name); };
        auto inW = [&](const char *name) {
            const Port *p = def.Input(name);
            return p ? Width(p->type) : 1;
        };

        static const std::map<std::string, const char *> unary = {
            {"absval", "abs"}, {"sign", "sign"}, {"floor", "floor"}, {"ceil", "ceil"},
            {"round", "round"}, {"fract", "fract"}, {"sin", "sin"}, {"cos", "cos"},
            {"tan", "tan"}, {"asin", "asin"}, {"acos", "acos"}, {"sqrt", "sqrt"},
            {"ln", "ln"}, {"exp", "exp"}};
        static const std::map<std::string, const char *> binary = {
            {"add", "add"}, {"subtract", "sub"}, {"multiply", "mul"}, {"divide", "div"},
            {"modulo", "mod"}, {"power", "pow"}, {"min", "min"}, {"max", "max"}};
        if (auto u = unary.find(c); u != unary.end())
            return Emit(u->second, {I("in")}, W);
        if (auto b = binary.find(c); b != binary.end())
            return Emit(b->second, {I("in1"), I("in2")}, W);
        if (c == "atan2")
            return Emit("atan2", {I("iny"), I("inx")}, W);
        if (c == "constant" || c == "dot")
            return in(c == "constant" ? "value" : "in");
        if (c == "convert")
            return Emit("cvt", {I("in"), inW("in"), W}, W);
        if (c == "clamp")
            return Emit("clamp", {I("in"), I("low"), I("high")}, W);
        if (c == "mix")
            return Emit("mix", {I("fg"), I("bg"), I("mix")}, W);
        if (c == "smoothstep")
            return Emit("smooth", {I("in"), I("low"), I("high")}, W);
        if (c == "remap")
            return Emit("remap", {I("in"), I("inlow"), I("inhigh"), I("outlow"), I("outhigh")},
                        W);
        if (c == "invert")
            return Emit("sub", {I("amount"), I("in")}, W);
        if (c == "ifgreater" || c == "ifgreatereq" || c == "ifequal") {
            const char *op = c == "ifgreater" ? "ifgt" : c == "ifgreatereq" ? "ifge" : "ifeq";
            int a = def.Input("in1") ? I("in1") : ConstF(1).reg;
            int b = def.Input("in2") ? I("in2") : ConstF(0).reg;
            return Emit(op, {I("value1"), I("value2"), a, b}, W);
        }
        if (c == "switch") {
            std::vector<int> args{I("which")};
            for (int k = 1; k <= 10; ++k) {
                std::string n = "in" + std::to_string(k);
                if (def.Input(n))
                    args.push_back(R(in(n), n.c_str()));
            }
            Val r;
            r.reg = NewReg();
            r.width = W;
            code << "switch " << r.reg;
            for (int a : args)
                code << " " << a;
            code << ";";
            return r;
        }
        if (c == "dotproduct")
            return Emit("dot", {I("in1"), I("in2"), inW("in1")}, 1);
        if (c == "distance")
            return Emit("dist", {I("in1"), I("in2"), inW("in1")}, 1);
        if (c == "magnitude")
            return Emit("len", {I("in"), inW("in")}, 1);
        if (c == "normalize")
            return Emit("norm", {I("in"), W}, W);
        if (c == "crossproduct")
            return Emit("cross", {I("in1"), I("in2")}, 3);
        if (c == "extract")
            return Emit("ext", {I("in"), IntConst(in("index"), "index")}, 1);
        if (c == "separate2" || c == "separate3" || c == "separate4") {
            static const char *names[] = {"outx", "outy", "outz", "outw",
                                          "outr", "outg", "outb", "outa"};
            int k = -1;
            for (int i = 0; i < 8; ++i)
                if (output == names[i])
                    k = i % 4;
            if (k < 0)
                Fail(def.name + ": unknown output " + output);
            return Emit("ext", {I("in"), k}, 1);
        }
        if (c == "combine2" || c == "combine3" || c == "combine4") {
            std::vector<int> lanes;
            for (const Port &p : def.inputs) {
                Val v = in(p.name);
                const int w = Width(p.type);
                if (w == 1)
                    lanes.push_back(R(v, p.name.c_str()));
                else
                    for (int k = 0; k < w; ++k)
                        lanes.push_back(Emit("ext", {R(v, p.name.c_str()), k}, 1).reg);
            }
            if (std::optional<V4> f = Fold("comb", lanes))
                return Const(*f, W);
            Val r;
            r.reg = NewReg();
            r.width = W;
            code << "comb " << r.reg;
            for (size_t k = 0; k < lanes.size() && k < 4; ++k)
                code << " " << lanes[k];
            code << ";";
            return r;
        }
        if (c == "rotate2d")
            return Emit("rot2", {I("in"), I("amount")}, 2);
        if (c == "rotate3d")
            return Emit("rot3", {I("in"), I("amount"), I("axis")}, 3);
        if (c == "position" || c == "normal" || c == "tangent" || c == "bitangent") {
            const int space = Str(in("space")) == "world" ? 1 : 0;
            const char *op = c == "position" ? "pos" : c == "normal" ? "nrm"
                             : c == "tangent" ? "tan3" : "btan";
            return Emit(op, {space}, 3);
        }
        if (c == "texcoord")
            return Emit("uv", {}, W);
        if (c == "normalmap" && _surface) {
            // MaterialX 1.39's: (0, 0, 0) is no normal; scale: float or vector2.
            const int v = I("in");
            const int enc = Emit("sub", {Emit("mul", {v, ConstF(2).reg}, 3).reg, ConstF(1).reg}, 3).reg;
            const int none = Emit("len", {v, 3}, 1).reg;
            const int m = Emit("ifeq", {none, ConstF(0).reg, Const(V4{0, 0, 1, 0}, 3).reg, enc}, 3).reg;
            const int s = I("scale");
            const Port *p = def.Input("scale");
            const bool two = p && Width(p->type) == 2;
            return FromTangentSpace(m, two ? Emit("ext", {s, 0}, 1).reg : s,
                                    two ? Emit("ext", {s, 1}, 1).reg : s, I("tangent"),
                                    I("bitangent"), I("normal"));
        }
        if (c == "heighttonormal" && _surface) {
            if (!normal)
                Fail("heighttonormal is only supported into normals");
            const Val h = Emit("mul", {I("in"), I("scale")}, 1);
            if (h.isConst)
                return Const(V4{.5f, .5f, 1, 0}, 3);
            heights.push_back(code.str() + "out " + std::to_string(h.reg));
            return Emit("hn", {int(heights.size()) - 1}, 3);
        }
        if (c == "geompropvalue" || c == "geompropvalueuniform") {
            const std::string g = Str(in("geomprop"));
            if ((g == "st" || g == "uv" || g == "UV0") && W == 2)
                return Emit("uv", {}, 2);
            if (g.empty())
                Fail("geompropvalue without a geomprop");
            return Emit("pv", {PrimvarSlot(g, W), I("default")}, W);
        }
        if (c == "geomcolor")
            return Emit("pv", {PrimvarSlot("displayColor", W), ConstF(1.f).reg}, W);
        if (c == "noise2d" || c == "noise3d") {
            const bool three = c == "noise3d";
            Val n = Emit(three ? "perlin3" : "perlin2", {I(three ? "position" : "texcoord"), W},
                         W);
            Val a = Emit("mul", {n.reg, I("amplitude")}, W);
            return Emit("add", {a.reg, I("pivot")}, W);
        }
        if (c == "fractal2d" || c == "fractal3d") {
            const bool three = c == "fractal3d";
            Val n = Emit(three ? "fractal3" : "fractal2",
                         {I(three ? "position" : "texcoord"), I("octaves"), I("lacunarity"),
                          I("diminish"), W},
                         W);
            return Emit("mul", {n.reg, I("amplitude")}, W);
        }
        if (c == "cellnoise2d" || c == "cellnoise3d")
            return Emit(c == "cellnoise3d" ? "cell3" : "cell2",
                        {I(c == "cellnoise3d" ? "position" : "texcoord"), W}, W);
        if (c == "worleynoise2d" || c == "worleynoise3d") {
            const bool three = c == "worleynoise3d";
            const int style = def.Input("style") ? I("style") : ConstF(0).reg;
            return Emit(three ? "worley3" : "worley2",
                        {I(three ? "position" : "texcoord"), I("jitter"), style, W}, W);
        }
        if (c == "ramplr" || c == "ramptb" || c == "splitlr" || c == "splittb") {
            const int axis = (c == "ramplr" || c == "splitlr") ? 0 : 1;
            Val t = Emit("ext", {I("texcoord"), axis}, 1);
            Val m;
            if (c[0] == 'r')
                m = Emit("clamp", {t.reg, ConstF(0).reg, ConstF(1).reg}, 1);
            else  // step at center
                m = Emit("ifge", {t.reg, I("center"), ConstF(1).reg, ConstF(0).reg}, 1);
            const bool lr = axis == 0;
            return Emit("mix", {I(lr ? "valuer" : "valueb"), I(lr ? "valuel" : "valuet"), m.reg},
                        W);
        }
        if (c == "luminance")
            return Emit("dot", {I("in"), I("lumacoeffs"), 3}, W);
        if (c == "image")
            return Image(def, in, W, hd);
        Fail("unsupported node " + def.name);
    }

    Val Image(const NodeDef &def, const Resolver &in, int W, const HdMaterialNode2 *hd)
    {
        if (_surface) {
            // Color space names as in _Builder::Texture (material.cpp). Inside a
            // nodegraph (tiledimage) it's on the node the graph stands for.
            const HdMaterialNode2 *n = hd ? hd : _graphNode;
            std::string cs;
            if (n) {
                auto p = n->parameters.find(TfToken("colorSpace:file"));
                if (p != n->parameters.end())
                    cs = TfStringToLower(Str(FromVtValue(p->second, "string")));
            }
            auto has = [&](const char *t) { return cs.find(t) != std::string::npos; };
            const bool color = !def.outputs.empty() &&
                               TfStringStartsWith(def.outputs.front().type, "color");
            const std::string space =
                !color || has("raw") || has("data") || has("non-color") ? ""
                : has("acescg") || has("ap1")                           ? "acescg"
                : has("2020")                                           ? "rec2020"
                : has("srgb") || has("709")                             ? "srgb"
                                                                        : "file";
            auto mode = [&](const char *name) {
                const std::string m = Str(in(name));
                return m == "clamp" ? 1 : m == "constant" ? 2 : m == "mirror" ? 3 : 0;
            };
            return ImageLookup(Str(in("file")),
                               color && has("srgb") && cs.find("lin") != 0 ? "sRGB" : "linear", space,
                               I_("texcoord", in), I_("default", in), W, mode("uaddressmode"),
                               mode("vaddressmode"));
        }
        std::string file = Str(in("file"));
        if (TfStringStartsWith(file, "op:"))
            file = _delegate ? _delegate->GetHoudiniImage(file) : std::string();
        if (file.empty() || file.find('<') != std::string::npos)
            Fail("image file missing or a UDIM/token path");
        if (!std::filesystem::exists(file)) {  // GPUPLAN L11.3: pbrt would stop the render
            PUNKRAY_WARN("hdPunkRay: texture file not found: %s; using the input's value",
                         file.c_str());
            Fail("image file not found: " + file);
        }
        // Data, unless the file is labeled sRGB.
        std::string encoding = "linear";
        if (hd) {
            auto p = hd->parameters.find(TfToken("colorSpace:file"));
            if (p != hd->parameters.end()) {
                std::string cs = p->second.IsHolding<TfToken>()
                                     ? p->second.UncheckedGet<TfToken>().GetString()
                                     : p->second.IsHolding<std::string>()
                                           ? p->second.UncheckedGet<std::string>()
                                           : std::string();
                cs = TfStringToLower(cs);
                if (cs.find("srgb") != std::string::npos && cs.find("lin") != 0)
                    encoding = "sRGB";
            }
        }
        auto mode = [&](const char *name) {
            const std::string m = Str(in(name));
            return m == "clamp" ? 1 : m == "constant" ? 2 : m == "mirror" ? 3 : 0;
        };
        int index = -1;
        for (size_t i = 0; i + 1 < images.size(); i += 2)
            if (images[i] == file && images[i + 1] == encoding)
                index = int(i / 2);
        if (index < 0) {
            index = int(images.size() / 2);
            images.push_back(file);
            images.push_back(encoding);
        }
        return Emit("img", {index, I_("texcoord", in), I_("default", in), W,
                            mode("uaddressmode"), mode("vaddressmode")},
                    W);
    }
    int I_(const char *name, const Resolver &in) { return R(in(name), name); }

  private:
    const HdMaterialNetwork2 &_net;
    HdPunkRayRenderDelegate *_delegate;
    std::map<std::pair<const void *, std::string>, Val> _memo;
    std::map<V4, int> _consts;
    std::map<int, V4> _constRegs;  // the values of constant registers
    bool _surface = false, _foldOnly = false;
    const HdMaterialNode2 *_graphNode = nullptr;  // the Hydra node being compiled
    std::set<int> _alphaRegs;                     // images with four channels
};

}  // namespace

bool HdPunkRay_CompileSurfaceInput(const HdMaterialNetwork2 &net, const HdMaterialNode2 &node,
                                   const char *input, bool square, bool foldOnly,
                                   HdPunkRayRenderDelegate *delegate, HdPunkRaySurfaceGraph *graph,
                                   std::string *error)
{
    Compiler comp(net, delegate, true, foldOnly);
    try {
        auto c = node.inputConnections.find(TfToken(input));
        if (c == node.inputConnections.end() || c->second.empty())
            Fail("not connected");
        auto up = net.nodes.find(c->second.front().upstreamNode);
        if (up == net.nodes.end())
            Fail("missing upstream node");
        Val v = comp.HydraOutput(up->second, c->second.front().upstreamOutputName.GetString());
        int reg = comp.R(v, input);
        if (square) {  // roughness r -> GGX alpha r^2
            v = comp.Emit("clamp", {reg, comp.ConstF(0).reg, comp.ConstF(1).reg}, v.width);
            v = comp.Emit("mul", {v.reg, v.reg}, v.width);
            reg = v.reg;
        }
        comp.code << "out " << reg;
        graph->isConst = v.isConst;
        graph->value = v.constVal;
        graph->width = v.width;
    } catch (const CompileError &e) {
        if (error)
            *error = e.what;
        return false;
    }
    graph->program = comp.code.str();
    graph->images = comp.surfaceImages;
    graph->primvars = comp.primvars;
    return true;
}

bool HdPunkRay_CompileNormal(const HdMaterialNetwork2 &net, const HdMaterialNode2 &node,
                             const char *input, HdPunkRayRenderDelegate *delegate,
                             HdPunkRaySurfaceGraph *graph, std::string *error)
{
    Compiler comp(net, delegate, true, false);
    comp.normal = true;
    try {
        auto c = node.inputConnections.find(TfToken(input));
        if (c == node.inputConnections.end() || c->second.empty())
            Fail("not connected");
        auto up = net.nodes.find(c->second.front().upstreamNode);
        if (up == net.nodes.end())
            Fail("missing upstream node");
        Val v = comp.HydraOutput(up->second, c->second.front().upstreamOutputName.GetString());
        int reg = comp.R(v, input);
        if (node.nodeTypeId == TfToken("UsdPreviewSurface")) {  // in tangent space
            const int one = comp.ConstF(1).reg;
            reg = comp.FromTangentSpace(reg, one, one, comp.WorldFrame("tan3"),
                                        comp.WorldFrame("btan"), comp.WorldFrame("nrm")).reg;
        }
        comp.code << "out " << reg;
    } catch (const CompileError &e) {
        if (error)
            *error = e.what;
        return false;
    }
    graph->program = comp.code.str();
    graph->heights = comp.heights;
    graph->images = comp.surfaceImages;
    graph->primvars = comp.primvars;
    return true;
}

bool HdPunkRay_CompileDisplacementGraph(const HdMaterialNetwork2 &net, const HdMaterialNode2 &disp,
                                     HdPunkRayRenderDelegate *delegate, std::string *program,
                                     std::vector<std::string> *images,
                                     std::vector<std::pair<std::string, int>> *primvars,
                                     std::string *error)
{
    Compiler comp(net, delegate);
    try {
        // pbrlib's displacement node: displacement (float or vector3), scale.
        const std::string type = disp.nodeTypeId.GetString();
        const bool vector = TfStringStartsWith(type, "ND_displacement_vector3");
        if (!vector && !TfStringStartsWith(type, "ND_displacement_float"))
            Fail("unsupported displacement node " + type);
        // The displacement node's own inputs, through the Hydra resolver.
        Compiler::Resolver in = [&](const std::string &name) -> Val {
            auto c = disp.inputConnections.find(TfToken(name));
            if (c != disp.inputConnections.end() && !c->second.empty()) {
                auto up = net.nodes.find(c->second.front().upstreamNode);
                if (up == net.nodes.end())
                    Fail("missing upstream node");
                return comp.HydraOutput(up->second,
                                        c->second.front().upstreamOutputName.GetString());
            }
            auto p = disp.parameters.find(TfToken(name));
            if (p != disp.parameters.end())
                return comp.FromVtValue(p->second, name == "scale" ? "float" : "vector3");
            return name == "scale" ? comp.ConstF(1.f) : comp.ConstF(0.f);
        };
        Val v = in("displacement");
        Val s = in("scale");
        const int w = vector ? 3 : 1;
        Val r = comp.Emit("mul", {comp.R(v, "displacement"), comp.R(s, "scale")}, w);
        comp.code << "out " << r.reg;
    } catch (const CompileError &e) {
        if (error)
            *error = e.what;
        return false;
    }
    *program = comp.code.str();
    *images = comp.images;
    *primvars = comp.primvars;
    return true;
}

PXR_NAMESPACE_CLOSE_SCOPE
