// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
//
// Would pbrt take this closure? Its own compiler (pbrt/util/punkrayclosure.cpp) is built in here to answer that, so
// the rules and the limits are the renderer's. In a namespace of its own: libpunkray.so, loaded into the same process,
// has the same functions with its own limits.

#define pbrt hdPunkRayClosureCheck
#define pstd hdPunkRayClosureCheckStd
#include <pbrt/util/punkrayclosure.cpp>
#include <pbrt/util/punkraylpe.cpp>

#include <pxr/pxr.h>

#include <cstdio>
#include <cstdlib>
#include <new>

namespace hdPunkRayClosureCheck {
// What pbrt's headers call when a CHECK fails.
[[noreturn]] void LogFatal(LogLevel, const char *file, int line, const char *s)
{
    fprintf(stderr, "hdPunkRay: %s:%d: %s\n", file, line, s);
    abort();
}
}  // namespace hdPunkRayClosureCheck

namespace hdPunkRayClosureCheckStd {
namespace pmr {
memory_resource::~memory_resource() {}

memory_resource *get_default_resource() noexcept
{
    struct Heap : memory_resource {
        void *do_allocate(size_t bytes, size_t alignment) override
        {
            return ::operator new(bytes, std::align_val_t(alignment));
        }
        void do_deallocate(void *p, size_t, size_t alignment) override
        {
            ::operator delete(p, std::align_val_t(alignment));
        }
        bool do_is_equal(const memory_resource &o) const noexcept override { return this == &o; }
    };
    static Heap heap;
    return &heap;
}
}  // namespace pmr
}  // namespace hdPunkRayClosureCheckStd

PXR_NAMESPACE_OPEN_SCOPE

bool HdPunkRay_ClosureFits(const std::string &text, bool gpu, std::string *why)
{
    using namespace hdPunkRayClosureCheck;
    PunkRayClosure c;
    return c.Compile(text, gpu ? PunkRayClosureGPULimits::Inputs : PunkRayClosureCPULimits::Inputs, why, nullptr, gpu);
}

bool HdPunkRay_LpeValid(const std::string &expression, std::string *why)
{
    hdPunkRayClosureCheck::PunkRayLpeMachine m;
    return m.Compile(expression, [](const std::string &) { return 1; }, why);
}

PXR_NAMESPACE_CLOSE_SCOPE
