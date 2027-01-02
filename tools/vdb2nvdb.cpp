// SPDX-License-Identifier: Apache-2.0
// punkray_vdb2nvdb: convert float grids of an OpenVDB file to a NanoVDB file
// for pbrt's "nanovdb" medium.
//
//   punkray_vdb2nvdb in.vdb out.nvdb densityGrid [temperatureGrid]
//   punkray_vdb2nvdb --grid in.vdb out.nvdb name
//
// The density grid is written as "density", the temperature grid (if given
// and found) as "temperature" (pbrt's default grid names). The density
// grid's world-space bounding box goes to out.nvdb.bbox as six numbers
// (min x y z, max x y z). Exit status 0 on success.
//
// Half grids (PERFPLAN P6a): a density or temperature grid the file flags
// is_saved_as_half_float holds no more than 16 bits per voxel. When every value
// (voxels, tiles, background) is exactly a half, it is written as a NanoVDB
// int16 grid holding the half bits, which pbrt's nanovdb medium decodes to the
// same floats (half the memory, the same image). Otherwise, or with --float
// before the arguments, it stays a float grid.
//
// --quantize fp16 | fpn[:tolerance] (PERFPLAN P6a.2, opt-in, lossy): density
// and temperature grids as NanoVDB Fp16 (16 bits per voxel between each leaf's
// minimum and maximum) or FpN (1-16 bits per leaf, the fewest that keep every
// voxel within tolerance x the grid's value range; default 0.005). With fp16,
// grids the lossless half path takes stay half. The error against the file's
// values is measured on every voxel and written to out.nvdb.stats, one line per
// grid: name kind floatBytes bytes maxAbsError maxError/range rmsError/range.
//
// --velocity names open close (motion blur of volumes): one vector grid, or the
// names of three float grids "x,y,z", written as "velocity": kept where the
// density or temperature has voxels, and carried on outwards (each layer the mean
// of its neighbours further in) as far as they move between `open` and `close`
// (seconds from the frame, times any scale), which the box in .bbox covers too.
//
// --grid (GPUPLAN L12.1, volume sampling in shaders): one grid, float (or
// double, written as float) or vector (Vec3s/Vec3d, as Vec3f), written as
// "value"; the grid's class (fog volume, level set) doesn't matter.
//
// --points (GPUPLAN L12.3, Punk Ray VDB Sample in points mode):
//   punkray_vdb2nvdb --points in.vdb out.nvdb grid attrib radiusattrib
// One VDB points grid (grid "" = the first) as a NanoVDB point grid (pbrt's
// punkraypointread). Only P, attrib (float or vector), radiusattrib (float;
// "" = none) and id (if present, for the Atop blend's order) are kept, so
// the file holds only what the render reads. Attribute codecs (fixed-point
// P, unit-range colours, truncated floats) are decoded to float32.
//
// Built with pbrt's own NanoVDB headers so the file version matches what pbrt
// reads, against OpenVDB (Houdini's libopenvdb_sesi).
#include <openvdb/openvdb.h>
#include <openvdb/points/PointAttribute.h>
#include <openvdb/points/PointDataGrid.h>
#include <openvdb/points/PointGroup.h>
#include <openvdb/tools/Count.h>
#include <openvdb/tools/Interpolation.h>
#include <openvdb/tools/Morphology.h>
#include <openvdb/tree/LeafManager.h>
#include <nanovdb/util/IO.h>
#include <nanovdb/util/OpenToNanoVDB.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// The half path: an OpenVDB tree of int16 (half bits), same topology.
using HalfBitsTree = openvdb::tree::Tree4<int16_t, 5, 4, 3>::Type;
using HalfBitsGrid = openvdb::Grid<HalfBitsTree>;

static bool exactHalf(float v, int16_t *bits)
{
    const openvdb::math::half h(v);
    const float back = float(h);
    if (std::memcmp(&back, &v, sizeof(float)) != 0)
        return false;
    *bits = int16_t(h.bits());
    return true;
}

