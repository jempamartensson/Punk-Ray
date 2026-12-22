#!/bin/bash
# Build pbrt-v4 (with the hdPunkRay patches) and the hdPunkRay delegate.
#
#   scripts/build.sh                 # Houdini flavor only
#   BLENDER=1 scripts/build.sh       # also the Blender 5.3 flavor (see docs/BUILD_NOTES.md)
#   GPU=1 scripts/build.sh           # also punkray-hip (AMD GPUs: ROCm in $ROCM, HIPRT 3.2)
#   CUDA=1 scripts/build.sh          # also punkray-cuda (NVIDIA GPUs: CUDA 13 in $CUDA_HOME, OptiX 9.0)
#   OIDN=0 scripts/build.sh          # without OpenImageDenoise (pbrt:denoise then warns)
#   GUIDING=0 scripts/build.sh       # without Open PGL (path guiding then warns)
#
# Variables: WORK (default ./_work: pbrt source + build dirs), PREFIX (default ./install),
# HFS (default /opt/hfs22.0.508), J (parallel jobs, default 8).
# For GPU=1: ROCM (default /opt/rocm), GPU_TARGETS (default gfx1151; e.g. "gfx1100;gfx1151").
# For CUDA=1: CUDA_HOME (default /usr/local/cuda), CUDA_ARCH (e.g. sm_86; default: the GPU of the
# build machine), OPTIX (OptiX 9.0 headers; default: github.com/NVIDIA/optix-dev v9.0.0 in WORK).
# For the Blender flavor: BLENDER_LIB, USD_SOURCE (OpenUSD v26.08 source tree), TBB_INCLUDE
# (oneTBB 2022.3 include dir), PYTHON_INCLUDE (Python 3.13 headers, e.g. Houdini's),
# OSD_INCLUDE (a dir containing OpenSubdiv 3.7's opensubdiv/; default: a link to Houdini's).
#
# On a memory-tight machine run it inside a cap, e.g.
#   systemd-run --user --scope -p MemoryMax=64G -p MemorySwapMax=0 scripts/build.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=${WORK:-$ROOT/_work}
PREFIX=${PREFIX:-$ROOT/install}
HFS=${HFS:-/opt/hfs22.0.508}
J=${J:-8}
PBRT_COMMIT=20e41fd
mkdir -p "$WORK"

# 0. OpenImageDenoise 2.5.1 (Apache-2.0, prebuilt release) for pbrt:denoise
OIDN_DIR=""
if [ "${OIDN:-1}" = 1 ]; then
  OIDN_VER=2.5.1
  OIDN_SHA256=743c3e2aff8c220d5d70fe6cb970fb3d36f2702d2693c61d1d148e404cf37cd6
  OIDN_DIR="$WORK/oidn-$OIDN_VER.x86_64.linux"
  if [ ! -f "$OIDN_DIR/include/OpenImageDenoise/oidn.h" ]; then
    tgz="$WORK/oidn-$OIDN_VER.x86_64.linux.tar.gz"
    curl -fsSL -o "$tgz" \
      "https://github.com/RenderKit/oidn/releases/download/v$OIDN_VER/oidn-$OIDN_VER.x86_64.linux.tar.gz"
    echo "$OIDN_SHA256  $tgz" | sha256sum -c -
    tar xzf "$tgz" -C "$WORK"
  fi
fi

