# Compares run.sh's images; exit 1 when something is wrong.
import glob, os, subprocess, sys
import numpy as np
O = sys.argv[1]; bad = 0
def pfm(p):
    with open(p, 'rb') as f:
        k = f.readline().strip(); w, h = map(int, f.readline().split()); s = float(f.readline())
        return np.frombuffer(f.read(), '<f4' if s < 0 else '>f4').reshape(h, w, 3 if k == b'PF' else 1)
def exr(p):
    tool = os.environ.get('IMGTOOL', 'punkray-imgtool'); o = p[:-4] + '.pfm'
    subprocess.run([tool, 'convert', '--channels', 'R,G,B', p, '--outfile', o], check=True, capture_output=True)
    return pfm(o)
def check(ok, what):
    global bad; bad += not ok; print(('ok    ' if ok else 'WRONG ') + what)
def d(a, b): return 'mean %+.2f%%, max %.2g' % (100 * (b.mean() / a.mean() - 1), abs(a - b).max())
for n in ('generalized_schlick_bsdf', 'dielectric_layer', 'feature_coat'):
    try:
        L = [pfm(f'{O}/{n}.live.{i}.pfm') for i in range(4)]
        on, off, de = (pfm(f'{O}/{n}.{s}.0.pfm') for s in ('on', 'off', 'default'))
    except Exception as e:
        check(False, f'{n}: {e}'); continue
    try:
        h1, h0 = (exr(f'{O}/{n}.husk{v}.exr') for v in (1, 0))
    except Exception as e:
        check(False, f'{n}: husk: {e}'); h1 = h0 = None
    same = np.array_equal
    check(same(de, on), f'{n}: default is on ({d(on, de)})')
    if n == 'feature_coat':
        check(same(on, off), f'{n}: punkraylayered not touched ({d(off, on)})')
        if h1 is not None: check(same(h1, h0), f'{n}: husk, not touched ({d(h0, h1)})')
    else:
        check(not same(on, off), f'{n}: off -> on: {d(off, on)}')
        if h1 is not None: check(not same(h1, h0), f'{n}: husk, off -> on: {d(h0, h1)}')
    for i, r in enumerate((on, off, on, off)):
        check(same(L[i], r), f'{n}: live render {i + 1} ({"off" if i % 2 else "on"}) equals a new session ({d(r, L[i])})')
print('all ok' if not bad else f'{bad} wrong'); sys.exit(bad > 0)