// A float grid flagged as saved at half precision whose values are all
// halves, as an int16 grid of half bits; nullptr otherwise.
static HalfBitsGrid::Ptr halfBitsGrid(const openvdb::FloatGrid &g)
{
    openvdb::BoolMetadata::ConstPtr flag =
        g.getMetadata<openvdb::BoolMetadata>("is_saved_as_half_float");
    if (!g.saveFloatAsHalf() && !(flag && flag->value()))
        return nullptr;
    int16_t bg;
    if (!exactHalf(g.background(), &bg))
        return nullptr;
    HalfBitsTree::Ptr t(new HalfBitsTree(g.tree(), bg, openvdb::TopologyCopy()));
    // Leaves: every value, active or not (the sampler reads inactive ones too).
    for (auto l = t->beginLeaf(); l; ++l) {
        const openvdb::FloatTree::LeafNodeType *src = g.tree().probeConstLeaf(l->origin());
        if (!src)
            return nullptr;
        for (openvdb::Index i = 0; i < HalfBitsTree::LeafNodeType::SIZE; ++i) {
            int16_t b;
            if (!exactHalf(src->getValue(i), &b))
                return nullptr;
            l->setValueOnly(i, b);
        }
    }
    // Tiles above the leaves.
    openvdb::FloatGrid::ConstAccessor acc = g.getConstAccessor();
    HalfBitsTree::ValueAllIter it = t->beginValueAll();
    it.setMaxDepth(HalfBitsTree::ValueAllIter::LEAF_DEPTH - 1);
    for (; it; ++it) {
        int16_t b;
        if (!exactHalf(acc.getValue(it.getCoord()), &b))
            return nullptr;
        it.setValue(b);
    }
    HalfBitsGrid::Ptr h = HalfBitsGrid::create(t);
    h->setTransform(g.transform().copy());
    h->setGridClass(openvdb::GRID_UNKNOWN);  // NanoVDB: fog volumes are float only
    h->setName(g.getName());
    return h;
}

static bool useHalf = true;

// --quantize: 0 off, 1 Fp16, 2 FpN.
static int quantize = 0;
static std::string velocityNames;  // --velocity
static double velocityTimes[2] = {0, 0};
static float quantizeTolerance = 0.005f;
static std::string statsText;

static void activeRange(const openvdb::FloatGrid &g, float *lo, float *hi)
{
    const openvdb::math::MinMax<float> mm = openvdb::tools::minMax(g.tree());
    *lo = mm.min();
    *hi = mm.max();
}

// The error of a quantized grid against the float grid, over every leaf value
// (tiles are stored exactly).
template <typename BuildT>
static void measure(const openvdb::FloatGrid &g, const nanovdb::GridHandle<nanovdb::HostBuffer> &q,
                    const char *kind, size_t floatBytes)
{
    const nanovdb::NanoGrid<BuildT> *ng = q.grid<BuildT>();
    float lo = 0, hi = 0;
    activeRange(g, &lo, &hi);
    const double range = std::max(double(hi) - lo, 1e-30);
    double maxErr = 0, sum2 = 0;
    size_t n = 0;
    auto acc = ng->getAccessor();
    for (auto l = g.tree().cbeginLeaf(); l; ++l)
        for (openvdb::Index i = 0; i < openvdb::FloatTree::LeafNodeType::SIZE; ++i) {
            const openvdb::Coord c = l->offsetToGlobalCoord(i);
            const double e = std::abs(double(acc.getValue(nanovdb::Coord(c.x(), c.y(), c.z()))) -
                                      double(l->getValue(i)));
            maxErr = std::max(maxErr, e);
            sum2 += e * e;
            ++n;
        }
    char line[256];
    snprintf(line, sizeof(line), "%s %s %zu %zu %.6g %.6g %.6g\n", g.getName().c_str(), kind,
             floatBytes, size_t(q.size()), maxErr, maxErr / range,
             n ? std::sqrt(sum2 / n) / range : 0.0);
    statsText += line;
}

