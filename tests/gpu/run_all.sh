#!/bin/bash
# Build the CPU and HIP pbrt binaries and run the backend comparison
# (volpath vs CPU wavefront, then CPU wavefront vs punkray-hip --gpu).
# Run it after every pbrt patch that touches shared code.
#
#   tests/gpu/run_all.sh
#
# Variables (defaults for this machine):
#   ROOT       the pbrt_hydra work tree            (~/dev/pbrt_hydra)
#   CPU_BUILD  CPU pbrt build dir                  ($ROOT/build/pbrt)
#   HIP_BUILD  HIP build dir (punkray-hip)         ($ROOT/build/pbrt-hip)
#   WORK       scenes.txt and results              ($ROOT/gpu_work)
#   OUT        this run's renders and report       ($WORK/run_<date>)
#   SPP        samples per pixel                   (64)
#   J          build jobs                          (8)
#   NOBUILD=1  skip building
#   OLD_RUNS   older runs (a glob)                 ($WORK/run_*)
#   KEEP=1     leave older runs' images alone
#   CAP        prefix of the build commands        (a 64 GB memory limit)
#   GPU_WRAP   prefix of the GPU steps             (none)
#   SCENE_TIMEOUT  seconds per render              (1800)
# At the end finish_run.py compares the images with the last passed run's and, when this run passed,
# deletes the older runs' images (logs and reports stay).
# Scenes come from $WORK/scenes.txt (tests/gpu/collect_scenes.sh makes it; it
# needs Houdini's hython). Exit status: 0 when both comparisons pass.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
ROOT=${ROOT:-$HOME/dev/pbrt_hydra}
CPU_BUILD=${CPU_BUILD:-$ROOT/build/pbrt}
HIP_BUILD=${HIP_BUILD:-$ROOT/build/pbrt-hip}
WORK=${WORK:-$ROOT/gpu_work}
OUT=${OUT:-$WORK/run_$(date +%Y%m%d-%H%M)}
SPP=${SPP:-64}
J=${J:-8}
OLD_RUNS=${OLD_RUNS:-$WORK/run_*}
CAP=${CAP-systemd-run --user --scope -p MemoryMax=64G -p MemorySwapMax=0}
GPU_WRAP=${GPU_WRAP-}
SCENE_TIMEOUT=${SCENE_TIMEOUT:-1800}
mkdir -p "$OUT"
report="$OUT/report.txt"
: > "$report"
say() { echo "$*" | tee -a "$report"; }
status=0

if [ "${NOBUILD:-0}" != 1 ]; then
  say "== build"
  $CAP ninja -C "$CPU_BUILD" -j"$J" pbrt_exe > "$OUT/build_cpu.log" 2>&1 ||
    { say "CPU build FAILED (build_cpu.log)"; exit 1; }
  $CAP ninja -C "$HIP_BUILD" -j"$J" pbrt_exe pbrt_test > "$OUT/build_hip.log" 2>&1 ||
    { say "HIP build FAILED (build_hip.log)"; exit 1; }
  say "builds OK ($(grep -c 'warning:' "$OUT/build_cpu.log" "$OUT/build_hip.log" | paste -sd' '))"
fi

say "== GPU self-test"
if $GPU_WRAP "$HIP_BUILD/pbrt_test" --test-filter 'GPUBackend*' > "$OUT/selftest.log" 2>&1; then
  say "$(grep -m1 'fill' "$OUT/selftest.log")"
else
  say "GPU self-test FAILED (selftest.log)"; status=1
fi

if [ ! -s "$WORK/scenes.txt" ]; then
  say "== collect scenes"
  OUT="$WORK" "$here/collect_scenes.sh" > "$OUT/collect.log" 2>&1 ||
    { say "scene collection FAILED (collect.log)"; exit 1; }
fi
say "scenes: $(wc -l < "$WORK/scenes.txt")"
say "spp: $SPP"

# Both comparisons share $OUT, so the CPU wavefront renders are reused.
say "== volpath vs CPU wavefront"
python3 "$here/compare_backends.py" "$WORK/scenes.txt" "$OUT" --ref volpath --test wavefront \
  --pbrt "$CPU_BUILD/punkray" --spp "$SPP" --aovs --guides --timeout "$SCENE_TIMEOUT" \
  > "$OUT/wavefront.log" 2>&1
say "$(tail -1 "$OUT/wavefront.log")"
grep -E " (FAIL|ERROR) " "$OUT/wavefront.log" | cut -c1-160 | tee -a "$report"
grep -q " 0 fail, 0 error" "$OUT/wavefront.log" || status=1

say "== CPU wavefront vs GPU"
$GPU_WRAP python3 "$here/compare_backends.py" "$WORK/scenes.txt" "$OUT" --ref wavefront --test gpu \
  --pbrt "$CPU_BUILD/punkray" --pbrt-test "$HIP_BUILD/punkray-hip" --spp "$SPP" --aovs --guides \
  --aov-tol 0.002 --depth-tol 1e-3 --timeout "$SCENE_TIMEOUT" > "$OUT/gpu.log" 2>&1
say "$(tail -1 "$OUT/gpu.log")"
grep -E " (FAIL|ERROR) " "$OUT/gpu.log" | cut -c1-160 | tee -a "$report"
grep -q " 0 fail, 0 error" "$OUT/gpu.log" || status=1

if [ "${KEEP:-0}" != 1 ]; then
  say "== last run"
  # shellcheck disable=SC2086  # (a glob)
  python3 "$here/finish_run.py" "$OUT" "$([ $status = 0 ] && echo passed || echo failed)" \
    $OLD_RUNS 2>&1 | tee -a "$report"
fi

say "== $([ $status = 0 ] && echo PASS || echo FAIL) ($OUT)"
exit $status
