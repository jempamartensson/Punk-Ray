// Copyright 2026 Jens Mårtensson. Part of Punk Ray.
// SPDX-License-Identifier: Apache-2.0
//
// punkray_houvdb.so (CLOSUREPLAN V7): volumes from Houdini's memory. The plugin loads it
// in Houdini only, so that it needs no OpenVDB itself. A held VDB shares its voxels with
// Houdini's (Houdini copies them before it changes them).
#include <GEO/GEO_PrimVDB.h>
#include <GEO/GEO_PrimVolume.h>
#include <GT/GT_PrimVDB.h>
#include <GT/GT_PrimVolume.h>
#include <GU/GU_Detail.h>
#include <GU/GU_PrimVDB.h>
#include <UT/UT_VoxelArray.h>
#include <openvdb/openvdb.h>

#include <cstdio>
#include <exception>

using Held = openvdb::GridBase::ConstPtr;

static void *Hold(const openvdb::GridBase &g)
{
    if (!g.isType<openvdb::FloatGrid>() && !g.isType<openvdb::Vec3SGrid>())  // (velocities)
        return nullptr;
    return new Held(g.copyGrid());
}

// prim: what SOPgetVDBVolumePrimitiveWithIndex (vdb) or SOPgetHoudiniVolumePrimitive of
// Houdini's USD_SopVol.so gives: a new GT primitive, ours to release. Null if it isn't
// floats.
extern "C" void *punkray_vdb_hold(void *prim, int vdb)
{
    if (!prim)
        return nullptr;
    const GT_PrimitiveHandle handle(static_cast<GT_Primitive *>(prim));
    try {
        openvdb::initialize();
        if (vdb) {
            auto *p = dynamic_cast<const GT_PrimVDB *>(handle.get());
            return p && p->getGeoPrimitive() ? Hold(p->getGeoPrimitive()->getGrid()) : nullptr;
        }
        auto *p = dynamic_cast<const GT_PrimVolume *>(handle.get());
        auto *volume = p ? dynamic_cast<const GEO_PrimVolume *>(p->getGeoPrimitive()) : nullptr;
        if (!volume)
            return nullptr;
        GU_Detail made;
        const GU_PrimVDB *v = GU_PrimVDB::buildFromPrimVolume(made, *volume, nullptr, false, true, 0);
        if (!v)
            return nullptr;
        // Only its place: it takes values close to 0 for nothing (a share of soot is 1e-7).
        auto grid = openvdb::FloatGrid::create(0.f);
        grid->setTransform(v->getGrid().transform().copy());
        UT_VoxelArrayReadHandleF voxels = volume->getVoxelHandle();
        auto to = grid->getAccessor();
        UT_VoxelArrayIteratorF it;
        it.setHandle(voxels);
        for (it.rewind(); !it.atEnd(); it.advance())
            if (const float x = it.getValue(); x != 0)
                to.setValue(openvdb::Coord(it.x(), it.y(), it.z()), x);
        return new Held(grid);
    } catch (const std::exception &) {
        return nullptr;
    }
}

extern "C" void punkray_vdb_release(void *held)
{
    delete static_cast<Held *>(held);
}

// The same voxels in the same place.
extern "C" int punkray_vdb_same(const void *a, const void *b)
{
    const Held &x = *static_cast<const Held *>(a), &y = *static_cast<const Held *>(b);
    return &x->constBaseTree() == &y->constBaseTree() && x->transform() == y->transform();
}

extern "C" int punkray_vdb_empty(const void *held)
{
    return (*static_cast<const Held *>(held))->constBaseTree().activeVoxelCount() == 0;
}

extern "C" int punkray_vdb_write(const char *file, const void *const *held,
                                 const char *const *names, int n)
{
    try {
        openvdb::GridCPtrVec grids;
        for (int i = 0; i < n; ++i) {
            openvdb::GridBase::Ptr g = openvdb::ConstPtrCast<openvdb::GridBase>(
                (*static_cast<const Held *>(held[i]))->copyGrid());
            g->setName(names[i]);
            g->setSaveFloatAsHalf(false);
            grids.push_back(g);
        }
        openvdb::io::File out(file);
        out.setCompression(openvdb::io::COMPRESS_ACTIVE_MASK);  // (fast; it's read once)
        out.write(grids);
        out.close();
        return 1;
    } catch (const std::exception &e) {
        fprintf(stderr, "hdPunkRay: writing %s: %s\n", file, e.what());
        return 0;
    }
}