// A density or temperature grid for the medium: int16 half bits when
// lossless (see above), float otherwise.
static nanovdb::GridHandle<nanovdb::HostBuffer> mediumGrid(const openvdb::FloatGrid &g)
{
    auto stat = [&](const char *kind, size_t bytes, size_t floatBytes) {
        char line[256];
        snprintf(line, sizeof(line), "%s %s %zu %zu 0 0 0\n", g.getName().c_str(), kind,
                 floatBytes, bytes);
        statsText += line;
    };
    if (useHalf && quantize != 2)
        if (HalfBitsGrid::Ptr h = halfBitsGrid(g)) {
            auto handle = nanovdb::openToNanoVDB<nanovdb::HostBuffer, HalfBitsTree, int16_t>(*h);
            if (quantize)
                stat("half", handle.size(), nanovdb::openToNanoVDB(g).size());
            return handle;
        }
    if (quantize == 0)
        return nanovdb::openToNanoVDB(g);
    const size_t floatBytes = nanovdb::openToNanoVDB(g).size();
    if (quantize == 1) {
        auto q = nanovdb::openToNanoVDB<nanovdb::HostBuffer, openvdb::FloatTree, nanovdb::Fp16>(g);
        measure<nanovdb::Fp16>(g, q, "fp16", floatBytes);
        return q;
    }
    float lo = 0, hi = 0;
    activeRange(g, &lo, &hi);
    nanovdb::OpenToNanoVDB<float, nanovdb::FpN, nanovdb::AbsDiff, nanovdb::HostBuffer> conv;
    conv.oracle() = nanovdb::AbsDiff(std::max(quantizeTolerance * (hi - lo), 1e-30f));
    auto q = conv(g);
    measure<nanovdb::FpN>(g, q, "fpn", floatBytes);
    return q;
}

static openvdb::FloatGrid::Ptr readFloatGrid(openvdb::io::File &file, const std::string &name)
{
    if (name.empty() || !file.hasGrid(name))
        return nullptr;
    openvdb::GridBase::Ptr base = file.readGrid(name);
    openvdb::FloatGrid::Ptr grid = openvdb::gridPtrCast<openvdb::FloatGrid>(base);
    if (!grid)
        fprintf(stderr, "punkray_vdb2nvdb: grid \"%s\" is not a float grid\n", name.c_str());
    return grid;
}

template <typename To, typename From>
static typename To::Ptr castGrid(const From &g);

