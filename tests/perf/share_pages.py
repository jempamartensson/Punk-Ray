#!/usr/bin/env python3
"""PERFPLAN P10.5: do two render servers mapping one snapshot share pages?

Starts two `punkray --replay <snapshot>` processes on the same snapshot (CPU,
enough samples that both are rendering at once), reads /proc/<pid>/smaps of
each while both render, and reports per process: RSS, the snapshot's chunk
mappings (resident, shared with the other process), and all private memory.
Run `sync` after a bake: freshly written pages count as dirty.

  tests/perf/share_pages.py <snapshot.prapi> [--spp 256] [--pbrt build/pbrt/punkray]
"""
import argparse, os, re, subprocess, sys, tempfile, time

ROOT = os.path.expanduser('~/dev/pbrt_hydra')
ap = argparse.ArgumentParser()
ap.add_argument('snapshot')
ap.add_argument('--spp', type=int, default=256)
ap.add_argument('--pbrt', default=f'{ROOT}/build/pbrt/punkray')
ap.add_argument('--settle', type=float, default=0, help='seconds after both render')
a = ap.parse_args()
chunks = os.path.join(os.path.dirname(os.path.abspath(a.snapshot)), 'chunks')


def smaps(pid):
    """kB totals: all mappings, and the chunk files' mappings."""
    tot, chunk, cur = {}, {}, None
    with open(f'/proc/{pid}/smaps') as f:
        for line in f:
            if re.match(r'^[0-9a-f]+-[0-9a-f]+ ', line):
                parts = line.split()
                cur = parts[5] if len(parts) > 5 else ''
                continue
            m = re.match(r'^(\w+):\s+(\d+) kB', line)
            if not m:
                continue
            k, v = m.group(1), int(m.group(2))
            tot[k] = tot.get(k, 0) + v
            if cur.startswith(chunks):
                chunk[k] = chunk.get(k, 0) + v
    return tot, chunk


def rendering(log):
    try:
        return 'Punk Ray timing: commit: full build' in open(log).read()
    except OSError:
        return False


tmp = tempfile.mkdtemp(prefix='share_pages_')
procs, logs = [], []
for i in range(2):
    log = os.path.join(tmp, f'{i}.log')
    logs.append(log)
    procs.append(subprocess.Popen(
        [a.pbrt, '--replay', '--log-level', 'verbose', '--spp', str(a.spp),
         '--outfile', os.path.join(tmp, f'{i}.exr'), a.snapshot],
        stdout=open(log, 'w'), stderr=subprocess.STDOUT))
    # The second starts once the first is rendering (its pages are in).
    while not rendering(log):
        if procs[-1].poll() is not None:
            sys.exit(f'process {i} ended early; see {log}')
        time.sleep(0.05)
time.sleep(a.settle)
rows = []
for i, p in enumerate(procs):
    if p.poll() is not None:
        sys.exit(f'process {i} finished before the measurement: raise --spp')
    rows.append(smaps(p.pid))
for p in procs:
    p.kill()
    p.wait()
name = os.path.basename(a.snapshot)
print(f'\n### {name} (MB)\n')
print('| process | RSS | chunk files resident | of which shared | private (all) |')
print('|---|---|---|---|---|')
for i, (tot, ch) in enumerate(rows):
    priv = tot.get('Private_Clean', 0) + tot.get('Private_Dirty', 0)
    print(f'| {i} | {tot.get("Rss", 0) / 1024:.0f} | {ch.get("Rss", 0) / 1024:.0f} | '
          f'{(ch.get("Shared_Clean", 0) + ch.get("Shared_Dirty", 0)) / 1024:.0f} | '
          f'{priv / 1024:.0f} |')