# 0b. oneTBB 2022.3.0 and Open PGL 0.7.1 (both Apache-2.0), built from source as
# static libraries with hidden symbols, for path guiding (volpath "punkrayguiding");
# 0c. Embree 4.5.0 (Apache-2.0), CPU-only and static, for Accelerator "embree"
# (PERFPLAN P3). Open PGL carries a copy of Embree's system code, so Embree's own
# namespace is renamed (-Dembree=punkray_embree). GUIDING=0 / EMBREE=0 skip them.
fetch() {  # url file sha256
  [ -f "$WORK/$2" ] || curl -fsSL -o "$WORK/$2" "$1"
  echo "$3  $WORK/$2" | sha256sum -c -
  tar xzf "$WORK/$2" -C "$WORK"
}
TBB_PREFIX="$WORK/openpgl-static"
if [ "${GUIDING:-1}" = 1 ] || [ "${EMBREE:-1}" = 1 ]; then
  if [ ! -f "$TBB_PREFIX/lib/libtbb.a" ]; then
    fetch https://github.com/uxlfoundation/oneTBB/archive/refs/tags/v2022.3.0.tar.gz \
          oneTBB-2022.3.0.tar.gz 01598a46c1162c27253a0de0236f520fd8ee8166e9ebb84a4243574f88e6e50a
    cmake -G Ninja -S "$WORK/oneTBB-2022.3.0" -B "$WORK/build/tbb-static" -DCMAKE_BUILD_TYPE=Release \
          -DBUILD_SHARED_LIBS=OFF -DTBB_TEST=OFF -DTBB_EXAMPLES=OFF -DTBBMALLOC_BUILD=OFF \
          -DTBB_STRICT=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_CXX_VISIBILITY_PRESET=hidden \
          -DCMAKE_INSTALL_PREFIX="$TBB_PREFIX"
    ninja -C "$WORK/build/tbb-static" -j$J install
  fi
fi
PGL_DIR=""
if [ "${GUIDING:-1}" = 1 ]; then
  PGL_DIR="$TBB_PREFIX"
  if [ ! -f "$PGL_DIR/lib/libopenpgl.a" ]; then
    fetch https://github.com/RenderKit/openpgl/archive/refs/tags/v0.7.1.tar.gz \
          openpgl-0.7.1.tar.gz d62d24241232a526491328f341df9add274fc84ae9818470d3edb5ae6141ac63
    cmake -G Ninja -S "$WORK/openpgl-0.7.1" -B "$WORK/build/openpgl-static" -DCMAKE_BUILD_TYPE=Release \
          -DOPENPGL_BUILD_STATIC=ON -DOPENPGL_BUILD_TOOLS=OFF -DTBB_DIR="$PGL_DIR/lib/cmake/TBB" \
          -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_CXX_VISIBILITY_PRESET=hidden \
          -DCMAKE_INSTALL_PREFIX="$PGL_DIR"
    ninja -C "$WORK/build/openpgl-static" -j$J install
  fi
fi
EMBREE_DIR=""
if [ "${EMBREE:-1}" = 1 ]; then
  EMBREE_DIR="$WORK/embree-cpu"
  if [ ! -f "$EMBREE_DIR/lib/libembree4.a" ]; then
    fetch https://github.com/RenderKit/embree/archive/refs/tags/v4.5.0.tar.gz \
          embree-4.5.0.tar.gz 6692fdf2b55831ac58732459443336d709974051d7ec642b3e1fcf06271b5eea
    cmake -G Ninja -S "$WORK/embree-4.5.0" -B "$WORK/build/embree" -DCMAKE_BUILD_TYPE=Release \
          -DEMBREE_STATIC_LIB=ON -DEMBREE_ISPC_SUPPORT=OFF -DEMBREE_TUTORIALS=OFF \
          -DEMBREE_SYCL_SUPPORT=OFF -DEMBREE_TASKING_SYSTEM=TBB -DEMBREE_TBB_ROOT="$TBB_PREFIX" \
          -DTBB_DIR="$TBB_PREFIX/lib/cmake/TBB" -DEMBREE_MAX_ISA=AVX512 \
          -DEMBREE_GEOMETRY_SUBDIVISION=OFF -DEMBREE_GEOMETRY_GRID=OFF -DEMBREE_RAY_MASK=ON \
          -DEMBREE_FILTER_FUNCTION=ON -DEMBREE_BACKFACE_CULLING=OFF \
          -DEMBREE_IGNORE_CMAKE_CXX_FLAGS=OFF -DCMAKE_CXX_FLAGS="-Dembree=punkray_embree" \
          -DCMAKE_C_FLAGS="-Dembree=punkray_embree" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
          -DCMAKE_INSTALL_PREFIX="$EMBREE_DIR"
    ninja -C "$WORK/build/embree" -j$J install
  fi
