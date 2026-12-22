# punkray-cuda on a Colab T4

Compile here (no NVIDIA card needed), render on the T4, compare here.

    colab usage                                   # once: opens Google's sign-in
    tests/colab/pack.py small.tar.gz --bin ~/dev/pbrt_hydra/build/pbrt-optix/punkray-cuda \
        --filter '^(?!mat_|moorelane|pyro)'
    tests/colab/run.sh small.tar.gz OUT           # starts and stops the VM
    python3 tests/gpu/compare_backends.py ~/dev/pbrt_hydra/gpu_work/scenes.txt OUT --aovs \
        --ref wavefront --test gpu --pbrt ~/dev/pbrt_hydra/build/pbrt/punkray \
        --filter '^(?!mat_|moorelane|pyro)'       # renders the CPU references

Build (CUDA 13.0.3 from NVIDIA's redist tarballs in `src/cuda-13.0.3`, the version on Colab):

    CUDACXX=$C/bin/nvcc cmake -G Ninja -S src/pbrt-cuda -B build/pbrt-optix \
        -DCMAKE_BUILD_TYPE=Release -DPBRT_BUILD_NATIVE_EXECUTABLE=OFF -DPBRT_GPU_BACKEND=CUDA \
        -DPBRT_CUDA_OPTIX=ON -DPBRT_OPTIX_PATH=$O -DPBRT_GPU_SHADER_MODEL=sm_75 -DCUDA_TOOLKIT_ROOT_DIR=$C

`$O` is a checkout of github.com/NVIDIA/optix-dev, tag v9.0.0 (Colab's driver 580 has no newer
OptiX; the headers are NVIDIA's: don't put them in this repo). OptiX finds the triangles, pbrt
makes the hits (`gpu/punkrayoptix.h`). `PUNKRAY_OPTIX=0`, or `render.py --bvh`, renders with
pbrt's own BVH alone, to compare; `PBRT_CUDA_OPTIX=OFF` builds without OptiX. Each render's log,
with the time of every kernel, is next to its image.
`PBRT_BUILD_NATIVE_EXECUTABLE=OFF`: Colab's CPU is not this machine's.
