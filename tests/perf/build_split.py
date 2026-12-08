#!/usr/bin/env python3
"""PERFPLAN P10.0: where a world build spends its time.

Replays each captured scene API stream (capture_scenes.sh) at 1 spp with
--log-level verbose and turns the log's timestamped markers into stage times
(the time since the previous marker, labelled by the marker that ends it).

  tests/perf/build_split.py <dir with .prapi> [--modes cpu,cpu-wf,gpu] [--runs 3]

Runs one process at a time (one HIP job at a time on this machine). Prints a
Markdown table per scene and mode: median over the runs.
"""
import argparse, os, re, statistics, subprocess, sys

ROOT = os.path.expanduser('~/dev/pbrt_hydra')
ap = argparse.ArgumentParser()
ap.add_argument('dir')
ap.add_argument('--modes', default='cpu,cpu-wf,gpu')
ap.add_argument('--runs', type=int, default=3)
ap.add_argument('--only', default='', help='comma-separated scene names')
ap.add_argument('--pbrt', default=f'{ROOT}/build/pbrt/punkray')
ap.add_argument('--pbrt-hip', default=f'{ROOT}/build/pbrt-hip/punkray-hip')
a = ap.parse_args()

line_re = re.compile(r'^\[ tid \d+ @\s+([\d.]+)s (\S+) \] (.*)$')
# Markers worth a row; everything between two of them is charged to the later one.
MARKERS = [
    (r'Punk Ray timing: commit: describe', 'describe'),
    (r'Finished creating filter and film', 'film'),
    (r'Finished creating camera', 'camera'),
    (r'Punk Ray build: media made|Starting to create textures', 'media'),
    (r'Punk Ray build: textures made|Done creating textures', 'textures'),
    (r'Punk Ray build: lights made|Done creating lights', 'lights'),
    (r'Punk Ray build: materials made|Finished creating materials', 'materials'),
    (r'Punk Ray build: shapes made', 'shapes (Create)'),
    (r'Punk Ray build: primitives made', 'primitives'),
    (r'Punk Ray build: per-shape BVHs built', 'CPU BVHs'),
    (r'Finished displacing mesh', 'displacement (dicing)'),
    (r'BVH created with', 'CPU BVHs'),
    (r'Finished shapes', 'animated shapes (rest)'),
    (r'Finished instances', 'instances'),
    (r'HIPRT: ', 'HIPRT build'),
    (r'Finished top-level accelerator|Punk Ray timing: shapes: top-level BVH', 'top level'),
    (r'Punk Ray build: aggregate made', 'aggregate (rest)'),
    (r'Punk Ray build: other lights finished', 'other lights (dome)'),
    (r'Finished creating light sampler', 'light sampler'),
    (r'Punk Ray timing: commit: full build', 'commit total'),
    (r'Punk Ray timing: render', 'render 1 spp'),
]
MARKERS = [(re.compile(p), n) for p, n in MARKERS]


def run(stream, mode):
    out = os.path.join(a.dir, 'split_out.exr')
    if mode == 'gpu':
        cmd = [a.pbrt_hip, '--gpu']
    else:
        cmd = [a.pbrt] + (['--wavefront'] if mode == 'cpu-wf' else [])
    cmd += ['--replay', '--log-level', 'verbose', '--spp', '1', '--outfile', out, stream]
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
    if p.returncode:
        sys.exit(f'{" ".join(cmd)} failed:\n{p.stderr[-2000:]}')
    stages, last, start = {}, None, None
    for line in (p.stdout + p.stderr).splitlines():
        m = line_re.match(line)
        if not m:
            continue
        t, msg = float(m.group(1)), m.group(3)
        if start is None:
            start = last = t
        for rx, name in MARKERS:
            if rx.search(msg):
                if name in ('commit total', 'render 1 spp'):
                    stages[name] = float(msg.split()[-2])  # its own lap
                    if name == 'commit total' and 'world ready' not in stages:
                        stages['world ready'] = t  # since the process started
                else:
                    stages[name] = stages.get(name, 0) + t - last
                last = t
                break
    return stages


only = set(filter(None, a.only.split(',')))
for stream in sorted(f for f in os.listdir(a.dir) if f.endswith('.prapi')):
    if only and stream[:-6] not in only:
        continue
    for mode in a.modes.split(','):
        runs = [run(os.path.join(a.dir, stream), mode) for _ in range(a.runs)]
        names = [n for _, n in MARKERS if any(n in r for r in runs)] + ['world ready']
        print(f'\n### {stream[:-6]} ({mode}, median of {a.runs})\n')
        print('| stage | s |\n|---|---|')
        for n in names:
            v = statistics.median(r.get(n, 0) for r in runs)
            if v >= 0.0005 or n in ('commit total', 'render 1 spp', 'world ready'):
                print(f'| {n} | {v:.3f} |')
        sys.stdout.flush()
