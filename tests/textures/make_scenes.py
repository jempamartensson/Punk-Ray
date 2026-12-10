#!/usr/bin/env python3
"""UDIM test data (tests/textures/run.sh): a 3x2 tile set with tile 1012 missing,
as <UDIM> PNGs and <UVTILE> PNGs, pbrt scenes reading it three ways (<UDIM>,
<UVTILE>, Houdini's %(UDIM)d) and a reference of one quad per tile."""
import sys, numpy as np, OpenImageIO as oiio

out = sys.argv[1]
N = 256
y, x = np.mgrid[0:N, 0:N] / N
tiles = {(0, 0): (1, .2, .2), (1, 0): (.2, 1, .2), (2, 0): (.2, .2, 1),
         (0, 1): (1, 1, .2), (2, 1): (.2, 1, 1)}  # (1, 1) missing
for (u, v), c in tiles.items():
    img = np.stack([c[i] * (0.5 + 0.5 * np.sin(8 * np.pi * (x + y * 0.5 + i * 0.1)))
                    for i in range(3)], -1)
    for fn in [f'col.{1001 + u + 10 * v}.png', f'col_u{u + 1}_v{v + 1}.png']:
        o = oiio.ImageOutput.create(f'{out}/{fn}')
        o.open(f'{out}/{fn}', oiio.ImageSpec(N, N, 3, oiio.UINT8))
        o.write_image((img * 255).astype(np.uint8))
        o.close()

head = '''LookAt 1.5 1 4  1.5 1 0  0 1 0
Camera "perspective" "float fov" 45
Film "rgb" "integer xresolution" 480 "integer yresolution" 320 "string filename" "x.exr"
Sampler "zsobol" "integer pixelsamples" 16
WorldBegin
LightSource "infinite" "rgb L" [1 1 1]
'''

def quad(x0, y0, x1, y1, uv):
    u0, v0, u1, v1 = uv
    return (f'Shape "bilinearmesh" "point3 P" [{x0} {y0} 0 {x1} {y0} 0 {x0} {y1} 0 {x1} {y1} 0] '
            f'"integer indices" [0 1 2 3] "point2 uv" [{u0} {v0} {u1} {v0} {u0} {v1} {u1} {v1}]\n')

for name, pat in [('udim', 'col.<UDIM>.png'), ('uvtile', 'col_<UVTILE>.png'),
                  ('houdini', 'col.%(UDIM)d.png')]:
    s = head + (f'Texture "t" "spectrum" "imagemap" "string filename" "{pat}" '
                '"float punkraydefault" [0.5 0 0.5]\n'
                'Material "diffuse" "texture reflectance" "t"\n')
    for v in range(2):
        for u in range(3):
            s += quad(u, v, u + 1, v + 1, (u, v, u + 1, v + 1))
    open(f'{out}/{name}.pbrt', 'w').write(s)
s = head
for v in range(2):
    for u in range(3):
        if (u, v) in tiles:
            s += (f'AttributeBegin\nTexture "t{u}{v}" "spectrum" "imagemap" "string filename" '
                  f'"col.{1001 + u + 10 * v}.png" "string wrap" "clamp"\n'
                  f'Material "diffuse" "texture reflectance" "t{u}{v}"\n'
                  + quad(u, v, u + 1, v + 1, (0, 0, 1, 1)) + 'AttributeEnd\n')
        else:
            s += ('AttributeBegin\nMaterial "diffuse" "rgb reflectance" [0.5 0 0.5]\n'
                  + quad(u, v, u + 1, v + 1, (0, 0, 1, 1)) + 'AttributeEnd\n')
open(f'{out}/ref.pbrt', 'w').write(s)
