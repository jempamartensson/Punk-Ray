# hython tests/usdlux_karma/compare.py <outdir>: Punk Ray vs Karma per scene.
import math, os, sys
import numpy as np
import OpenImageIO as oiio

out = sys.argv[1]


def read(p):
    i = oiio.ImageInput.open(p)
    a = i.read_image('float')
    i.close()
    return a[..., :3]


# Camera 8 m above the floor, 18 mm lens on a 24 mm square aperture: the frame
# spans 8 * 24 / 18 = 10.67 m; pixel (i, j) -> floor (x, z).
def radius_map(n):
    half = 8 * 24 / 18 / 2
    c = (np.arange(n) + 0.5) / n * 2 * half - half
    x, z = np.meshgrid(c, c)
    return np.hypot(x, z)


print('%-12s %8s %8s %6s   ring ratios (Punk Ray / Karma), r in m' % ('scene', 'Karma', 'PunkRay', 'ratio'))
for n in sorted(os.listdir(os.path.join(out, 'karma'))):
    if not n.endswith('.exr'):
        continue
    s = n[:-4]
    kc = read(os.path.join(out, 'karma', n))
    pc = read(os.path.join(out, 'punkray', n))
    k, p = kc.mean(2), pc.mean(2)
    line = '%-12s %8.4f %8.4f %6.3f' % (s, k.mean(), p.mean(), p.mean() / k.mean())
    if s.startswith('spot'):
        r = radius_map(k.shape[0])
        rings = []
        for r0, r1 in ((0, .5), (.5, 1), (1, 1.5), (1.5, 2), (2, 3), (3, 5)):
            m = (r >= r0) & (r < r1)
            if k[m].mean() > 1e-4:
                rings.append('%.1f-%.1f:%.3f' % (r0, r1, p[m].mean() / k[m].mean()))
            else:
                rings.append('%.1f-%.1f: (%.1e, %.1e)' % (r0, r1, k[m].mean(), p[m].mean()))
        line += '   ' + ' '.join(rings)
        if s == 'spot_tint':
            # Colour at the beam edge (1.5-3 m) relative to the centre, per channel.
            def tint(c):
                e = c[(r >= 1.5) & (r < 3)].mean(0); m = c[r < .5].mean(0)
                return e / m
            line += '\n%12s edge/centre rgb Karma %s Punk Ray %s' % (
                '', np.round(tint(kc), 3), np.round(tint(pc), 3))
    else:
        # Lambertian 0.5 under 1 lux normal to the light, 30 deg off the normal.
        line += '   analytic (small angle) %.4f' % (0.5 / math.pi * math.cos(math.radians(30)))
    print(line)
