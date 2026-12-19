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
#include "pxr/base/gf/matrix3d.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/vt/array.h"
#include "pxr/base/vt/types.h"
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

    // The direction a point is seen along (world), towards it.
    Val View()
    {
        if (_foldOnly)
            Fail("the view direction");
        Val r;
        r.reg = NewReg();
        r.width = 3;
        code << "view " << r.reg << ";";
        return r;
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
            if (o == "nrm" && object) {
                // The mesh's own normals, as a primvar; the world's where it has none.
                const int world = Emit("nrm", {1}, 3).reg;
                const int n = Emit("pv", {PrimvarSlot(HdPunkRay_ObjectNPrimvar, 3), world}, 3).reg;
                return Emit("norm", {n, 3}, 3);
            }
            if ((o == "tan3" || o == "btan") && normal && object)
                Fail("object-space tangents aren't supported on surface inputs");
            if ((o == "tan3" || o == "btan") && !normal && _emission)
                Fail("tangents aren't supported on emission inputs");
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
        if (TfStringStartsWith(nodedef, "kma_"))
            return _memo[key] = KarmaNode(node, nodedef, output);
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

    // Karma's own nodes (GPUPLAN L17 step 5), each measured against Karma
    // (tests/surface_graphs/value_cases.py).
    Val KarmaNode(const HdMaterialNode2 &node, const std::string &type, const std::string &output)
    {
        auto connected = [&](const char *name) {
            auto c = node.inputConnections.find(TfToken(name));
            return c != node.inputConnections.end() && !c->second.empty();
        };
        auto param = [&](const std::string &name) -> const VtValue * {
            auto p = node.parameters.find(TfToken(name));
            return p == node.parameters.end() ? nullptr : &p->second;
        };
        auto input = [&](const char *name, const Val &def) -> Val {
            if (connected(name)) {
                const HdMaterialConnection2 &c = node.inputConnections.find(TfToken(name))->second.front();
                auto up = _net.nodes.find(c.upstreamNode);
                if (up == _net.nodes.end())
                    Fail("missing upstream node");
                return HydraOutput(up->second, c.upstreamOutputName.GetString());
            }
            const VtValue *p = param(name);
            return p ? FromVtValue(*p, "float") : def;
        };
        if (TfStringStartsWith(type, "kma_ramp") && (TfStringEndsWith(type, "_color") || TfStringEndsWith(type, "_float"))) {
            const bool color = TfStringEndsWith(type, "_color");
            const std::string pre = TfStringStartsWith(type, "kma_rampconst_") ? (color ? "v" : "f") : "";
            std::vector<float> keys;
            std::vector<V4> values;
            std::vector<std::string> basis;
            if (const VtValue *v = param(pre + "keys")) {
                if (v->IsHolding<VtFloatArray>())
                    for (float f : v->UncheckedGet<VtFloatArray>())
                        keys.push_back(f);
                else if (v->IsHolding<VtDoubleArray>())
                    for (double f : v->UncheckedGet<VtDoubleArray>())
                        keys.push_back(float(f));
            }
            if (const VtValue *v = param(pre + "values")) {
                if (v->IsHolding<VtVec3fArray>())
                    for (const GfVec3f &c : v->UncheckedGet<VtVec3fArray>())
                        values.push_back(V4{c[0], c[1], c[2], 0});
                else if (v->IsHolding<VtFloatArray>())
                    for (float f : v->UncheckedGet<VtFloatArray>())
                        values.push_back(V4{f, f, f, f});
                else if (v->IsHolding<VtDoubleArray>())
                    for (double f : v->UncheckedGet<VtDoubleArray>())
                        values.push_back(V4{float(f), float(f), float(f), float(f)});
            }
            if (const VtValue *v = param(pre + "basis")) {
                if (v->IsHolding<VtStringArray>())
                    for (const std::string &b : v->UncheckedGet<VtStringArray>())
                        basis.push_back(b);
                else if (v->IsHolding<VtTokenArray>())
                    for (const TfToken &b : v->UncheckedGet<VtTokenArray>())
                        basis.push_back(b.GetString());
            }
            if (keys.empty() && values.empty()) {  // the node's default: 0 to 1
                keys = {0, 1};
                values = {V4{0, 0, 0, 0}, V4{1, 1, 1, 1}};
            }
            if (keys.size() != values.size() || keys.empty())
                Fail(type + ": keys and values don't match");
            if (keys.size() > 64)
                Fail(type + ": more than 64 keys");
            std::vector<int> args{R(input("t", ConstF(0)), "t")};
            for (size_t i = 0; i < keys.size(); ++i) {
                if (i && keys[i] < keys[i - 1])
                    Fail(type + ": the keys aren't in order");
                const std::string b = i < basis.size() ? basis[i] : std::string("linear");
                const int code = b == "constant" ? 0 : b == "linear" ? 1 : b == "catmull-rom" ? 2
                                 : b == "monotonecubic" ? 3 : -1;
                if (code < 0 && i + 1 < keys.size())
                    Fail(type + ": the " + b + " interpolation isn't supported");
                args.push_back(Const(values[i], color ? 3 : 1).reg);
                args.push_back(Const(V4{keys[i], float(std::max(code, 0)), 0, 0}, 2).reg);
            }
            if (_foldOnly)
                Fail("a ramp");
            Val r;
            r.reg = NewReg();
            r.width = color ? 3 : 1;
            code << "ramp " << r.reg;
            for (int a : args)
                code << " " << a;
            code << ";";
            return r;  // (colors: scene-linear values as they are, as Karma)
        }
        if (type == "kma_tangentrotate") {
            // amount: turns; the tangent and the normal where nothing is given.
            auto vec = [&](const char *name, const char *op) {
                Val v = input(name, Val());
                if (!v.ok() || (v.isConst && v.constVal[0] == 0 && v.constVal[1] == 0 && v.constVal[2] == 0))
                    return Emit(op, {1}, 3).reg;
                return R(v, name);
            };
            const int deg = Emit("mul", {R(input("amount", ConstF(0)), "amount"), ConstF(360).reg}, 1).reg;
            return Emit("rot3", {vec("tangent", "tan3"), deg, vec("axis", "nrm")}, 3);
        }
        if (TfStringStartsWith(type, "kma_voronoinoise")) {
            // The distances to the nearest points, as MaterialX's Worley noise: in 3D Karma's own cells (measured);
            // in 2D Karma has other cells of the same statistics (its hash is built in).
            if (output != "distance")
                Fail(type + ": only the distance output is supported");
            Val metric = input("metric", ConstF(0));
            if (!metric.isConst || metric.constVal[0] != 0)
                Fail(type + ": only the Euclidean metric is supported");
            const bool three = type.find("3d") != std::string::npos;
            const int w = three ? 3 : 2;
            const int W = TfStringEndsWith(type, "vector3") ? 3 : TfStringEndsWith(type, "vector2") ? 2 : 1;
            const char *pin = three ? "position" : "texcoord";
            Val pos = input(pin, Val());
            const int p0 = pos.ok() ? R(pos, pin) : three ? Emit("pos", {0}, 3).reg : Emit("uv", {}, 2).reg;
            const int p = Emit("add", {Emit("mul", {p0, R(input("freq", Const(V4{1, 1, 1, 0}, w)), "freq")}, w).reg,
                                       R(input("offset", Const(V4{0, 0, 0, 0}, w)), "offset")}, w).reg;
            return Emit(three ? "worley3" : "worley2", {p, R(input("jitter", ConstF(1)), "jitter"), ConstF(0).reg, W}, W);
        }
        if (type == "kma_color_hextiling") {
            if (output != "out")
                Fail(type + ": only the out output is supported");
            const VtValue *fv = param("file");
            const std::string file = fv ? Str(FromVtValue(*fv, "filename")) : std::string();
            if (file.empty())
                return Const(V4{0, 0, 0, 0}, 4);
            auto f1 = [&](const char *name, float d) { return R(input(name, ConstF(d)), name); };
            auto comb = [&](std::vector<int> l) {
                if (std::optional<V4> f = Fold("comb", l))
                    return Const(*f, int(l.size())).reg;
                const int r = NewReg();
                code << "comb " << r;
                for (int x : l)
                    code << " " << x;
                code << ";";
                return r;
            };
            Val tc = input("texcoord", Val());
            const int st = tc.ok() ? R(tc, "texcoord") : Emit("uv", {}, 2).reg;
            const int coord = Emit("div", {st, Emit("cvt", {f1("size", 1), 1, 2}, 2).reg}, 2).reg;
            // Measured on Karma: a tile's lookup is turned by -rot, +-180 rand_rot degrees at random, and scaled by
            // (1 + rand_scale h) / scale. Karma's tile offsets and its seed are built in: ours are MaterialX's, so
            // the tiles differ and the look is the same.
            Val wexp = input("weightexp", ConstF(7));
            if (!wexp.isConst || wexp.constVal[0] != 7)
                Fail(type + ": only a weightexp of 7 is supported");
            const int rot = Emit("sub", {ConstF(0).reg, f1("rot", 0)}, 1).reg;
            const int spread = Emit("mul", {f1("rand_rot", .5f), ConstF(180).reg}, 1).reg;
            const int rrange = comb({Emit("sub", {rot, spread}, 1).reg, Emit("add", {rot, spread}, 1).reg});
            const int sc = f1("scale", 1);
            const int srange = comb({sc, Emit("div", {sc, Emit("add", {ConstF(1).reg, f1("rand_scale", 0)}, 1).reg}, 1).reg});
            int tile[3], col[3];
            for (int k = 0; k < 3; ++k) {
                tile[k] = Emit("hex", {coord, ConstF(1).reg, rrange, ConstF(1).reg, srange, ConstF(1).reg,
                                       Const(V4{0, 1, 0, 0}, 2).reg, k}, 4).reg;
                col[k] = ImageLookup(file, "linear", "file", tile[k], Const(V4{0, 0, 0, 0}, 3).reg, 3, 0, 0).reg;
            }
            auto comb3 = [&](int a, int b, int c3) { return comb({a, b, c3}); };
            const int tw = comb3(Emit("ext", {tile[0], 2}, 1).reg, Emit("ext", {tile[1], 2}, 1).reg,
                                 Emit("ext", {tile[2], 2}, 1).reg);
            const int luma = Const(V4{.299f, .587f, .114f, 0}, 3).reg, one = ConstF(1).reg;
            const int cf = f1("contrast_falloff", .6f);
            auto lw = [&](int k) { return Emit("mix", {Emit("dot", {col[k], luma, 3}, 1).reg, one, cf}, 1).reg; };
            const int w = Emit("hexblend", {comb3(lw(0), lw(1), lw(2)), tw, f1("contrast", .5f)}, 3).reg;
            int sum = -1;
            for (int k = 0; k < 3; ++k) {
                const int t = Emit("mul", {col[k], Emit("cvt", {Emit("ext", {w, k}, 1).reg, 1, 3}, 3).reg}, 3).reg;
                sum = sum < 0 ? t : Emit("add", {sum, t}, 3).reg;
            }
            return Emit("cvt", {sum, 3, 4}, 4);
        }
        if (type == "kma_ocio_transform") {
            // Between linear Rec.709 and the scene's linear space (the working space), and a space to itself.
            auto text = [&](const char *name) {
                const VtValue *v = param(name);
                return v ? TfStringToLower(Str(FromVtValue(*v, "string"))) : std::string();
            };
            auto kind = [&](const std::string &n) {
                if (n.empty() || n == "scene_linear" || n == "acescg" || n == "aces - acescg" || n == "lin_ap1")
                    return 0;
                if (n == "linear rec.709 (srgb)" || n == "lin_rec709" || n == "lin_srgb" || n == "linear")
                    return 1;
                return -1;
            };
            const std::string mode = text("mode");
            const int from = kind(text("fromspace")), to = kind(text("tospace"));
            if ((!mode.empty() && mode != "space") || from < 0 || to < 0)
                Fail(type + ": only between linear Rec.709 and scene-linear");
            const int in = R(input("from", Const(V4{0, 0, 0, 0}, 3)), "from");
            HdPunkRayWorkingSpace ws = _delegate ? _delegate->GetWorkingSpace() : HdPunkRayWorkingSpace();
            if (from == to || !ws.aces)
                return Emit("cvt", {in, 3, 3}, 3);
            GfMatrix3d m;  // columns: where Rec.709's primaries land
            for (int k = 0; k < 3; ++k) {
                GfVec3f e(0); e[k] = 1;
                const GfVec3f col = ws.FromRec709(e);
                for (int r = 0; r < 3; ++r)
                    m[r][k] = col[r];
            }
            if (to == 1)
                m = m.GetInverse();
            int out = -1;
            for (int k = 0; k < 3; ++k) {
                const int term = Emit("mul", {Emit("cvt", {Emit("ext", {in, k}, 1).reg, 1, 3}, 3).reg,
                                              Const(V4{float(m[0][k]), float(m[1][k]), float(m[2][k]), 0}, 3).reg}, 3).reg;
                out = out < 0 ? term : Emit("add", {out, term}, 3).reg;
            }
            return Emit("cvt", {out, 3, 3}, 3);
        }
        if (type == "kma_melanin") {
            // Karma's own graph (karmaNodeGraphs.json): exp(-sigma melanin) in Rec.709, brought to the working space.
            auto in1 = [&](const char *name, float d) { return R(input(name, ConstF(d)), name); };
            auto C3 = [&](float x, float y, float z) { return Const(V4{x, y, z, 0}, 3).reg; };
            auto to3 = [&](int r) { return Emit("cvt", {r, 1, 3}, 3).reg; };
            auto op = [&](const char *o, int a, int b) { return Emit(o, {a, b}, 3).reg; };
            const int eu = C3(.419f, .697f, 1.37f), pheo = C3(.187f, .4f, 1.05f);
            const int k15 = C3(15, 15, 15), scale = to3(in1("scale", 1));
            // mode 0: melanin and redness; else: the pheomelanin share. ("mix": foreground, background, amount.)
            const int a = op("mul", Emit("mix", {op("mul", pheo, C3(30, 30, 30)), op("mul", eu, k15), to3(in1("redness", 0))}, 3).reg, scale);
            const int b = op("mul", op("mul", Emit("mix", {pheo, eu, to3(in1("pheomelanin", 0))}, 3).reg, scale), k15);
            const int sigma = Emit("ifeq", {in1("mode", 0), ConstF(0).reg, a, b}, 3).reg;
            const int lin = Emit("exp", {op("mul", op("mul", sigma, to3(in1("melanin", 0))), C3(-1, -1, -1))}, 3).reg;
            HdPunkRayWorkingSpace ws = _delegate ? _delegate->GetWorkingSpace() : HdPunkRayWorkingSpace();
            int color = -1;
            for (int k = 0; k < 3; ++k) {  // (a matrix as three scaled columns)
                GfVec3f e(0); e[k] = 1;
                const GfVec3f col = ws.FromRec709(e);
                const int term = op("mul", to3(Emit("ext", {lin, k}, 1).reg), C3(col[0], col[1], col[2]));
                color = color < 0 ? term : op("add", color, term);
            }
            if (output == "absorp") {
                const int c = Emit("clamp", {color, C3(1e-4f, 1e-4f, 1e-4f), C3(1, 1, 1)}, 3).reg;
                return Emit("mul", {Emit("ln", {c}, 3).reg, C3(-1, -1, -1)}, 3);
            }
            return Emit("cvt", {color, 3, 3}, 3);
        }
        Fail("unsupported node " + type);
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
        if (file.empty())  // MaterialX: no file, the default value (a constant: it folds)
            return Emit("cvt", {def, W, W}, W);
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
        if (file.empty())  // MaterialX: no file, the default value
            return Emit("cvt", {def, W, W}, W);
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
        else if (v.IsHolding<GfMatrix3d>() || v.IsHolding<GfMatrix4d>()) {
            const bool three = v.IsHolding<GfMatrix3d>();
            const int n = three ? 3 : 4;
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j)
                    s.str += (s.str.empty() ? "" : ",") +
                             TfStringPrintf("%.9g", three ? v.UncheckedGet<GfMatrix3d>()[i][j]
                                                          : v.UncheckedGet<GfMatrix4d>()[i][j]);
        } else if (v.IsHolding<SdfAssetPath>()) {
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
        if (g == "Vworld")
            return View();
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
        if ((c == "constant" || c == "dot") && !IsNumeric(outType))
            return in(c == "constant" ? "value" : "in");  // (a matrix: its text, for transformmatrix)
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
        if (c == "dot" && def.Input("note")) {
            // Karma: a dot with this note is a ray's value (kma_camerafalloff).
            const std::string note = Str(in("note"));
            if (note == "ray:direction")
                return View();
            if (note == "ray:hitN")
                return Emit("nrm", {1}, 3);
            if (TfStringStartsWith(note, "ray:"))
                Fail("unsupported ray value " + note);
        }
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
            int k = output == "out" ? 0 : -1;  // (no output named: the first)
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
            if (g.empty()) {  // (no name: the default, as Karma)
                if (!_surface)
                    Fail("geompropvalue without a geomprop");
                return in("default");
            }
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
        if (Val v = Step5(def, in, output, W, hd); v.ok())
            return v;
        Fail("unsupported node " + def.name);
    }

    // GPUPLAN L17 step 5: nodes made from the operations there are (MaterialX's
    // GLSL is the reference for the formulas). A Val that isn't ok(): not one.
    Val Step5(const NodeDef &def, const Resolver &in, const std::string &output, int W,
              const HdMaterialNode2 *hd)
    {
        const std::string &c = def.category;
        auto I = [&](const char *name) { return R(in(name), name); };
        auto op1 = [&](const char *op, int a, int w) { return Emit(op, {a}, w).reg; };
        auto op2 = [&](const char *op, int a, int b, int w) { return Emit(op, {a, b}, w).reg; };
        const int one = ConstF(1).reg, zero = ConstF(0).reg, eps = ConstF(1e-8f).reg;
        // 1 where |x| >= eps, else 0, per lane.
        auto nonzero = [&](int x, int w) {
            return op2("min", op1("floor", op2("div", op1("abs", x, w), eps, w), w), one, w);
        };
        // rgb's first three lanes with `alpha` as the fourth.
        auto withAlpha = [&](int rgb, int alpha) {
            std::vector<int> l{Emit("ext", {rgb, 0}, 1).reg, Emit("ext", {rgb, 1}, 1).reg,
                               Emit("ext", {rgb, 2}, 1).reg, alpha};
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, 4).reg;
            const int r = NewReg();
            code << "comb " << r << " " << l[0] << " " << l[1] << " " << l[2] << " " << l[3] << ";";
            return r;
        };
        auto alphaOf = [&](int v) { return Emit("ext", {v, 3}, 1).reg; };

        // Blends: mix(bg, blend(fg, bg), mix).
        if (c == "plus" || c == "minus" || c == "difference" || c == "screen" || c == "burn" ||
            c == "dodge") {
            const int f = I("fg"), b = I("bg"), m = I("mix");
            int r;
            if (c == "plus")
                r = op2("add", b, f, W);
            else if (c == "minus")
                r = op2("sub", b, f, W);
            else if (c == "difference")
                r = op1("abs", op2("sub", b, f, W), W);
            else if (c == "screen")
                r = op2("sub", one, op2("mul", op2("sub", one, f, W), op2("sub", one, b, W), W), W);
            else {
                // burn: 1 - (1 - B) / F, 0 where F = 0; dodge: B / (1 - F), 0 where F = 1.
                const int d = c == "burn" ? f : op2("sub", one, f, W);
                const int ok = nonzero(d, W);
                const int safe = op2("add", d, op2("sub", one, ok, W), W);
                const int q = c == "burn" ? op2("sub", one, op2("div", op2("sub", one, b, W), safe, W), W)
                                          : op2("div", b, safe, W);
                return Emit("mul", {ok, Emit("mix", {q, b, m}, W).reg}, W);
            }
            return Emit("mix", {r, b, m}, W);
        }
        // Compositing (color4, premultiplied).
        if (c == "in" || c == "out" || c == "mask" || c == "over" || c == "matte" ||
            c == "disjointover") {
            const int f = I("fg"), b = I("bg"), m = I("mix");
            const int fa = alphaOf(f), ba = alphaOf(b);
            int r;
            if (c == "in")
                r = op2("mul", f, ba, 4);
            else if (c == "out")
                r = op2("mul", f, op2("sub", one, ba, 1), 4);
            else if (c == "mask")
                r = op2("mul", b, fa, 4);
            else if (c == "over")
                r = op2("add", f, op2("mul", b, op2("sub", one, fa, 1), 4), 4);
            else if (c == "matte") {
                const int rgb = Emit("mix", {f, b, fa}, 4).reg;  // F a + B (1 - a)
                r = withAlpha(rgb, op2("add", fa, op2("mul", ba, op2("sub", one, fa, 1), 1), 1));
            } else {
                const int sum = op2("add", fa, ba, 1);
                const int ok = nonzero(ba, 1);
                const int x = op2("mul", ok, op2("div", op2("sub", one, fa, 1),
                                                op2("add", ba, op2("sub", one, ok, 1), 1), 1), 1);
                const int over = op2("add", op2("mul", f, ok, 4), op2("mul", b, x, 4), 4);
                const int rgb = Emit("ifgt", {sum, one, over, op2("add", f, b, 4)}, 4).reg;
                r = withAlpha(rgb, op2("min", sum, one, 1));
            }
            return Emit("mix", {r, b, m}, 4);
        }
        if (c == "inside")
            return Emit("mul", {I("in"), I("mask")}, W);
        if (c == "outside")
            return Emit("mul", {I("in"), op2("sub", one, I("mask"), 1)}, W);
        if (c == "premult") {
            const int v = I("in"), a = alphaOf(v);
            Val r;
            r.reg = withAlpha(op2("mul", v, a, 4), a);
            r.width = 4;
            return r;
        }
        if (c == "unpremult") {
            const int v = I("in"), a = alphaOf(v);
            const int d = Emit("ifeq", {a, zero, one, a}, 1).reg;  // (alpha 0: as it is)
            Val r;
            r.reg = withAlpha(op2("div", v, d, 4), a);
            r.width = 4;
            return r;
        }
        // Booleans are 0 or 1.
        if (c == "and")
            return Emit("min", {I("in1"), I("in2")}, 1);
        if (c == "or")
            return Emit("max", {I("in1"), I("in2")}, 1);
        if (c == "not")
            return Emit("sub", {one, I("in")}, 1);
        if (c == "swizzle") {  // (MaterialX 1.38)
            const int v = I("in");
            const std::string ch = Str(in("channels"));
            std::vector<int> l;
            for (char k : ch) {
                const size_t at = std::string("rgbaxyzw").find(k);
                if (k == '0' || k == '1')
                    l.push_back(k == '1' ? one : zero);
                else if (at == std::string::npos)
                    Fail("swizzle: unknown channel in \"" + ch + "\"");
                else
                    l.push_back(Emit("ext", {v, int(at % 4)}, 1).reg);
            }
            if (int(l.size()) != W)
                Fail("swizzle: \"" + ch + "\" doesn't have " + std::to_string(W) + " channels");
            if (W == 1)
                return Emit("cvt", {l[0], 1, 1}, 1);
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, W);
            Val r;
            r.reg = NewReg();
            r.width = W;
            code << "comb " << r.reg;
            for (int k : l)
                code << " " << k;
            code << ";";
            return r;
        }
        if (c == "transformmatrix") {
            // A constant matrix (MaterialX lists rows; vectors multiply from the left).
            const Val mv = in("mat");
            std::vector<float> m;
            for (const std::string &t : TfStringSplit(Str(mv), ","))
                m.push_back(float(std::atof(t.c_str())));
            const int n = m.size() == 16 ? 4 : m.size() == 9 ? 3 : 0;
            if (!n)
                Fail("transformmatrix: only a constant matrix is supported");
            const int v = I("in");
            const Port *ip = def.Input("in");
            const int w = ip ? Width(ip->type) : W;  // (w = n - 1: a point, w = 1)
            std::vector<int> l;
            for (int j = 0; j < W; ++j) {
                V4 col{0, 0, 0, 0};
                for (int i = 0; i < w; ++i)
                    col[i] = m[i * n + j];
                int d = Emit("dot", {v, Const(col, w).reg, w}, 1).reg;
                if (w < n)
                    d = op2("add", d, ConstF(m[w * n + j]).reg, 1);
                l.push_back(d);
            }
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, W);
            Val r;
            r.reg = NewReg();
            r.width = W;
            code << "comb " << r.reg;
            for (int k : l)
                code << " " << k;
            code << ";";
            return r;
        }
        // pbrlib's helpers.
        if (c == "roughness_anisotropy") {
            const int r = I("roughness"), an = I("anisotropy");
            const int r2 = Emit("clamp", {op2("mul", r, r, 1), eps, one}, 1).reg;
            const int aspect = op1("sqrt", op2("sub", one, Emit("clamp", {an, zero, ConstF(.98f).reg}, 1).reg, 1), 1);
            const int x = op2("min", op2("div", r2, aspect, 1), one, 1), y = op2("mul", r2, aspect, 1);
            const int ax = Emit("ifgt", {an, zero, x, r2}, 1).reg, ay = Emit("ifgt", {an, zero, y, r2}, 1).reg;
            std::vector<int> l{ax, ay};
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, 2);
            Val v;
            v.reg = NewReg();
            v.width = 2;
            code << "comb " << v.reg << " " << ax << " " << ay << ";";
            return v;
        }
        if (c == "roughness_dual") {
            const int r = I("roughness");
            const int x = Emit("ext", {r, 0}, 1).reg, y0 = Emit("ext", {r, 1}, 1).reg;
            const int y = Emit("ifgt", {zero, y0, x, y0}, 1).reg;  // (y < 0: x)
            auto sq = [&](int a) { return Emit("clamp", {op2("mul", a, a, 1), eps, one}, 1).reg; };
            std::vector<int> l{sq(x), sq(y)};
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, 2);
            Val v;
            v.reg = NewReg();
            v.width = 2;
            code << "comb " << v.reg << " " << l[0] << " " << l[1] << ";";
            return v;
        }
        if (c == "artistic_ior") {  // Gulbrandsen's reflectivity / edge colour
            const int r = Emit("clamp", {I("reflectivity"), zero, ConstF(.99f).reg}, 3).reg;
            const int rs = op1("sqrt", r, 3);
            const int nmin = op2("div", op2("sub", one, r, 3), op2("add", one, r, 3), 3);
            const int nmax = op2("div", op2("add", one, rs, 3), op2("sub", one, rs, 3), 3);
            const int ior = Emit("mix", {nmin, nmax, I("edge_color")}, 3).reg;
            if (output == "ior")
                return Emit("cvt", {ior, 3, 3}, 3);
            const int np1 = op2("add", ior, one, 3), nm1 = op2("sub", ior, one, 3);
            const int k2 = op2("div", op2("sub", op2("mul", op2("mul", np1, np1, 3), r, 3),
                                          op2("mul", nm1, nm1, 3), 3), op2("sub", one, r, 3), 3);
            return Emit("sqrt", {op2("max", k2, zero, 3)}, 3);
        }
        // (blackbody: left out on purpose. It is to be physically right, tested against real data, when the
        // shaders are reworked; Karma's own is MaterialX's colour times T^4, measured 2026-12-19.)
        if (c == "frame" || c == "time") {
            // The frame as of this material's sync (husk: the frame rendered).
            float frame = 1;
            if (_delegate) {
                const VtValue v = _delegate->GetRenderSetting(TfToken("houdini:frame"));
                if (v.IsHolding<float>())
                    frame = v.UncheckedGet<float>();
                else if (v.IsHolding<double>())
                    frame = float(v.UncheckedGet<double>());
                else if (v.IsHolding<int>())
                    frame = float(v.UncheckedGet<int>());
            }
            if (c == "frame")
                return ConstF(frame);
            return Emit("div", {ConstF(frame - 1).reg, I("fps")}, 1);  // (Houdini's $T; as Karma)
        }
        if (c == "determinant") {
            std::vector<double> m;
            for (const std::string &t : TfStringSplit(Str(in("in")), ","))
                m.push_back(std::atof(t.c_str()));
            if (m.size() == 9)
                return ConstF(float(GfMatrix3d(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8])
                                        .GetDeterminant()));
            if (m.size() == 16)
                return ConstF(float(GfMatrix4d(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                                               m[9], m[10], m[11], m[12], m[13], m[14], m[15])
                                        .GetDeterminant()));
            Fail("determinant: only a constant matrix is supported");
        }
        if (c == "rgbtohsv" || c == "hsvtorgb")
            return Emit(c == "rgbtohsv" ? "hsv" : "rgb", {I("in")}, W);
        if (c == "viewdirection") {
            if (Str(in("space")) != "world" && !Str(in("space")).empty())
                Fail("viewdirection: only world space is supported");
            return View();
        }
        if ((c == "hextiledimage" || c == "hextilednormalmap") && _surface) {
            const bool nmap = c == "hextilednormalmap";
            if (Str(in("file")).empty())  // (as Karma: the default as it is)
                return Emit("cvt", {I("default"), W, W}, W);
            const int coord = op2("mul", I("texcoord"), I("tiling"), 2);
            int tile[3], col[3];
            for (int k = 0; k < 3; ++k) {
                tile[k] = Emit("hex", {coord, I("rotation"), I("rotationrange"), I("scale"),
                                       I("scalerange"), I("offset"), I("offsetrange"), k}, 4).reg;
                _hexSt = tile[k];
                Val v;
                try {
                    v = Image(def, in, nmap ? 3 : W, hd);
                } catch (...) {
                    _hexSt = -1;
                    throw;
                }
                _hexSt = -1;
                col[k] = v.reg;
            }
            auto comb3 = [&](int a, int b, int c3) {
                std::vector<int> l{a, b, c3};
                if (std::optional<V4> f = Fold("comb", l))
                    return Const(*f, 3).reg;
                const int r = NewReg();
                code << "comb " << r << " " << a << " " << b << " " << c3 << ";";
                return r;
            };
            const int tw = comb3(Emit("ext", {tile[0], 2}, 1).reg, Emit("ext", {tile[1], 2}, 1).reg,
                                 Emit("ext", {tile[2], 2}, 1).reg);
            if (!nmap) {
                const int luma = I("lumacoeffs"), contrast = I("falloffcontrast");
                auto lw = [&](int k) {
                    return Emit("mix", {Emit("dot", {col[k], luma, 3}, 1).reg, one, contrast}, 1).reg;
                };
                const int w = Emit("hexblend", {comb3(lw(0), lw(1), lw(2)), tw, I("falloff")}, 3).reg;
                int sum = -1;
                for (int k = 0; k < 3; ++k) {
                    const int t = op2("mul", col[k], Emit("ext", {w, k}, 1).reg, W);
                    sum = sum < 0 ? t : op2("add", sum, t, W);
                }
                return Emit("cvt", {sum, W, W}, W);
            }
            // Karma's mx_hextilednormalmap_vector3, in the tangent frame: each
            // tile's normal turned by its rotation, the three blended as slopes
            // (Mikkelsen 2020). (As there, strength changes nothing.)
            const int w = Emit("hexblend", {Const(V4{1, 1, 1, 0}, 3).reg, tw, I("falloff")}, 3).reg;
            const Val flip = in("flip_g");
            const bool flipG = flip.isConst && flip.constVal[0] != 0;
            int sx = -1, sy = -1;
            for (int k = 0; k < 3; ++k) {
                int x = Emit("ext", {col[k], 0}, 1).reg, y = Emit("ext", {col[k], 1}, 1).reg;
                if (flipG)
                    y = op2("sub", one, y, 1);
                x = op2("sub", op2("mul", x, ConstF(2).reg, 1), one, 1);
                y = op2("sub", op2("mul", y, ConstF(2).reg, 1), one, 1);
                const int z = op2("sub", op2("mul", Emit("ext", {col[k], 2}, 1).reg, ConstF(2).reg, 1), one, 1);
                const int xy = comb3(x, y, zero);
                const int deg = op2("mul", Emit("ext", {tile[k], 3}, 1).reg,
                                    ConstF(_hexTurn * 57.29577951f).reg, 1);
                const int rot = Emit("rot2", {xy, deg}, 2).reg;
                const int f = op2("div", Emit("clamp", {Emit("ext", {w, k}, 1).reg, zero, one}, 1).reg,
                                  op2("max", op1("abs", z, 1), eps, 1), 1);
                const int gx = op2("mul", Emit("ext", {rot, 0}, 1).reg, f, 1),
                          gy = op2("mul", Emit("ext", {rot, 1}, 1).reg, f, 1);
                sx = sx < 0 ? gx : op2("add", sx, gx, 1);
                sy = sy < 0 ? gy : op2("add", sy, gy, 1);
            }
            return FromTangentSpace(comb3(sx, sy, one), one, one, I("tangent"), I("bitangent"),
                                    I("normal"));
        }
        if (c == "flake2d" || c == "flake3d") {
            const int which = output == "id" ? 0 : output == "rand" ? 1 : output == "presence" ? 2
                              : output == "flakenormal" ? 3 : -1;
            if (which < 0)
                Fail(def.name + ": unknown output " + output);
            const int p = c == "flake3d" ? I("position") : Emit("cvt", {I("texcoord"), 2, 3}, 3).reg;
            const int z3 = Const(V4{0, 0, 0, 0}, 3).reg;
            const bool n = which == 3;
            return Emit("flake", {I("size"), I("roughness"), I("coverage"), p, n ? I("normal") : z3,
                                  n ? I("tangent") : z3, n ? I("bitangent") : z3, which},
                        n ? 3 : 1);
        }
        // pbrlib's hair helpers (mx_chiang_hair_bsdf.glsl).
        if (c == "chiang_hair_roughness") {
            const int lr = Emit("clamp", {I("longitudinal"), ConstF(.001f).reg, one}, 1).reg;
            const int ar = Emit("clamp", {I("azimuthal"), ConstF(.001f).reg, one}, 1).reg;
            auto poly = [&](int x, float a, float b, float c2, float e) {
                const int x2 = op2("mul", x, x, 1);
                return op2("add", op2("add", op2("mul", x, ConstF(a).reg, 1), op2("mul", x2, ConstF(b).reg, 1), 1),
                           op2("mul", op2("pow", x, ConstF(e).reg, 1), ConstF(c2).reg, 1), 1);
            };
            int v = poly(lr, .726f, .812f, 3.7f, 20);
            v = op2("mul", v, v, 1);
            const int sv = poly(ar, .265f, 1.194f, 5.372f, 22);
            if (output != "roughness_R") {
                const int sc = I(output == "roughness_TT" ? "scale_TT" : "scale_TRT");
                v = op2("mul", v, op2("mul", sc, sc, 1), 1);
            }
            std::vector<int> l{v, sv};
            if (std::optional<V4> f = Fold("comb", l))
                return Const(*f, 2);
            Val r;
            r.reg = NewReg();
            r.width = 2;
            code << "comb " << r.reg << " " << v << " " << sv << ";";
            return r;
        }
        if (c == "chiang_hair_absorption_from_color") {
            const int b = I("azimuthal_roughness");
            const int b2 = op2("mul", b, b, 1), b3 = op2("mul", b2, b, 1), b4 = op2("mul", b2, b2, 1),
                      b5 = op2("mul", b4, b, 1);
            int f = op2("sub", ConstF(5.969f).reg, op2("mul", b, ConstF(.215f).reg, 1), 1);
            f = op2("add", f, op2("mul", b2, ConstF(2.532f).reg, 1), 1);
            f = op2("sub", f, op2("mul", b3, ConstF(10.73f).reg, 1), 1);
            f = op2("add", f, op2("mul", b4, ConstF(5.574f).reg, 1), 1);
            f = op2("add", f, op2("mul", b5, ConstF(.245f).reg, 1), 1);
            const int sg = op2("div", op1("ln", Emit("clamp", {I("color"), ConstF(.001f).reg, one}, 3).reg, 3), f, 3);
            return Emit("mul", {sg, sg}, 3);
        }
        if (c == "deon_hair_absorption_from_melanin") {
            const int m = op2("sub", zero, op1("ln", op2("max", op2("sub", one, I("melanin_concentration"), 1),
                                                         ConstF(.0001f).reg, 1), 1), 1);
            const int red = I("melanin_redness");
            const int eu = op2("mul", m, op2("sub", one, red, 1), 1), ph = op2("mul", m, red, 1);
            const int a = op2("mul", op2("sub", zero, op1("ln", I("eumelanin_color"), 3), 3), eu, 3);
            const int b = op2("mul", op2("sub", zero, op1("ln", I("pheomelanin_color"), 3), 3), ph, 3);
            return Emit("max", {op2("add", a, b, 3), zero}, 3);
        }
        return Val();
    }

    // The sign of a hex tile's turn in a normal map (measured against Karma).
    float _hexTurn = 1;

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
            if (_hexSt >= 0)  // (a hex tile: at its coordinate, repeated)
                return ImageLookup(Str(in("file")),
                                   color && has("srgb") && cs.find("lin") != 0 ? "sRGB" : "linear",
                                   space, _hexSt, I_("default", in), W, 0, 0);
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
  public:
    bool _emission = false;  // an emission input: a light's point has no tangents
  private:
    int _hexSt = -1;  // the register of a hex tile's coordinate while its image is looked up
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
    comp._emission = TfStringStartsWith(input, "emission") || TfStringStartsWith(input, "emissive");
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