// The velocities of --velocity (see the top of the file).
static openvdb::Vec3SGrid::Ptr velocityGrid(openvdb::io::File &file, const std::string &names,
                                            const std::vector<openvdb::FloatGrid::Ptr> &smoke,
                                            double seconds)
{
    using openvdb::Vec3d;
    using openvdb::Vec3s;
    std::vector<std::string> name;
    for (size_t a = 0, b; a <= names.size(); a = b + 1) {
        b = std::min(names.find(',', a), names.size());
        name.push_back(names.substr(a, b - a));
    }
    openvdb::Vec3SGrid::Ptr v;
    openvdb::FloatGrid::Ptr c[3];
    if (name.size() == 3) {
        for (int k = 0; k < 3; ++k)
            if (!(c[k] = readFloatGrid(file, name[k])))
                return nullptr;
    } else {
        if (!file.hasGrid(names))
            return nullptr;
        openvdb::GridBase::Ptr base = file.readGrid(names);
        v = openvdb::gridPtrCast<openvdb::Vec3SGrid>(base);
        if (auto d = openvdb::gridPtrCast<openvdb::Vec3DGrid>(base))
            v = castGrid<openvdb::Vec3SGrid>(*d);
        if (!v)
            return nullptr;
        if (base->getGridClass() == openvdb::GRID_STAGGERED)
            v->setGridClass(openvdb::GRID_STAGGERED);
    }
    const openvdb::math::Transform &from = v ? v->transform() : c[0]->transform();
    // Its own voxels, or larger ones when things move many of them.
    double most = 0;
    if (v) {
        for (auto it = v->cbeginValueOn(); it; ++it)
            most = std::max(most, double(it->length()));
    } else {
        double m2 = 0;
        for (int k = 0; k < 3; ++k) {
            const openvdb::math::MinMax<float> mm = openvdb::tools::minMax(c[k]->tree());
            const double m = std::max(std::abs(mm.min()), std::abs(mm.max()));
            m2 += m * m;
        }
        most = std::sqrt(m2);
    }
    const Vec3d size = from.voxelSize();
    const double voxel = std::min({size.x(), size.y(), size.z()});
    int larger = 1;
    while (most * seconds / (voxel * larger) > 12 && larger < 64)
        larger *= 2;
    openvdb::math::Transform::Ptr to = from.copy();
    if (larger > 1) {
        to->preScale(double(larger));
        // (Voxel centres: a large one's is the middle of the small ones'.)
        to->preTranslate(Vec3d((larger - 1) / (2.0 * larger)));
    }
    auto out = openvdb::Vec3SGrid::create(Vec3s(0.f));
    out->setTransform(to);
    openvdb::BoolTree own(false);  // (the voxels around the smoke's own, without the margin)
    for (const openvdb::FloatGrid::Ptr &g : smoke) {
        if (!g)
            continue;
        // Every voxel of `out` that a lookup between two active voxels can read.
        auto mask = openvdb::BoolGrid::create(false);
        auto acc = mask->getAccessor();
        openvdb::tree::ValueAccessor<openvdb::BoolTree> ownAcc(own);
        auto fill = [&](const openvdb::CoordBBox &box, int margin, double slack,
                        openvdb::BoolTree &tree, openvdb::tree::ValueAccessor<openvdb::BoolTree> &acc) {
            openvdb::BBoxd w;
            for (int i = 0; i < 8; ++i)
                w.expand(to->worldToIndex(g->transform().indexToWorld(
                    Vec3d((i & 1) ? box.max().x() + margin : box.min().x() - margin,
                          (i & 2) ? box.max().y() + margin : box.min().y() - margin,
                          (i & 4) ? box.max().z() + margin : box.min().z() - margin))));
            const openvdb::CoordBBox r(openvdb::Coord::floor(w.min() + Vec3d(slack)),
                                       openvdb::Coord::ceil(w.max() - Vec3d(slack)));
            if (r.volume() > 4096)
                tree.sparseFill(r, true, true);
            else
                for (auto it = r.begin(); it; ++it)
                    acc.setValueOn(*it, true);
        };
        auto mark = [&](const openvdb::CoordBBox &box) {
            fill(box, 1, 0, mask->tree(), acc);
            fill(box, 0, 1e-3, own, ownAcc);  // (the same grid: the voxel alone)
        };
        // (Leaves as a whole where they are full: most of a volume.)
        for (auto it = g->cbeginValueOn(); it; ++it)
            if (!it.isVoxelValue())
                mark(it.getBoundingBox());
        for (auto l = g->tree().cbeginLeaf(); l; ++l) {
            if (l->isDense())
                mark(l->getNodeBoundingBox());
            else
                for (auto it = l->cbeginValueOn(); it; ++it)
                    mark(openvdb::CoordBBox(it.getCoord(), it.getCoord()));
        }
        mask->tree().voxelizeActiveTiles();
        out->tree().topologyUnion(mask->tree());
    }
    out->tree().voxelizeActiveTiles();
    {
        openvdb::tree::LeafManager<openvdb::Vec3STree> leaves(out->tree());
        // Around the smoke's own voxels a file may have no velocities (spray: only where particles
        // are). Those aren't zero but unknown: carried on from inside, as further out.
        auto known = [&](const auto &grid, const Vec3d &w) {
            const Vec3d i = grid.transform().worldToIndex(w);
            const openvdb::CoordBBox r(openvdb::Coord::floor(i + Vec3d(1e-3)), openvdb::Coord::ceil(i - Vec3d(1e-3)));
            for (auto it = r.begin(); it; ++it)
                if (grid.tree().isValueOn(*it))
                    return true;
            return false;
        };
        leaves.foreach([&](openvdb::Vec3STree::LeafNodeType &leaf, size_t) {
            openvdb::tree::ValueAccessor<const openvdb::BoolTree> inside(own);
            using Box = openvdb::tools::BoxSampler;
            using Staggered = openvdb::tools::StaggeredBoxSampler;
            auto va = v ? std::make_unique<openvdb::Vec3SGrid::ConstAccessor>(v->getConstAccessor()) : nullptr;
            const bool staggered = v && v->getGridClass() == openvdb::GRID_STAGGERED;
            for (auto it = leaf.beginValueOn(); it; ++it) {
                const Vec3d w = to->indexToWorld(it.getCoord());
                Vec3s x(0.f);
                if (!inside.isValueOn(it.getCoord()) &&
                    !(v ? known(*v, w) : known(*c[0], w) || known(*c[1], w) || known(*c[2], w))) {
                    it.setValue(x);
                    it.setValueOff();
                    continue;
                }
                if (v) {
                    const Vec3d i = v->transform().worldToIndex(w);
                    if (staggered)
                        Staggered::sample(*va, i, x);
                    else
                        Box::sample(*va, i, x);
                } else
                    for (int k = 0; k < 3; ++k) {
                        float s = 0;
                        Box::sample(c[k]->tree(), c[k]->transform().worldToIndex(w), s);
                        x[k] = s;
                    }
                for (int k = 0; k < 3; ++k)
                    if (!std::isfinite(x[k]))
                        x[k] = 0;
                it.setValue(x);
            }
        });
    }
    // Outwards, as far as anything moves (and the lookup's own voxel).
    double moves = 0;
    for (auto it = out->cbeginValueOn(); it; ++it)
        moves = std::max(moves, double(it->length()));
    const int layers = moves == 0 ? 0 : int(std::ceil(moves * seconds / (voxel * larger))) + 4;
    for (int n = 0; n < layers; ++n) {
        const openvdb::BoolTree before(out->tree(), false, openvdb::TopologyCopy());
        openvdb::tools::dilateActiveValues(out->tree(), 1, openvdb::tools::NN_FACE_EDGE_VERTEX,
                                           openvdb::tools::EXPAND_TILES);
        const openvdb::Vec3STree &read = out->tree();
        openvdb::tree::LeafManager<openvdb::Vec3STree> leaves(out->tree());
        leaves.foreach([&](openvdb::Vec3STree::LeafNodeType &leaf, size_t) {
            openvdb::tree::ValueAccessor<const openvdb::BoolTree> was(before);
            openvdb::tree::ValueAccessor<const openvdb::Vec3STree> value(read);
            for (auto it = leaf.beginValueOn(); it; ++it) {
                const openvdb::Coord p = it.getCoord();
                if (was.isValueOn(p))
                    continue;
                Vec3s sum(0.f);
                int count = 0;
                for (int q = 0; q < 27; ++q) {
                    const openvdb::Coord o = p.offsetBy(q % 3 - 1, (q / 3) % 3 - 1, q / 9 - 1);
                    if (was.isValueOn(o)) {
                        sum += value.getValue(o);
                        ++count;
                    }
                }
                if (count)
                    it.setValue(sum / float(count));
            }
        });
    }
    out->setName("velocity");
    return out;
}

