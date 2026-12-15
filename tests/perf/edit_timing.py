#!/usr/bin/env python3
"""PERFPLAN P9b step 0: time to the first full image after each edit, per device.

Replays the streams edit_capture.py recorded (<name>.prapi + <name>.steps) at
1 spp with --log-level verbose, after a small warm-up stream in the same
process (device start-up and HIPRT kernel loading, which the delegate's warm
spare does ahead of time). Per commit: the records before it (reading the
edit), the commit (world kept or rebuilt) and the 1-spp render; "first image"
= commit + render.

  tests/perf/edit_timing.py <dir> [--modes cpu-wf,cpu,gpu] [--runs 3] [--only a,b]
      [--warm <stream>] [--threads N] [--product-cache <dir>] [--bvh-quality q]

GPU runs use --bvh-quality fast, as the delegate does (before 2026-12-15 they
used punkray's default, quality: 3-8x slower HIPRT builds).

One process at a time (one HIP job at a time on this machine). Prints a
Markdown table per scene: median over the runs.
"""
import argparse, os, re, statistics, subprocess, sys

ROOT = os.path.expanduser('~/dev/pbrt_hydra')
ap = argparse.ArgumentParser()
ap.add_argument('dir')
ap.add_argument('--modes', default='cpu-wf,cpu,gpu')
ap.add_argument('--runs', type=int, default=3)
ap.add_argument('--only', default='')
ap.add_argument('--warm', default='')
ap.add_argument('--threads', type=int, default=0)
ap.add_argument('--product-cache', default='', help='as the delegate (on by default there)')
ap.add_argument('--bvh-quality', default='fast', help="GPU BVH builder (the delegate's: fast)")
ap.add_argument('--pbrt', default=f'{ROOT}/build/pbrt/punkray')
ap.add_argument('--pbrt-hip', default=f'{ROOT}/build/pbrt-hip/punkray-hip')
a = ap.parse_args()

line_re = re.compile(r'^\[ tid \d+ @\s+([\d.]+)s (\S+) \] (.*)$')
lap_re = re.compile(r'Punk Ray timing: (.*) ([\d.]+) s$')


def run(streams, mode):
    out = os.path.join(a.dir, 'edit_out_%s.exr')
    if mode == 'gpu':
        cmd = [a.pbrt_hip, '--gpu', '--bvh-quality', a.bvh_quality]
    else:
        cmd = [a.pbrt] + (['--wavefront'] if mode == 'cpu-wf' else [])
    if a.threads:
        cmd += ['--nthreads', str(a.threads)]
    if a.product_cache:
        cmd += ['--product-cache', a.product_cache]
    cmd += ['--replay', '--log-level', 'verbose', '--spp', '1', '--outfile', out] + streams
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=3600)
    if p.returncode:
        sys.exit(f'{" ".join(cmd)} failed:\n{p.stderr[-3000:]}')
    blocks, cur, last_end = [], None, None
    for line in (p.stdout + p.stderr).splitlines():
        m = line_re.match(line)
        if not m:
            continue
        t, msg = float(m.group(1)), m.group(3)
        lm = lap_re.search(msg)
        if not lm:
            continue
        what, sec = lm.group(1), float(lm.group(2))
        if what == 'commit: stop the render':
            start = t - sec
            cur = {'records': start - last_end if last_end is not None else 0.0,
                   'start': start, 'full': False}
        elif cur is None:
            continue
        elif what == 'commit: full build':
            cur['full'] = True
        elif what == 'render':
            cur['commit'] = t - sec - cur['start']
            cur['render'] = sec
            last_end = t
            blocks.append(cur)
            cur = None
    return blocks


only = set(filter(None, a.only.split(',')))
names = sorted(f[:-6] for f in os.listdir(a.dir)
               if f.endswith('.prapi') and os.path.exists(os.path.join(a.dir, f[:-6] + '.steps')))
for name in names:
    if only and name not in only:
        continue
    steps = open(os.path.join(a.dir, name + '.steps')).read().split('\n')
    steps = [s for s in steps if s]
    streams = ([a.warm] if a.warm else []) + [os.path.join(a.dir, name + '.prapi')]
    res = {}
    for mode in a.modes.split(','):
        runs = []
        for _ in range(a.runs):
            b = run(streams, mode)
            if a.warm:
                b = b[len(b) - len(steps):] if len(b) >= len(steps) else b
            runs.append(b)
        if any(len(r) != len(steps) for r in runs):
            print(f'{name} {mode}: {[len(r) for r in runs]} commits, {len(steps)} steps: '
                  'not matched', file=sys.stderr)
        res[mode] = runs
    modes = list(res)
    print(f'\n### {name} (median of {a.runs}; seconds; first image = commit + 1-spp render)\n')
    hdr = '| edit | ' + ' | '.join(f'{m} commit | {m} render | {m} first image' for m in modes)
    print(hdr + ' | world |')
    print('|---' * (1 + 3 * len(modes) + 1) + '|')
    for i, s in enumerate(steps):
        row = [s]
        kinds = set()
        for m in modes:
            rs = [r[i] for r in res[m] if i < len(r)]
            if not rs:
                row += ['-'] * 3
                continue
            c = statistics.median(x['commit'] for x in rs)
            r = statistics.median(x['render'] for x in rs)
            f = statistics.median(x['commit'] + x['render'] for x in rs)
            row += [f'{c:.3f}', f'{r:.3f}', f'**{f:.3f}**']
            kinds.add(f"{m}:{'rebuilt' if rs[0]['full'] else 'kept'}")
        print('| ' + ' | '.join(row) + ' | ' + ' '.join(sorted(kinds)) + ' |')
    sys.stdout.flush()
