#!/usr/bin/env python3
# On the VM: render the packed scenes with punkray-cuda --gpu into out/gpu/<name>.s<seed>.pfm,
# the names compare_backends.py uses, so the comparison runs at home. One line per scene.
import argparse, os, re, subprocess, time
here = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser()
ap.add_argument('--spp', type=int, default=64)
ap.add_argument('--seeds', default='2,0')  # compare_backends.py: 2 for the image, 0 for the AOVs
ap.add_argument('--filter')
ap.add_argument('--timeout', type=int, default=600)
ap.add_argument('--bvh', action='store_true', help="without OptiX, into out/bvh: pbrt's BVH alone")
ap.add_argument('--both', action='store_true', help='then once more without OptiX (first seed), for the times')
ap.add_argument('--part', action='store_true', help=argparse.SUPPRESS)
a = ap.parse_args()
if a.both:
    import sys
    args = [x for x in sys.argv if x != '--both']
    bad = subprocess.call([sys.executable] + args + ['--part'])
    bad |= subprocess.call([sys.executable] + args + ['--part', '--bvh', '--seeds', a.seeds.split(',')[0]])
    print('%d failed' % bad)  # (run.sh waits for this line)
    raise SystemExit(bad)
out = os.path.join(here, 'out/bvh' if a.bvh else 'out/gpu')
os.makedirs(out, exist_ok=True)
env = dict(os.environ, PUNKRAY_DUMP_AOVS='1')
if a.bvh:
    env['PUNKRAY_OPTIX'] = '0'
bad = 0
for line in open(os.path.join(here, 'scenes.txt')):
    p = line.split()
    if a.filter and not re.search(a.filter, p[0]):
        continue
    spp = next((int(o[4:]) for o in p[2:] if o.startswith('spp=')), a.spp)
    for seed in a.seeds.split(','):
        img = '%s/%s.s%s.pfm' % (out, p[0], seed)
        if os.path.exists(img):
            continue
        cmd = [here + '/bin/punkray-cuda', '--gpu', '--spp', str(spp), '--seed', seed,
               '--stats', '--log-level', 'verbose', '--outfile', img, p[1]]
        t = time.time()
        try:
            r = subprocess.run(cmd, cwd=os.path.dirname(p[1]), env=env, capture_output=True,
                               text=True, errors='replace', timeout=a.timeout)
            code, log = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired as e:
            code, log = 'timeout', str(e.stdout) + str(e.stderr)
        ok = code == 0 and os.path.exists(img)
        print('%-40s s%s %s %.1fs' % (p[0], seed, 'ok' if ok else 'FAILED (%s)' % code,
                                      time.time() - t), flush=True)
        # (With each kernel's time; and what OptiX got of the scene.)
        open(img + '.log', 'w').write(' '.join(cmd) + '\n' + log)
        for m in re.findall(r'OptiX: \d+ still.*|.*OptiX is not available.*', log):
            print('    ' + m, flush=True)
        if not ok:
            bad += 1
            print('    ' + '\n    '.join(log.strip().splitlines()[-4:]), flush=True)
            break
print('%s%d failed' % ('part: ' if a.part else '', bad), flush=True)
raise SystemExit(bad > 0)
