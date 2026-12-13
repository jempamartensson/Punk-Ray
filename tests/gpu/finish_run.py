#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Ends a run_all.sh run: compares its images byte for byte with the last passed run's, then deletes
the older runs' images (3.3 GB a run), which nothing needs any more.

  finish_run.py RUN passed|failed OLD_RUN...

Kept: this run's images (the next run's baseline), and the baseline's when an image differs from it,
to look into. Nothing is deleted when this run failed or rendered nothing. Only .pfm files under an
older run's volpath/, wavefront/ and gpu/ go; logs and reports stay. A run is a folder with a
report.txt; one without a final PASS or FAIL line may still be running, and is left alone for a day.
"""
import filecmp
import os
import re
import sys
import time

BACKENDS = ('volpath', 'wavefront', 'gpu')


def images(run):
    out = {}
    for b in BACKENDS:
        for d, _, files in os.walk(os.path.join(run, b)):  # (doesn't follow links)
            for f in files:
                if f.endswith('.pfm'):
                    p = os.path.join(d, f)
                    out[os.path.relpath(p, run)] = p
    return out


def report(run):
    try:
        with open(os.path.join(run, 'report.txt')) as f:
            return f.read()
    except OSError:
        return None


def result(text):
    m = re.findall(r'^== (PASS|FAIL)\b', text, re.M)
    return m[-1] if m else None


def spp(text):
    m = re.search(r'^spp: (\d+)', text, re.M)
    return int(m.group(1)) if m else 64  # (reports before this line: the default)


run, passed = os.path.realpath(sys.argv[1]), sys.argv[2] == 'passed'
mine = images(run)
old = []
for r in {os.path.realpath(a) for a in sys.argv[3:]}:
    text = report(r) if r != run and not run.startswith(r + os.sep) else None
    if text is None:
        continue
    age = time.time() - os.path.getmtime(os.path.join(r, 'report.txt'))
    if result(text) is None and age < 86400:
        continue
    old.append((age, r, text, images(r)))
old.sort(key=lambda o: o[0])  # newest first

baseline = next((o for o in old if o[3] and result(o[2]) == 'PASS' and
                 spp(o[2]) == spp(report(run) or '')), None)
differ = []
if baseline and mine:
    _, base, _, theirs = baseline
    print('against %s:' % os.path.relpath(base, os.path.dirname(run)))
    for b in BACKENDS:
        both = [i for i in sorted(mine) if i.startswith(b + os.sep) and i in theirs]
        d = [i for i in both if not filecmp.cmp(mine[i], theirs[i], shallow=False)]
        differ += d
        print('  %s: %d of %d images identical' % (b, len(both) - len(d), len(both)))
    for i in differ:
        print('  differs: ' + i)

if not passed or not mine:
    print('old images kept (this run %s)' % ('rendered nothing' if passed else 'failed'))
    sys.exit()
if baseline is None and any(o[3] for o in old):
    # (Another sample count: not a run to compare the usual ones with.)
    print('old images kept (no passed run with these samples per pixel)')
    sys.exit()
n = size = 0
for o in old:
    if differ and o is baseline:
        print('images kept to look into: ' + o[1])
        continue
    for p in o[3].values():
        size += os.path.getsize(p)
        os.remove(p)
        n += 1
print('deleted %d images of older runs, %.1f GB' % (n, size / 1e9))