// A grid with another value type (double -> float, Vec3d -> Vec3s): active
// voxels and tiles copied over.
template <typename To, typename From>
static typename To::Ptr castGrid(const From &g)
{
    using V = typename To::ValueType;
    typename To::Ptr t = To::create(V(g.background()));
    t->setTransform(g.transform().copy());
    for (auto it = g.cbeginValueOn(); it; ++it) {
        if (it.isVoxelValue())
            t->tree().setValueOn(it.getCoord(), V(*it));
        else
            t->tree().fill(it.getBoundingBox(), V(*it), true);
    }
    return t;
}

// --grid in.vdb out.nvdb name
static int convertOne(const std::string &in, const std::string &out, const std::string &name)
{
    openvdb::initialize();
    openvdb::io::File file(in);
    file.open(false);
    if (!file.hasGrid(name)) {
        fprintf(stderr, "punkray_vdb2nvdb: %s: no grid \"%s\"\n", in.c_str(), name.c_str());
        return 1;
    }
    openvdb::GridBase::Ptr base = file.readGrid(name);
    file.close();
    nanovdb::GridHandle<nanovdb::HostBuffer> h;
    openvdb::FloatGrid::Ptr fg = openvdb::gridPtrCast<openvdb::FloatGrid>(base);
    openvdb::Vec3SGrid::Ptr vg = openvdb::gridPtrCast<openvdb::Vec3SGrid>(base);
    if (auto d = openvdb::gridPtrCast<openvdb::DoubleGrid>(base))
        fg = castGrid<openvdb::FloatGrid>(*d);
    else if (auto d = openvdb::gridPtrCast<openvdb::Vec3DGrid>(base))
        vg = castGrid<openvdb::Vec3SGrid>(*d);
    if (fg) {
        fg->setName("value");
        h = nanovdb::openToNanoVDB(*fg);
    } else if (vg) {
        vg->setName("value");
        h = nanovdb::openToNanoVDB(*vg);
    } else {
        fprintf(stderr, "punkray_vdb2nvdb: %s: grid \"%s\" is %s (float or vector only)\n",
                in.c_str(), name.c_str(), base->valueType().c_str());
        return 1;
    }
    std::vector<nanovdb::GridHandle<nanovdb::HostBuffer>> handles;
    handles.push_back(std::move(h));
    nanovdb::io::writeGrids(out, handles);
    return 0;
}

