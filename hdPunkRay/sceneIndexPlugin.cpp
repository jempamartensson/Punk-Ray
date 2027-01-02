// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// The implicit-surface scene index is adapted from OpenUSD's hdEmbree (Copyright
// 2022 Pixar), modified for Punk Ray. That part is under the Tomorrow Open Source
// Technology License 1.0 (third_party/openusd/LICENSE.txt, https://openusd.org/license).
//
// Converts the implicit cube and plane to (bilinear) meshes for hdPunkRay.
// Spheres, cylinders, cones and capsules stay implicit: HdPunkRayImplicit writes
// them as exact pbrt shapes (USD's meshes for them are coarse Catmull-Clark
// cages that subdivision shrinks).
#include "hdPunkRay.h"

#include "pxr/pxr.h"
#include "pxr/imaging/hd/filteringSceneIndex.h"
#include "pxr/imaging/hd/overlayContainerDataSource.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/sceneGlobalsSchema.h"
#include "pxr/imaging/hd/sceneIndexPlugin.h"
#include "pxr/imaging/hd/sceneIndexPluginRegistry.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hdsi/implicitSurfaceSceneIndex.h"
#include "pxr/imaging/hdsi/lightLinkingSceneIndex.h"
#include "pxr/imaging/hdsi/velocityMotionResolvingSceneIndex.h"

#include <atomic>

PXR_NAMESPACE_OPEN_SCOPE

class HdPunkRay_ImplicitSurfaceSceneIndexPlugin : public HdSceneIndexPlugin {
public:
    HdPunkRay_ImplicitSurfaceSceneIndexPlugin() = default;

protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(const HdSceneIndexBaseRefPtr &inputScene,
                                             const HdContainerDataSourceHandle &) override
    {
        HdDataSourceBaseHandle const toMesh =
            HdRetainedTypedSampledDataSource<TfToken>::New(
                HdsiImplicitSurfaceSceneIndexTokens->toMesh);
        HdContainerDataSourceHandle const args = HdRetainedContainerDataSource::New(
            HdPrimTypeTokens->cube, toMesh, HdPrimTypeTokens->plane, toMesh);
        return HdsiImplicitSurfaceSceneIndex::New(inputScene, args);
    }
};

// Light linking: resolves the lights' lightLink/shadowLink collections into
// category ids on the lights and categories on the geometry (as hdPrman does).
class HdPunkRay_LightLinkingSceneIndexPlugin : public HdSceneIndexPlugin {
public:
    HdPunkRay_LightLinkingSceneIndexPlugin() = default;

protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(const HdSceneIndexBaseRefPtr &inputScene,
                                             const HdContainerDataSourceHandle &) override
    {
        return HdsiLightLinkingSceneIndex::New(inputScene, nullptr);
    }
};

// The host's frame rate (Houdini's setting houdini:fps; 0: it didn't say).
static std::atomic<double> _hostFps{0.0};
void HdPunkRay_SetHostFps(double fps) { _hostFps = fps; }

// husk leaves the scene's timeCodesPerSecond at 24 whatever the stage's is, and gives the
// real one as a setting only: put it into the scene globals, where velocities look for it.
TF_DECLARE_REF_PTRS(HdPunkRay_FrameRateSceneIndex);
class HdPunkRay_FrameRateSceneIndex : public HdSingleInputFilteringSceneIndexBase {
public:
    static HdPunkRay_FrameRateSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr &input)
    {
        return TfCreateRefPtr(new HdPunkRay_FrameRateSceneIndex(input));
    }
    HdSceneIndexPrim GetPrim(const SdfPath &path) const override
    {
        HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
        const double fps = _hostFps;
        if (fps > 0 && path == HdSceneGlobalsSchema::GetDefaultPrimPath())
            prim.dataSource = HdOverlayContainerDataSource::OverlayedContainerDataSources(
                HdRetainedContainerDataSource::New(
                    HdSceneGlobalsSchema::GetSchemaToken(),
                    HdRetainedContainerDataSource::New(
                        HdSceneGlobalsSchemaTokens->timeCodesPerSecond,
                        HdRetainedTypedSampledDataSource<double>::New(fps))),
                prim.dataSource);
        return prim;
    }
    SdfPathVector GetChildPrimPaths(const SdfPath &path) const override
    {
        return _GetInputSceneIndex()->GetChildPrimPaths(path);
    }

protected:
    explicit HdPunkRay_FrameRateSceneIndex(const HdSceneIndexBaseRefPtr &input)
        : HdSingleInputFilteringSceneIndexBase(input) {}
    void _PrimsAdded(const HdSceneIndexBase &,
                     const HdSceneIndexObserver::AddedPrimEntries &entries) override
    {
        _SendPrimsAdded(entries);
    }
    void _PrimsRemoved(const HdSceneIndexBase &,
                       const HdSceneIndexObserver::RemovedPrimEntries &entries) override
    {
        _SendPrimsRemoved(entries);
    }
    void _PrimsDirtied(const HdSceneIndexBase &,
                       const HdSceneIndexObserver::DirtiedPrimEntries &entries) override
    {
        _SendPrimsDirtied(entries);
    }
};

// Velocity motion blur: resolves points velocities/accelerations (and point
// instancer velocities) into time samples, using the stage's
// timeCodesPerSecond, so the usual deformation and instance blur applies to
// meshes whose point count changes every frame (simulations). As hdPrman.
class HdPunkRay_VelocityMotionSceneIndexPlugin : public HdSceneIndexPlugin {
public:
    HdPunkRay_VelocityMotionSceneIndexPlugin() = default;

protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(const HdSceneIndexBaseRefPtr &inputScene,
                                             const HdContainerDataSourceHandle &) override
    {
        return HdsiVelocityMotionResolvingSceneIndex::New(
            HdPunkRay_FrameRateSceneIndex::New(inputScene), nullptr);
    }
};

TF_REGISTRY_FUNCTION(TfType)
{
    HdSceneIndexPluginRegistry::Define<HdPunkRay_VelocityMotionSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<HdPunkRay_ImplicitSurfaceSceneIndexPlugin>();
    HdSceneIndexPluginRegistry::Define<HdPunkRay_LightLinkingSceneIndexPlugin>();
}

TF_REGISTRY_FUNCTION(HdSceneIndexPlugin)
{
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        "pbrt", TfToken("HdPunkRay_ImplicitSurfaceSceneIndexPlugin"), nullptr, 0,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        "pbrt", TfToken("HdPunkRay_VelocityMotionSceneIndexPlugin"), nullptr, 2,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    // After procedurals that might create lights (hdPrman uses phase 4 too).
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        "pbrt", TfToken("HdPunkRay_LightLinkingSceneIndexPlugin"), nullptr, 4,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);
}

PXR_NAMESPACE_CLOSE_SCOPE