fi

# 1. pbrt-v4 at a known commit + patches (parent-PID watchdog, depth, id and alpha channels, deformation and N-key motion blur)
if [ ! -d "$WORK/pbrt-v4/.git" ]; then
  git clone --recursive https://github.com/mmp/pbrt-v4.git "$WORK/pbrt-v4"
  git -C "$WORK/pbrt-v4" checkout -B punkray $PBRT_COMMIT
  git -C "$WORK/pbrt-v4" submodule update --init --recursive
  git -C "$WORK/pbrt-v4" am "$ROOT"/patches/*.patch
fi
cmake -G Ninja -S "$WORK/pbrt-v4" -B "$WORK/build/pbrt" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DPBRT_BUILD_NATIVE_EXECUTABLE=ON \
      -DPBRT_OIDN_PATH="$OIDN_DIR" -DPBRT_OPENPGL_PATH="$PGL_DIR" \
      -DPBRT_EMBREE_PATH="$EMBREE_DIR"
ninja -C "$WORK/build/pbrt" -j$J pbrt_exe imgtool punkray_inproc

# 2. hdPunkRay for Houdini 22
cmake -G Ninja -S "$ROOT" -B "$WORK/build/punkray-houdini" -DPUNKRAY_FLAVOR=houdini \
      -DHFS="$HFS" -DPBRT_SOURCE="$WORK/pbrt-v4" -DCMAKE_INSTALL_PREFIX="$PREFIX/houdini"
ninja -C "$WORK/build/punkray-houdini" -j$J install
flavors=houdini

# 3. hdPunkRay for Blender 5.3 (optional)
if [ "${BLENDER:-0}" = 1 ]; then
  # Blender ships libosdCPU 3.7 but no headers; Houdini's are the same version.
  osd_include="$WORK/osd-include"
  mkdir -p "$osd_include"
  ln -sfn "$HFS/toolkit/include/opensubdiv" "$osd_include/opensubdiv"
  cmake -G Ninja -S "$ROOT" -B "$WORK/build/punkray-blender" -DPUNKRAY_FLAVOR=blender \
        -DBLENDER_LIB="${BLENDER_LIB:-/opt/blender-5.3.0-linux-x64/lib}" \
        -DUSD_SOURCE="$USD_SOURCE" -DUSD_GENERATED="$ROOT/third_party/usd-blender-generated" \
        -DTBB_INCLUDE="$TBB_INCLUDE" \
        -DOSD_INCLUDE="${OSD_INCLUDE:-$osd_include}" \
        -DPYTHON_INCLUDE="${PYTHON_INCLUDE:-$HFS/python/include/python3.13}" \
        -DPBRT_SOURCE="$WORK/pbrt-v4" -DCMAKE_INSTALL_PREFIX="$PREFIX/blender"
  ninja -C "$WORK/build/punkray-blender" -j$J install
  flavors="houdini blender"
fi

# Optional: punkray-hip, the HIP (AMD GPU) build with HIPRT traversal (pbrt:device gpu).
if [ "${GPU:-0}" = 1 ]; then
  ROCM=${ROCM:-/opt/rocm}
  GPU_TARGETS=${GPU_TARGETS:-gfx1151}
  HIPRT_COMMIT=0629d08  # HIPRT 3.2.0
  if [ ! -d "$WORK/hiprt/.git" ]; then
    git clone https://github.com/GPUOpen-LibrariesAndSDKs/HIPRT.git "$WORK/hiprt"
    git -C "$WORK/hiprt" checkout $HIPRT_COMMIT
  fi
  # Punk Ray's HIPRT patches (geometries saved to and loaded from memory, for
  # the scene cache's HIPRT products), once per checkout.
  if [ -z "$(git -C "$WORK/hiprt" log -1 --format=%h --grep='^Punk Ray: save and load geometries')" ]; then
    git -C "$WORK/hiprt" -c user.name=punkray -c user.email=punkray@localhost \
        am "$ROOT"/patches/hiprt/*.patch
  fi
  # BITCODE/BAKE_KERNEL off: libhiprt compiles its BVH-build kernels at run time
  # from this tree (punkray-hip points HIPRT_PATH here).
  cmake -G Ninja -S "$WORK/hiprt" -B "$WORK/build/hiprt" -DCMAKE_BUILD_TYPE=Release \
        -DHIP_PATH="$ROCM" -DBITCODE=OFF -DBAKE_KERNEL=OFF -DGENERATE_BAKE_KERNEL=OFF
  ninja -C "$WORK/build/hiprt" -j$J
  cmake -G Ninja -S "$WORK/pbrt-v4" -B "$WORK/build/pbrt-hip" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_CXX_COMPILER="$ROCM/llvm/bin/clang++" -DCMAKE_C_COMPILER="$ROCM/llvm/bin/clang" \
        -DPBRT_GPU_BACKEND=HIP -DGPU_TARGETS="$GPU_TARGETS" -DPBRT_HIPRT_PATH="$WORK/hiprt" \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DPBRT_OIDN_PATH="$OIDN_DIR"
  ninja -C "$WORK/build/pbrt-hip" -j$J pbrt_exe punkray_inproc
fi

# Optional: punkray-cuda, the CUDA (NVIDIA GPU) build with OptiX for triangles (pbrt:device gpu).
# OptiX 9.0 needs driver 570 or newer.
if [ "${CUDA:-0}" = 1 ]; then
  CUDA_HOME=${CUDA_HOME:-/usr/local/cuda}
  OPTIX=${OPTIX:-$WORK/optix-dev}
  if [ ! -f "$OPTIX/include/optix.h" ]; then
    git clone --depth 1 --branch v9.0.0 https://github.com/NVIDIA/optix-dev.git "$OPTIX"
  fi
  cuda_arch=()
  [ -n "${CUDA_ARCH:-}" ] && cuda_arch=(-DPBRT_GPU_SHADER_MODEL="$CUDA_ARCH")
  CUDACXX="$CUDA_HOME/bin/nvcc" cmake -G Ninja -S "$WORK/pbrt-v4" -B "$WORK/build/pbrt-cuda" \
        -DCMAKE_BUILD_TYPE=Release -DPBRT_GPU_BACKEND=CUDA -DPBRT_CUDA_OPTIX=ON \
        -DPBRT_OPTIX_PATH="$OPTIX" -DCUDA_TOOLKIT_ROOT_DIR="$CUDA_HOME" "${cuda_arch[@]}" \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DPBRT_OIDN_PATH="$OIDN_DIR"
  ninja -C "$WORK/build/pbrt-cuda" -j$J pbrt_exe
fi

# punkray + punkray-imgtool next to each plugin (the delegate looks there first);
# libpunkray.so (libpunkray-hip.so): pbrt in a host process (PUNKRAY_IN_PROCESS=1)
for f in $flavors; do
  ln -sfn "$WORK/build/pbrt/punkray" "$PREFIX/$f/punkray"
  ln -sfn "$WORK/build/pbrt/libpunkray.so" "$PREFIX/$f/libpunkray.so"
  [ "${GPU:-0}" = 1 ] && ln -sfn "$WORK/build/pbrt-hip/punkray-hip" "$PREFIX/$f/punkray-hip"
  [ "${GPU:-0}" = 1 ] && ln -sfn "$WORK/build/pbrt-hip/libpunkray-hip.so" "$PREFIX/$f/libpunkray-hip.so"
  [ "${CUDA:-0}" = 1 ] && ln -sfn "$WORK/build/pbrt-cuda/punkray-cuda" "$PREFIX/$f/punkray-cuda"
  ln -sfn "$WORK/build/pbrt/punkray-imgtool" "$PREFIX/$f/punkray-imgtool"
  # The VDB -> NanoVDB converter is built with the Houdini flavor; share it.
  [ "$f" = houdini ] || ln -sfn "$PREFIX/houdini/punkray_vdb2nvdb" "$PREFIX/$f/punkray_vdb2nvdb"
done
echo "built OK: $PREFIX"
