# Nightly tests on the self-hosted runner

`.github/workflows/nightly.yml` runs `tests/ci/nightly.sh` on Jens's machine (Strix Halo,
gfx1151) every night at 02:17 UTC (GitHub may start it late or skip a night), or when started by hand (Actions tab, *nightly*, *Run
workflow*). The script:

1. runs `scripts/build.sh` with `GPU=1` into `~/dev/pbrt_hydra/ci/work`: pbrt-v4 plus this
   commit's `patches/` (re-applied whenever they change), HIPRT, `punkray-hip`, the Houdini
   delegate. A broken `build.sh` or patch series fails here.
2. runs `tests/gpu/run_all.sh` on those binaries (GPU self-test, volpath vs CPU wavefront,
   CPU wavefront vs GPU) with the scenes in `~/dev/pbrt_hydra/gpu_work/scenes.txt`.
3. runs `tests/restart/camera_moves.py` (the persistent camera-only fast path).

When `~/.claude/skills/nightworker/scripts/nightworker.py` is there (or `NIGHTWORKER` names another copy),
every step runs through it: between 21:00 and 08:00 the jobs get 8 threads' worth of CPU and the
power-saver profile, and the steps that use the GPU are also paused half of the time. The check
takes about 50 minutes at full speed and several hours like this; a run that's still going at 08:00
continues at full speed. `NIGHTWORKER= tests/ci/nightly.sh` runs it without limits.

Results stay on the machine in `~/dev/pbrt_hydra/ci/runs/<date>-<commit>/`. The GitHub
log shows only `summary.txt` (pass counts, failing scene names). The Typhoon suites need
hython with the delegate and are not part of it.

## Security: the repo is public

A self-hosted runner runs whatever a workflow tells it to, as Jens's user. So:

- The workflow has no `pull_request` trigger, only `schedule` and `workflow_dispatch`.
- A fork's pull request can still *add* a workflow that targets `self-hosted`. Repo
  **Settings > Actions > General > Approval for running fork pull request workflows from
  contributors** must be **Require approval for all external contributors**. Never approve a
  fork's workflow run without reading it.
- The checkout keeps no GitHub token (`persist-credentials: false`).

## The runner

- Runner: `~/dev/pbrt_hydra/ci/runner` (actions/runner v2.338.2, SHA-256 checked against the
  release notes). It updates itself.
- Service: `~/.config/systemd/user/punkray-runner.service` (a user unit; linger is on, so it
  runs while logged out). `systemctl --user status punkray-runner`,
  `journalctl --user -u punkray-runner`.
- Register once (the token comes from repo **Settings > Actions > Runners > New
  self-hosted runner** and expires after an hour):

  ```
  cd ~/dev/pbrt_hydra/ci/runner
  ./config.sh --unattended --url https://github.com/jempamartensson/Punk-Ray \
      --token <TOKEN> --name strix-halo --labels gfx1151 --work _work
  systemctl --user enable --now punkray-runner
  ```

- Remove: `systemctl --user disable --now punkray-runner`, then
  `./config.sh remove --token <TOKEN>` (a removal token from the same page).

Never add SYCL to this job: SYCL kernels must not run on the gfx1151 iGPU (they hung the
desktop on 2026-11-29); only the SYCL CPU device is allowed.

GitHub turns off scheduled workflows after 60 days without commits to the repo; *Run
workflow* turns it back on.
