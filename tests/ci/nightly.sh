#!/bin/bash
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
#
# Nightly check of this checkout on the self-hosted runner (.github/workflows/nightly.yml),
# also runnable by hand:
#
#   tests/ci/nightly.sh
#
# 1. scripts/build.sh GPU=1 into $CI_ROOT/work: pbrt-v4 at build.sh's commit plus this
#    checkout's patches/ (re-applied whenever patches/ changes), HIPRT, punkray-hip and the
#    Houdini delegate. Catches a broken build.sh or patch series, not only bad images.
# 2. tests/gpu/run_all.sh on those binaries (GPU self-test, volpath vs CPU wavefront,
#    CPU wavefront vs GPU), scenes from $WORK/scenes.txt (default ~/dev/pbrt_hydra/gpu_work).
# 3. tests/restart/camera_moves.py (persistent fast path, cpu / cpu-wf / gpu).
#
# The Typhoon suites need hython with this build's delegate and aren't run here.
# Variables: CI_ROOT (default ~/dev/pbrt_hydra/ci), J (build jobs, default 8), NIGHTWORKER (a
# helper that limits CPU, power and GPU load during quiet hours, default the one in ~/.claude when it's
# there; NIGHTWORKER= runs at full speed).
# Output: $CI_ROOT/runs/<date>-<sha>/ (summary.txt, logs). Exit status 0 when all pass.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CI_ROOT=${CI_ROOT:-$HOME/dev/pbrt_hydra/ci}
WORK=$CI_ROOT/work
J=${J:-8}
sha=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo nogit)
RUN=$CI_ROOT/runs/$(date +%Y%m%d-%H%M)-$sha
mkdir -p "$RUN" "$WORK"
summary="$RUN/summary.txt"
: > "$summary"
say() { echo "$*" | tee -a "$summary"; }
CAP="systemd-run --user --scope -q -p MemoryMax=64G -p MemorySwapMax=0"
NIGHTWORKER=${NIGHTWORKER-$HOME/.claude/skills/nightworker/scripts/nightworker.py}
[ -f "$NIGHTWORKER" ] || NIGHTWORKER=
# quiet COMMAND...: through nightworker with the memory limit. nightworker limits the job's systemd
# scope, and a scope started inside it would leave it: the limit goes on nightworker's own scope.
# shellcheck disable=SC2016  # (expanded by the inner shell)
quiet() {
  if [ -z "$NIGHTWORKER" ]; then
    $CAP "$@"
  else
    python3 "$NIGHTWORKER" run -- bash -c '
      unit=$(sed -n "s|^0::.*/||p" /proc/self/cgroup)
      case "$unit" in nightworker-*.scope) ;; *) echo "not in nightworker: $unit"; exit 1 ;; esac
      systemctl --user set-property --runtime "$unit" MemoryMax=64G MemorySwapMax=0 || exit 1
      exec "$@"' quiet "$@"
  fi
}
# Steps that use the GPU are also paused half of the time.
GPU_WRAP=${NIGHTWORKER:+python3 $NIGHTWORKER run --gpu --}
status=0
say "Punk Ray nightly, commit $sha, $(date -Iseconds)"

# 1. Bring the pbrt checkout to build.sh's commit + patches/ when patches/ changed.
pbrt_commit=$(sed -n 's/^PBRT_COMMIT=\([0-9a-f]*\).*/\1/p' "$ROOT/scripts/build.sh")
patch_sum=$(cat "$ROOT"/patches/*.patch | sha256sum | cut -c1-16)
if [ -d "$WORK/pbrt-v4/.git" ] && [ "$(cat "$WORK/patches.sum" 2>/dev/null)" != "$patch_sum" ]; then
  say "== patches changed: re-applying $(ls "$ROOT"/patches/*.patch | wc -l) patches on $pbrt_commit"
  g="git -C $WORK/pbrt-v4 -c user.name=PunkRayCI -c user.email=ci@invalid"
  { $g am --abort 2>/dev/null; $g checkout -q -f -B punkray "$pbrt_commit" && $g clean -fdq &&
    $g submodule update -q --init --recursive && $g am -q "$ROOT"/patches/*.patch; } \
    > "$RUN/patches.log" 2>&1 || { say "patches FAILED to apply (patches.log)"; exit 1; }
fi
# The runner and a run by hand use different checkouts, and CMake refuses a build folder made from
# another one: such a delegate build starts over. (The others build from $WORK.)
for b in punkray-houdini punkray-blender; do
  cache="$WORK/build/$b/CMakeCache.txt"
  [ -f "$cache" ] || continue
  src=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache")
  if [ "$(realpath -m "$src")" != "$(realpath "$ROOT")" ]; then
    say "== $b was built from $src: starting it over"
    rm -rf "${WORK:?}/build/$b"
  fi
done
say "== build.sh (GPU=1)"
if GIT_COMMITTER_NAME=PunkRayCI GIT_COMMITTER_EMAIL=ci@invalid \
   GPU=1 WORK="$WORK" PREFIX="$CI_ROOT/install" J="$J" quiet "$ROOT/scripts/build.sh" \
   > "$RUN/build.log" 2>&1; then
  echo "$patch_sum" > "$WORK/patches.sum"
  say "build OK ($(grep -c 'warning:' "$RUN/build.log") warnings)"
else
  say "build FAILED (build.log):"; tail -5 "$RUN/build.log" | tee -a "$summary"; exit 1
fi

# 2. The backend comparison on the fresh binaries (run_all.sh builds pbrt_test too).
say "== tests/gpu/run_all.sh"
CPU_BUILD="$WORK/build/pbrt" HIP_BUILD="$WORK/build/pbrt-hip" OUT="$RUN/gpu" J="$J" \
  OLD_RUNS="$CI_ROOT/runs/*/gpu" CAP="" GPU_WRAP="$GPU_WRAP" SCENE_TIMEOUT=10800 \
  quiet "$ROOT/tests/gpu/run_all.sh" > "$RUN/gpu.log" 2>&1 || status=1
grep -E "pass,|FAIL|ERROR|fill" "$RUN/gpu/report.txt" 2>/dev/null | cut -c1-160 | tee -a "$summary"

# 3. Persistent camera-only fast path.
say "== tests/restart/camera_moves.py"
PUNKRAY="$WORK/build/pbrt/punkray" PUNKRAY_HIP="$WORK/build/pbrt-hip/punkray-hip" \
  $GPU_WRAP python3 "$ROOT/tests/restart/camera_moves.py" --out "$RUN/camera_moves" > "$RUN/camera_moves.log" 2>&1 || status=1
grep -E "^(cpu|cpu-wf|gpu) " "$RUN/camera_moves.log" | tee -a "$summary"

say "== $([ $status = 0 ] && echo PASS || echo FAIL)"
exit $status
