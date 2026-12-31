#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Filtered normal maps (CLOSUREPLAN C8, "string punkraynormalfilter" "lean") against the map read at points.

    run.py OUT [--pbrt punkray] [--mode cpu|wavefront|gpu] [--ref 16384] [--spp 16,64,256] [--cases ...]

The reference is the unfiltered map at --ref samples per pixel. For each scene and sample count: the mean error per pixel
(relative to the reference's mean), the error of the picture's brightest tenth (the highlight's energy) and the time.
"""
import argparse, os, subprocess, time
import numpy as np

ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--pbrt', default='punkray')
ap.add_argument('--mode', default='cpu', choices=['cpu', 'wavefront', 'gpu'])
ap.add_argument('--ref', type=int, default=16384)
ap.add_argument('--spp', default='16,64,256')
ap.add_argument('--cases', default='')
ap.add_argument('--threads', type=int, default=0)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)


def pfm(path):
    with open(path, 'rb') as f:
        assert f.readline().strip() == b'PF'
        w, h = map(int, f.readline().split())
        f.readline()
        return np.frombuffer(f.read(), '<f4').reshape(h, w, 3).astype(float)


def write_pfm(path, im):
    with open(path, 'wb') as f:
        f.write(b'PF\n%d %d\n-1\n' % (im.shape[1], im.shape[0]))
        f.write(im.astype('<f4').tobytes())


# A height field of smooth noise that repeats (its slopes are normally distributed), or scratches along u.
def normals(name, size, rms, fine, brushed=False):
    rng = np.random.default_rng(5)
    fy, fx = np.meshgrid(np.fft.fftfreq(size) * size, np.fft.fftfreq(size) * size, indexing='ij')
    r = np.hypot(fx * (.1 if not brushed else 1), fy) if brushed else np.hypot(fx, fy)
    band = np.exp(-.5 * ((r - size / fine) / (size / fine / 3)) ** 2)
    if brushed:
        band = np.exp(-.5 * (fx / (size / fine / 8)) ** 2) * np.exp(-.5 * ((np.abs(fy) - size / fine) / (size / fine / 3)) ** 2)
    spec = np.fft.fft2(rng.normal(size=(size, size))) * band
    sx, sy = np.fft.ifft2(1j * fx * spec).real, np.fft.ifft2(1j * fy * spec).real
    k = rms / np.sqrt(np.mean(sx ** 2 + sy ** 2) / 2)
    n = np.dstack([-sx * k, -sy * k, np.ones_like(sx)])
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    write_pfm(os.path.join(a.out, name), n * .5 + .5)


normals('bumps.pfm', 512, .15, 8)
normals('strong.pfm', 512, .4, 8)
normals('brushed.pfm', 512, .2, 8, True)

METAL = '"conductor" "spectrum eta" "metal-Al-eta" "spectrum k" "metal-Al-k" "float roughness" %s "bool remaproughness" false'
COAT = '"punkraylayered" "rgb reflectance" [.3 .05 .03] "float eta" 1.5 "float roughness" %s "bool remaproughness" false'
GLASS = '"dielectric" "float eta" 1.5 "float roughness" %s "bool remaproughness" false'
SUN = 'LightSource "distant" "blackbody L" 5500 "float scale" 700 "point3 from" [-.3 1 1.2] "point3 to" [0 0 0] "float punkrayangle" 3\n'
# (With an angle, a distant light's scale is its radiance: this is an irradiance of about 1.5.)
SKY = 'LightSource "infinite" "rgb L" [.15 .2 .3]\n'
PLANE = '''Shape "bilinearmesh" "point3 P" [-60 0 2 60 0 2 -60 0 -200 60 0 -200] "point2 uv" [0 0 %(u)g 0 0 %(v)g %(u)g %(v)g]
'''


# name: (map, material, camera and shapes)
def plane(uv):
    return 'LookAt 0 1.2 3  0 .3 -3  0 1 0\n', PLANE % {'u': 122 * uv, 'v': 202 * uv}


def floor(uv):  # seen from 45 degrees, bumps smaller than a pixel
    return 'LookAt 0 40 -60  0 0 -100  0 1 0\n', PLANE % {'u': 122 * uv, 'v': 202 * uv}


def sphere(dist):
    return 'LookAt 0 0 %g  0 0 0  0 1 0\n' % dist, 'Shape "sphere" "float radius" 1\n'


CASES = {
    'floor_metal': ('bumps.pfm', METAL % .1, *floor(.5)),
    'floor_smooth': ('bumps.pfm', METAL % .02, *floor(.5)),
    'floor_coat': ('bumps.pfm', COAT % .05, *floor(.5)),
    'floor_strong': ('strong.pfm', METAL % .1, *floor(.5)),
    'floor_brushed': ('brushed.pfm', METAL % .1, *floor(.5)),
    'plane_metal': ('bumps.pfm', METAL % .1, *plane(.5)),
    'plane_smooth': ('bumps.pfm', METAL % .02, *plane(.5)),
    'plane_coat': ('bumps.pfm', COAT % .05, *plane(.5)),
    'plane_strong': ('strong.pfm', METAL % .1, *plane(.5)),
    'plane_brushed': ('brushed.pfm', METAL % .1, *plane(.5)),
    'sphere_near': ('bumps.pfm', METAL % .1, *sphere(6)),
    'sphere_far': ('bumps.pfm', METAL % .1, *sphere(40)),
    'sphere_glass': ('bumps.pfm', GLASS % .05, *sphere(40)),
    'mirrored': ('bumps.pfm', METAL % .1, None, None),
}


def scene(name, filt, spp):
    image, mat, cam, shape = CASES[name]
    fov = 40
    mirror = ''
    if cam is None:  # the plane seen in a mirror
        cam, shape = plane(.5)
        cam = 'LookAt 0 1.2 3  0 1.2 4  0 1 0\n'
        mirror = ('AttributeBegin\nMaterial "conductor" "rgb reflectance" [.95 .95 .95] "float roughness" 0\n'
                  'Shape "bilinearmesh" "point3 P" [-6 -2 6 6 -2 6 -6 6 7 6 6 7]\nAttributeEnd\n')
    elif name.startswith('sphere'):
        fov = 2 * np.degrees(np.arctan(1.15 / float(cam.split()[3])))
    f = '"string punkraynormalfilter" "lean"' if filt else ''
    text = f'''{cam}Camera "perspective" "float fov" {fov}
Sampler "zsobol" "integer pixelsamples" {spp}
Integrator "volpath" "integer maxdepth" 3
Film "rgb" "integer xresolution" 160 "integer yresolution" 120 "string filename" "x.pfm"
WorldBegin
{SUN}{SKY}{mirror}Texture "n" "float" "imagemap" "string filename" "{image}" "string encoding" "linear" "string filter" "bilinear" "float uscale" 4 "float vscale" 4
Material {mat} "texture punkraynormalmap" "n" {f}
{shape}'''
    path = os.path.join(a.out, f'{name}_{"lean" if filt else "none"}_{spp}.pbrt')
    open(path, 'w').write(text)
    return path


FLAGS = {'cpu': [], 'wavefront': ['--wavefront'], 'gpu': ['--gpu']}[a.mode] + (['--nthreads', str(a.threads)] if a.threads else [])


def render(name, filt, spp):
    tag = f'{name}_{a.mode}_{"lean" if filt else "none"}_{spp}.pfm'
    out = os.path.join(a.out, tag)
    if not (os.path.exists(out) and spp == a.ref and not filt):
        t = time.time()
        r = subprocess.run([a.pbrt, *FLAGS, '--quiet', '--outfile', tag, os.path.basename(scene(name, filt, spp))], cwd=a.out,
                           capture_output=True, text=True)
        if r.returncode or not os.path.exists(out):
            raise SystemExit(f'{tag} failed:\n{r.stdout[-1500:]}{r.stderr[-1500:]}')
        return pfm(out), time.time() - t
    return pfm(out), 0


def errors(im, ref, name):
    if name.startswith('sphere'):  # the object alone (the sphere without its last pixels)
        y, x = np.mgrid[:ref.shape[0], :ref.shape[1]]
        on = np.hypot(x + .5 - ref.shape[1] / 2, y + .5 - ref.shape[0] / 2) < .5 * ref.shape[0] / 1.15 - 2
    else:  # (row 0 is the picture's lowest; the horizon is a little over halfway up)
        on = np.zeros(ref.shape[:2], bool)
        on[:(ref.shape[0] if name.startswith('floor') else 80)] = True
    im, ref = im[on], ref[on]
    lum = ref.mean(axis=1)
    top = lum >= np.quantile(lum, .9)
    # (A pixel's own noise at --ref is far below these.)
    return np.abs(im - ref).mean() / ref.mean(), im[top].mean() / ref[top].mean() - 1, im.mean() / ref.mean() - 1


print(f'{"scene":14} {"spp":>5} {"filter":>9} {"error":>8} {"highlight":>10} {"mean":>8} {"time":>6}')
for name in (a.cases.split(',') if a.cases else CASES):
    ref, _ = render(name, False, a.ref)
    for spp in map(int, a.spp.split(',')):
        for filt in (False, True):
            im, t = render(name, filt, spp)
            e = errors(im, ref, name)
            print(f'{name:14} {spp:5} {"lean" if filt else "none":>9} {100*e[0]:7.2f}% {100*e[1]:+9.2f}% {100*e[2]:+7.2f}% {t:5.1f}s', flush=True)
