"""Mean colour of each sphere of graphs_scene.py per mode, from graphs.sh's EXRs."""
import os, subprocess, sys
import numpy as np

IMGTOOL = os.environ.get('IMGTOOL', os.path.expanduser('~/dev/pbrt_hydra/build/pbrt-layers/punkray-imgtool'))


def pfm(path):
    with open(path, 'rb') as f:
        kind, (w, h), scale = f.readline(), map(int, f.readline().split()), float(f.readline())
        n = 3 if kind.strip() == b'PF' else 1
        return np.fromfile(f, '<f4' if scale < 0 else '>f4', w * h * n).reshape(h, w, n)[::-1]


d = sys.argv[1]
names = open(d + '/cases.txt').read().split()
im = {}
for m in ('standard', 'exact', 'albedo'):
    if os.path.exists('%s/%s.exr' % (d, m)):
        subprocess.run([IMGTOOL, 'convert', '--channels', 'R,G,B', '--outfile', '%s/%s.pfm' % (d, m), '%s/%s.exr' % (d, m)], check=True, capture_output=True)
        im[m] = pfm('%s/%s.pfm' % (d, m))
print('%-12s' % '' + ''.join('%-24s' % m for m in im) + 'exact/standard  albedo/standard (G)')
for i, n in enumerate(names):
    cx, cy = 60 + 120 * (i % 6), 60 + 120 * (i // 6)
    v = {m: a[cy - 25:cy + 25, cx - 25:cx + 25].mean((0, 1)) for m, a in im.items()}
    r = ['%.3f' % (v[m][1] / v['standard'][1]) for m in ('exact', 'albedo') if m in v and 'standard' in v]
    print('%-12s' % n + ''.join('%-24s' % ' '.join('%.3f' % x for x in v[m]) for m in im) + '          '.join(r))