// --points in.vdb out.nvdb grid attrib radiusattrib
static int convertPoints(const std::string &in, const std::string &out, const std::string &name,
                         const std::string &attrib, const std::string &radattrib)
{
    namespace pts = openvdb::points;
    openvdb::initialize();
    openvdb::io::File file(in);
    file.open(false);
    pts::PointDataGrid::Ptr grid;
    for (auto it = file.beginName(); it != file.endName(); ++it) {
        if (!name.empty() && it.gridName() != name)
            continue;
        openvdb::GridBase::Ptr base = file.readGrid(it.gridName());
        grid = openvdb::gridPtrCast<pts::PointDataGrid>(base);
        if (grid || !name.empty())
            break;
    }
    file.close();
    if (!grid) {
        if (name.empty())
            fprintf(stderr, "punkray_vdb2nvdb: %s: no VDB points grid\n", in.c_str());
        else
            fprintf(stderr, "punkray_vdb2nvdb: %s: no VDB points grid \"%s\"\n", in.c_str(),
                    name.c_str());
        return 1;
    }
    auto leaf = grid->tree().cbeginLeaf();
    if (!leaf) {
        fprintf(stderr, "punkray_vdb2nvdb: %s: grid \"%s\" has no points\n", in.c_str(),
                grid->getName().c_str());
        return 1;
    }
    const pts::AttributeSet::Descriptor &desc = leaf->attributeSet().descriptor();
    auto typeOf = [&](const std::string &n) {
        const size_t i = desc.find(n);
        return i == pts::AttributeSet::INVALID_POS ? std::string() : desc.valueType(i);
    };
    // The attribute to read: float or vector; a missing one reads 0 (the
    // render warns), as Point Read.
    const std::string at = typeOf(attrib), rt = typeOf(radattrib), it = typeOf("id");
    if (!at.empty() && at != "float" && at != "vec3s") {
        fprintf(stderr, "punkray_vdb2nvdb: %s: attribute \"%s\" is %s (float or vector only)\n",
                in.c_str(), attrib.c_str(), at.c_str());
        return 1;
    }
    if (!rt.empty() && rt != "float") {
        fprintf(stderr, "punkray_vdb2nvdb: %s: radius attribute \"%s\" is %s (float only)\n",
                in.c_str(), radattrib.c_str(), rt.c_str());
        return 1;
    }
    // Houdini writes a tuple attribute that isn't typed as a vector or color
    // (a float[3] Cd made without type info) as a float array with stride 3;
    // NanoVDB's converter would copy one float per point. Repack it as vec3s
    // (missing components 0).
    std::string attribType = at;
    if (at == "float") {
        const openvdb::Index stride =
            leaf->constAttributeArray(desc.find(attrib)).stride();
        if (stride == 0) {
            fprintf(stderr, "punkray_vdb2nvdb: %s: attribute \"%s\" has a varying size\n",
                    in.c_str(), attrib.c_str());
            return 1;
        }
        if (stride > 1) {
            const std::string tmp = "__punkray_vec";
            pts::appendAttribute<openvdb::Vec3f>(grid->tree(), tmp);
            for (auto l = grid->tree().beginLeaf(); l; ++l) {
                pts::AttributeHandle<float> src(l->constAttributeArray(attrib));
                pts::AttributeWriteHandle<openvdb::Vec3f> dst(l->attributeArray(tmp));
                for (auto i = l->beginIndexAll(); i; ++i) {
                    openvdb::Vec3f v(0.f);
                    for (openvdb::Index c = 0; c < std::min<openvdb::Index>(stride, 3); ++c)
                        v[c] = src.get(*i, c);
                    dst.set(*i, v);
                }
            }
            pts::dropAttributes(grid->tree(), std::vector<std::string>{attrib});
            pts::renameAttributes(grid->tree(), std::vector<std::string>{tmp},
                                  std::vector<std::string>{attrib});
            attribType = "vec3s";
        }
    }
    const pts::AttributeSet::Descriptor &desc2 =
        grid->tree().cbeginLeaf()->attributeSet().descriptor();
    std::vector<std::string> drop;
    for (const auto &kv : desc2.map()) {
        const std::string &n = kv.first;
        const bool keep = n == "P" || (n == attrib && !attribType.empty()) ||
                          (n == radattrib && !rt.empty()) ||
                          (n == "id" && (it == "int32" || it == "int64"));
        if (!keep)
            drop.push_back(n);
    }
    // Groups are attributes too (descriptor's group map): drop them first.
    std::vector<std::string> groups;
    for (const auto &kv : desc2.groupMap())
        groups.push_back(kv.first);
    if (!groups.empty())
        pts::dropGroups(grid->tree(), groups);
    std::vector<std::string> left;
    for (const std::string &n : drop)
        if (std::find(groups.begin(), groups.end(), n) == groups.end())
            left.push_back(n);
    if (!left.empty())
        pts::dropAttributes(grid->tree(), left);
    nanovdb::GridHandle<nanovdb::HostBuffer> h = nanovdb::openToNanoVDB(*grid);
    std::vector<nanovdb::GridHandle<nanovdb::HostBuffer>> handles;
    handles.push_back(std::move(h));
    nanovdb::io::writeGrids(out, handles);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 7 && std::string(argv[1]) == "--points") {
        try {
            return convertPoints(argv[2], argv[3], argv[4], argv[5], argv[6]);
        } catch (const std::exception &e) {
            fprintf(stderr, "punkray_vdb2nvdb: %s\n", e.what());
            return 1;
        }
    }
    if (argc == 5 && std::string(argv[1]) == "--grid") {
        try {
            return convertOne(argv[2], argv[3], argv[4]);
        } catch (const std::exception &e) {
            fprintf(stderr, "punkray_vdb2nvdb: %s\n", e.what());
            return 1;
        }
    }
    for (;;) {
        if (argc > 1 && std::string(argv[1]) == "--float") {
            useHalf = false;
            --argc;
            ++argv;
        } else if (argc > 2 && std::string(argv[1]) == "--quantize") {
            const std::string m = argv[2];
            if (m == "fp16")
                quantize = 1;
            else if (m.compare(0, 3, "fpn") == 0) {
                quantize = 2;
                if (m.size() > 4 && m[3] == ':')
                    quantizeTolerance = std::stof(m.substr(4));
            } else if (m != "off") {
                fprintf(stderr, "punkray_vdb2nvdb: --quantize %s: fp16, fpn[:tol] or off\n",
                        m.c_str());
                return 2;
            }
            argc -= 2;
            argv += 2;
        } else if (argc > 4 && std::string(argv[1]) == "--velocity") {
            velocityNames = argv[2];
            velocityTimes[0] = std::stod(argv[3]);
            velocityTimes[1] = std::stod(argv[4]);
            argc -= 4;
            argv += 4;
        } else
            break;
    }
    if (argc < 4) {
        fprintf(stderr,
                "usage: %s [--float] [--quantize fp16|fpn[:tol]] in.vdb out.nvdb densityGrid "
                "[temperatureGrid|\"\" [sizeGrid]]\n",
                argv[0]);
        return 2;
    }
    const std::string in = argv[1], out = argv[2], dname = argv[3],
                      tname = argc > 4 ? argv[4] : "", sname = argc > 5 ? argv[5] : "";
    try {
        openvdb::initialize();
        openvdb::io::File file(in);
        file.open(false);  // no delayed loading
        openvdb::FloatGrid::Ptr density = readFloatGrid(file, dname);
        if (!density) {
            fprintf(stderr, "punkray_vdb2nvdb: %s: no float grid \"%s\"\n", in.c_str(),
                    dname.c_str());
            return 1;
        }
        openvdb::FloatGrid::Ptr temperature = readFloatGrid(file, tname);
        openvdb::FloatGrid::Ptr size = readFloatGrid(file, sname);
        openvdb::Vec3SGrid::Ptr velocity;
        if (!velocityNames.empty()) {
            velocity = velocityGrid(file, velocityNames, {density, temperature},
                                    std::max(std::abs(velocityTimes[0]), std::abs(velocityTimes[1])));
            if (!velocity)
                fprintf(stderr, "punkray_vdb2nvdb: %s: no velocity grid \"%s\"\n", in.c_str(),
                        velocityNames.c_str());
        }
        file.close();

        std::vector<nanovdb::GridHandle<nanovdb::HostBuffer>> handles;
        density->setName("density");
        handles.push_back(mediumGrid(*density));
        if (temperature) {
            temperature->setName("temperature");
            handles.push_back(mediumGrid(*temperature));
        }
        if (size) {  // (of the particles: CLOSUREPLAN V5; where there are none it isn't used)
            size->setName("size");
            handles.push_back(mediumGrid(*size));
        } else if (!sname.empty())
            fprintf(stderr, "punkray_vdb2nvdb: %s: no float grid \"%s\"\n", in.c_str(),
                    sname.c_str());
        openvdb::Vec3d movesLo(0.0), movesHi(0.0);
        if (velocity && velocity->activeVoxelCount() > 0) {
            handles.push_back(nanovdb::openToNanoVDB(*velocity));
            for (auto it = velocity->cbeginValueOn(); it; ++it)
                for (int k = 0; k < 3; ++k)
                    for (double t : velocityTimes) {
                        movesLo[k] = std::min(movesLo[k], t * (*it)[k]);
                        movesHi[k] = std::max(movesHi[k], t * (*it)[k]);
                    }
        }
        nanovdb::io::writeGrids(out, handles);

        // World-space bounds of the active voxels as pbrt samples them (linear
        // interpolation reaches one voxel past the outermost centres), of the
        // temperature grid too (fire can reach past the smoke).
        openvdb::BBoxd wb;
        for (const openvdb::FloatGrid::Ptr &g : {density, temperature}) {
            if (!g)
                continue;
            const openvdb::CoordBBox ib = g->evalActiveVoxelBoundingBox();
            if (ib.empty())
                continue;
            const openvdb::Vec3d lo = ib.min().asVec3d() - openvdb::Vec3d(1);
            const openvdb::Vec3d hi = ib.max().asVec3d() + openvdb::Vec3d(1);
            for (int c = 0; c < 8; ++c) {
                openvdb::Vec3d p((c & 1) ? hi.x() : lo.x(), (c & 2) ? hi.y() : lo.y(),
                                 (c & 4) ? hi.z() : lo.z());
                wb.expand(g->transform().indexToWorld(p));
            }
        }
        if (!wb.empty())
            wb = openvdb::BBoxd(wb.min() + movesLo, wb.max() + movesHi);
        if (quantize) {
            FILE *sf = fopen((out + ".stats").c_str(), "w");
            if (!sf)
                return 1;
            fputs(statsText.c_str(), sf);
            fclose(sf);
        }
        FILE *f = fopen((out + ".bbox").c_str(), "w");
        if (!f)
            return 1;
        fprintf(f, "%.9g %.9g %.9g %.9g %.9g %.9g\n", wb.min().x(), wb.min().y(),
                wb.min().z(), wb.max().x(), wb.max().y(), wb.max().z());
        fclose(f);
    } catch (const std::exception &e) {
        fprintf(stderr, "punkray_vdb2nvdb: %s\n", e.what());
        return 1;
    }
    return 0;
}
