#!/usr/bin/env python3
"""P4 trial: adaptive against uniform sampling at equal render time, without a renderer change.

  adaptive_trial.py render  DIR...   # GPU passes, two references, CPU pixel times
  adaptive_trial.py analyse DIR...   # needs numpy, scipy and oidnDenoise (OIDN=folder)

Each DIR holds a text scene exported by the delegate (PUNKRAY_SCENE_API=0 PUNKRAY_KEEP_TMP=1
PUNKRAY_TMPDIR=DIR), as DIR/*/scene_1.pbrt; results go to DIR/out. `render` runs 64 independent
16-spp GPU passes at half resolution; `analyse` picks a number of passes per pixel and averages
those. Close Houdini and run nothing else meanwhile: the pixel times need a quiet machine.

Rule: a pixel stops when sigma / (n sqrt(Y) sqrt(cost)) falls below a threshold, which minimises
the total error for the time spent. "own samples": each half of the passes stops by its own noise,
which darkens the image (pixels that haven't met a bright path yet stop early). "other half": each
half stops by the noise of the other one, so the stop doesn't depend on the values averaged.
Error = mean of (image - ref1)(image - ref2) in display space: the references' noise cancels.
"""
import glob, os, re, subprocess, sys, tempfile
B = os.path.expanduser(os.environ.get('PBRT_BUILD', '~/dev/pbrt_hydra/build'))
OIDN = os.path.expanduser(os.environ.get('OIDN', '~/dev/pbrt_hydra/src/oidn-2.5.1.x86_64.linux'))
K, N, MIN = 64, 16, 2     # passes rendered; mean passes per pixel (16 = 256 spp); minimum per half


def film(src, extra):
    out = []
    for l in src.split('\n'):
        if l.startswith('Film "rgb"'):
            l = re.sub(r'("integer [xy]resolution" )(\d+)', lambda m: m[1] + str(int(m[2]) // 2), l)
            l = re.sub(r' "bool (punkray\w+|savefp16)" (true|false)', '', l)
            l = re.sub(r' "string (punkray\w+)" (\[[^\]]*\]|"[^"]*")', '', l)
            l += ' "bool savefp16" false ' + extra
        out.append(l)
    return '\n'.join(out)


def render(d):
    f = os.path.abspath(sorted(glob.glob(d + '/*/scene_1.pbrt'))[-1]); w = os.path.dirname(f)
    o = os.path.abspath(d) + '/out/'; os.makedirs(o, exist_ok=True); src = open(f).read()
    g, c, ck = w + '/g.pbrt', w + '/c.pbrt', o + 'time.ck'
    open(g, 'w').write(film(src, '"bool punkraydenoiseaux" true'))
    open(c, 'w').write(film(src, '"string punkrayaovs" ["punkray:variance" "punkray:time"] '
                                 '"string punkraycheckpoint" "%s"' % ck))
    env = dict(os.environ, PUNKRAY_DUMP_AOVS='1')

    def run(out, *a):
        if not os.path.exists(out):
            subprocess.run([*a], cwd=w, env=env, check=True, stdout=subprocess.DEVNULL)
    run(ck, B + '/pbrt/punkray', '--quiet', '--spp', '32', '--outfile', o + 'cpu.pfm', c)
    for name, spp, seed in [('b%02d' % b, 16, 100 + b) for b in range(K)] + [
            ('ref', 2048, 9999), ('ref2', 2048, 777777)]:
        p = o + name + '.pfm'
        run(p, B + '/pbrt-hip/punkray-hip', '--gpu', '--quiet', '--spp', str(spp), '--seed',
            str(seed), '--outfile', p, g)
    for x in glob.glob(o + '*.ids.pfm') + glob.glob(o + '*.za.pfm'):
        os.remove(x)


def analyse(d):
    import numpy as np
    from scipy.ndimage import maximum_filter, uniform_filter

    def rd(p):
        with open(p, 'rb') as f:
            f.readline(); w, h = map(int, f.readline().split()); f.readline()
            return np.frombuffer(f.read(), '<f4').reshape(h, w, 3)

    def wr(p, a):
        with open(p, 'wb') as f:
            f.write(b'PF\n%d %d\n-1.0\n' % (a.shape[1], a.shape[0])); f.write(a.astype('<f4').tobytes())

    def denoise(c, al, no):
        with tempfile.TemporaryDirectory() as t:
            for n, a in (('c', c), ('a', al), ('n', no)):
                wr('%s/%s.pfm' % (t, n), a)
            subprocess.run([OIDN + '/bin/oidnDenoise', '-d', 'cpu', '--hdr', t + '/c.pfm', '--alb',
                            t + '/a.pfm', '--nrm', t + '/n.pfm', '-o', t + '/o.pfm'], check=True,
                           stdout=subprocess.DEVNULL, env=dict(os.environ, LD_LIBRARY_PATH=OIDN + '/lib'))
            return rd(t + '/o.pfm')
    o = d + '/out/'; r1, r2 = rd(o + 'ref.pfm'), rd(o + 'ref2.pfm'); H, W, _ = r1.shape
    files = [o + 'b%02d.pfm' % b for b in range(K)]
    x, al, no = (np.stack([rd(p + e) for p in files]) for e in ('', '.albedo.pfm', '.normal.pfm'))
    v = np.fromfile(o + 'time.ck', np.uint8)[-W * H * 16:].view(np.float32).reshape(H, W, 4)
    cost = uniform_filter(v[..., 3] / v[..., 2], 3); cost /= cost.mean(); sc = np.sqrt(uniform_filter(cost, 5))

    def disp(a):
        a = np.maximum(a, 0); return (a / (1 + a)) ** (1 / 2.2)
    d1, d2 = disp(r1), disp(r2)

    def err(a):   # RMSE, and that of the 95th-percentile 8x8 block
        a = disp(a); e = ((a - d1) * (a - d2)).mean(2)
        b = e[:H // 8 * 8, :W // 8 * 8].reshape(H // 8, 8, W // 8, 8).mean((1, 3))
        return np.sqrt(max(e.mean(), 1e-12)), np.sqrt(max(np.quantile(b, .95), 1e-12))

    def gain(e, curve):   # render time uniform sampling needs for the same error
        n = sorted(curve); return [float(np.exp(np.interp(
            -np.log(e[i]), [-np.log(curve[k][i]) for k in n], np.log(n)))) / N for i in (0, 1)]
    cs = np.cumsum(x, 0)
    U = {k: err(cs[k - 1] / k) for k in (1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64)}
    UD = {k: err(denoise(cs[k - 1] / k, al[:k].mean(0), no[:k].mean(0))) for k in (4, 8, 16, 32, 64)}
    M = K // 2; stat = []
    for h in (0, 1):
        y = (x[h::2] @ np.array([.2126, .7152, .0722], np.float32)).astype(np.float64)
        a1, a2 = np.cumsum(y, 0), np.cumsum(y * y, 0); r = np.zeros((M, H, W), np.float32)
        for m in range(2, M + 1):
            mu = a1[m - 1] / m; va = np.maximum(a2[m - 1] / m - mu * mu, 0) * m / (m - 1)
            r[m - 1] = maximum_filter(np.sqrt(uniform_filter(va, 5)) / m /
                                      np.sqrt(np.maximum(uniform_filter(mu, 5), 1e-3)), 3) / sc
        stat.append(r)

    def passes(r, t):
        ok = r[MIN - 1:] < t; f = np.argmax(ok, 0) + MIN; f[~ok.any(0)] = M; return f
    lo, hi = 1e-6, 10.
    for _ in range(40):
        t = (lo * hi) ** .5
        lo, hi = (t, hi) if sum((passes(r, t) * cost).sum() for r in stat) > N * cost.sum() else (lo, t)
    ref = (r1.mean() + r2.mean()) / 2
    for name, swap in (('own samples', 0), ('other half', 1)):
        f = [passes(stat[h ^ swap], hi) for h in (0, 1)]

        def mean(q):
            return sum(np.take_along_axis(np.cumsum(q[h::2], 0), (f[h] - 1)[None, ..., None], 0)[0] /
                       f[h][..., None] for h in (0, 1)) / 2
        a = mean(x); g = gain(err(a), U) + gain(err(denoise(a, mean(al), mean(no))), UD)
        print('%-12s %-11s as good as: average %.2fx worst areas %.2fx | denoised %.2fx %.2fx | '
              'brightness: uniform %+.2f%% adaptive %+.2f%%' % (
                  os.path.basename(d.rstrip('/')), name, *g, 100 * ((cs[N - 1] / N).mean() / ref - 1),
                  100 * (a.mean() / ref - 1)), flush=True)


if len(sys.argv) < 3 or sys.argv[1] not in ('render', 'analyse'):
    sys.exit(__doc__)
for d in sys.argv[2:]:
    (render if sys.argv[1] == 'render' else analyse)(d)
