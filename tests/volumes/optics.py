#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""Volume physics worked out without a renderer (CLOSUREPLAN 2b.7, V0): what tests/volumes/run.py holds the renders against.

    slab()        light reflected and let through by a scattering slab (doubling), any Henyey-Greenstein g
    halfspace()   the same for an endless depth, isotropic (Chandrasekhar's H function)
    planck()      black body radiance
    water_n(), water_a()   water's refractive index and absorption
    mie(), droplets()      what one sphere, or a spread of sizes, scatters where
    rainbow()     Descartes' angles of the bows
Run as a program it checks itself against published values and the methods against each other."""
import os
import numpy as np


def slab(tau, albedo, g, mu, n=32, moments=None):
    """R, T for a camera ray at cosine mu, light of radiance 1 from the whole half-space on its own side (R) or the other (T;
    with what passes unscattered). By reciprocity also the share of a beam at mu that comes back or gets through."""
    x, w = np.polynomial.legendre.leggauss(n); m = np.append((x + 1) / 2, mu); w = np.append(w / 2, 0.)
    P = np.polynomial.legendre.legvander(m, 2 * n - 1); l = np.arange(2 * n); c = (2 * l + 1) * (float(g) ** l if moments is None else np.asarray(moments)[:2 * n])
    same, back = (P * c) @ P.T, (P * c * (-1.) ** l) @ P.T
    k = max(0, int(np.ceil(np.log2(tau / 1e-8)))); d = tau / 2 ** k; s = albedo * d / 2 / m[:, None] * w
    R, T, I = s * back, s * same + np.diag(np.exp(-d / m)), np.eye(n + 1)
    for _ in range(k):
        A = np.linalg.inv(I - R @ R); R, T = R + T @ A @ R @ T, T @ A @ T
    return R.sum(1)[-1], T.sum(1)[-1]


def H(mu, albedo, n=64):
    x, w = np.polynomial.legendre.leggauss(n); x, w = (x + 1) / 2, w / 2; h = np.ones(n); s = np.sqrt(1 - albedo)
    for _ in range(10000):
        new = 1 / (s + albedo / 2 * (w * x * h / (x[:, None] + x)).sum(1))
        if abs(new - h).max() < 1e-13: break
        h = np.sqrt(h * new)  # (plain steps swing back and forth when nothing is absorbed)
    return 1 / (s + albedo / 2 * (w * x * h / (mu + x)).sum())


def halfspace(albedo, mu): return 1 - np.sqrt(1 - albedo) * H(mu, albedo)


def planck(nm, T):  # W / (m2 sr m)
    l = np.asarray(nm, float) * 1e-9; h, c, k = 6.62607015e-34, 299792458., 1.380649e-23
    return 2 * h * c * c / l ** 5 / np.expm1(h * c / (l * k * T))


def water_n(nm):  # against vacuum; Daimon and Masumura 2007, 20 C
    s = (np.asarray(nm, float) / 1000) ** 2
    return np.sqrt(1 + sum(a * s / (s - b) for a, b in ((5.684027565e-1, 5.101829712e-3), (1.726177391e-1, 1.821153936e-2),
                                                        (2.086189578e-2, 2.620722293e-2), (1.130748688e-1, 1.069792721e1))))


# What natural water holds, per metre: absorption, scattering (sea water's molecules with it). Jerlov's types from M. G. Solonenko and
# C. D. Mobley, Appl. Opt. 54, 5392 (2015): the difference to type I in their tables, plus type I's own constituents; algae: Bricaud 1998
TYPES = {t: (np.array(a), *c) for t, a, c in (
    ('I', [.018, .062, .334], (.010, 2e-4, 8e-5, 2.34, .018)), ('IB', [.0235, .0623, .334], (.037, .083, .03, 1.49, .022)), ('III', [.0388, .0646, .336], (.177, .006, 1.1, .95, .024)),
    ('5C', [.297, .117, np.nan], (3.95, .022, 1.5, 1.89, .022)), ('9C', [.943, .348, .456], (9.1, .016, 3.54, 4.32, .015)))}
ALGAE = np.array([[440, .0520, .6350], [450, .0479, .6151], [460, .0446, .6124], [540, .0137, .8218], [550, .0118, .8385], [560, .01, .8413], [630, .0093, .8455], [640, .0097, .8374], [650, .0103, .8142]]).T
def water_body(nm, type='', chlorophyll=0., dissolved=0., sediment=0.):
    algae = lambda c, l: np.interp(l, *ALGAE[:2]) * c ** np.interp(l, ALGAE[0], ALGAE[2]) if c else 0.
    held = lambda t, l: algae(TYPES[t][1], l) + TYPES[t][4] * .06 * TYPES[t][1] ** .65 * np.exp(-TYPES[t][5] * (l - 440))
    a = water_a(nm) + algae(chlorophyll, nm) + dissolved * np.exp(-.014 * (nm - 440)) + .031 * sediment * np.exp(-.0123 * (nm - 443)); b = 5.826e-3 * (400 / nm) ** 4.322 + .51 * sediment
    if type:  # (below 575 nm the table at the band's middle, with the constituents' slope around it)
        i = int(np.argmin(np.abs(np.array([450, 550, 640]) - np.mean(nm)))); mid = (450, 550, 640)[i]
        a = a + held(type, nm) + (TYPES[type][0][i] - TYPES['I'][0][i] + held('I', mid) - held(type, mid) if i < 2 else 0)
        b = b + 1.513 * TYPES[type][3] * (400 / nm) ** 1.7 + .3411 * TYPES[type][2] * (400 / nm) ** .3
    if chlorophyll: b = b + .416 * chlorophyll ** .766 * (nm / 550) ** (.5 * (np.log10(chlorophyll) - .3) if chlorophyll < 2 else 0)
    return a, b
WATER = np.loadtxt(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'water.csv'), delimiter=',')
def water_a(nm): return np.interp(nm, *WATER.T)  # per metre


def mie(m, x, mu):
    """Efficiencies Qext, Qsca, the mean cosine g and the phase function at cosines mu (unpolarised, 1 over the sphere) of a
    sphere with index m (against what surrounds it; absorbing: positive imaginary part) and size x = 2 pi r / wavelength."""
    N = int(x + 4.05 * x ** (1 / 3) + 2) + 1; n = np.arange(1, N + 1); z = m * x
    top = int(max(N, abs(z))) + 16 + int(abs(z) ** .5); D = np.zeros(top + 1, complex)
    for i in range(top, 0, -1): D[i - 1] = i / z - 1 / (D[i] + i / z)
    D = D[1:N + 1]
    r = np.zeros(top + 2)  # psi_n / psi_n-1 downwards (upwards it is unstable past n = x), chi upwards
    for i in range(top, 0, -1): r[i] = 1 / ((2 * i + 1) / x - r[i + 1])
    psi = np.empty(N + 1); chi = np.empty(N + 1); psi[0], chi[0] = np.sin(x), np.cos(x); c0 = -np.sin(x)
    chi[1] = chi[0] / x - c0
    up = int(min(N, x))  # (the ratio form loses digits near zeros of psi, so upwards while that is stable)
    p0 = np.cos(x)
    for i in range(1, N + 1):
        psi[i] = ((2 * i - 1) / x * psi[i - 1] - (psi[i - 2] if i > 1 else p0)) if i <= up else psi[i - 1] * r[i]
        if i > 1: chi[i] = (2 * i - 1) / x * chi[i - 1] - chi[i - 2]
    xi = psi - 1j * chi; ta, tb = D / m + n / x, m * D + n / x
    a = (ta * psi[1:] - psi[:-1]) / (ta * xi[1:] - xi[:-1]); b = (tb * psi[1:] - psi[:-1]) / (tb * xi[1:] - xi[:-1])
    qe = 2 / x ** 2 * ((2 * n + 1) * (a + b).real).sum(); qs = 2 / x ** 2 * ((2 * n + 1) * (abs(a) ** 2 + abs(b) ** 2)).sum()
    g = 4 / x ** 2 / qs * ((n[:-1] * (n[:-1] + 2) / (n[:-1] + 1) * (a[:-1] * a[1:].conj() + b[:-1] * b[1:].conj()).real).sum()
                           + ((2 * n + 1) / (n * (n + 1)) * (a * b.conj()).real).sum())
    mu = np.atleast_1d(np.asarray(mu, float)); S1 = np.zeros(mu.shape, complex); S2 = S1.copy(); p, p1 = np.zeros_like(mu), np.ones_like(mu)
    for i in range(1, N + 1):
        t = i * mu * p1 - (i + 1) * p; f = (2 * i + 1) / (i * (i + 1)); S1 += f * (a[i - 1] * p1 + b[i - 1] * t); S2 += f * (a[i - 1] * t + b[i - 1] * p1)
        p, p1 = p1, ((2 * i + 1) * mu * p1 - (i + 1) * p) / i
    return qe, qs, g, (abs(S1) ** 2 + abs(S2) ** 2) / (2 * np.pi * x * x * qs)


def droplets(nm, radius_um, mu, m=None, spread=.05, sizes=41):
    """The phase function of many spheres, radii spread normally by `spread`, weighted by what each scatters."""
    m = water_n(nm) if m is None else m; tot = 0; P = 0
    for z in np.linspace(-2.5, 2.5, sizes):
        r = radius_um * (1 + spread * z); q = mie(m, 2 * np.pi * r * 1000 / nm, mu); w = np.exp(-z * z / 2) * r * r * q[1]; tot += w; P = P + w * q[3]
    return P / tot


def particles(nm, kind, diameter, spread, mu, sizes=0, index=1.5, absorption=0.):
    """As the renderer's "mie" particles: median diameter in micrometres, the logarithm of the sizes spread normally. Returns the
    phase function and the mean cross sections that scatter and that absorb (to compare wavelengths with)."""
    sizes = 1 if not spread else sizes or max(80, int(45 * spread * np.pi * diameter * 1000 / nm)); n = water_n(nm); m, k = {'water': (n, 1.), 'bubble': (1 / n, n), 'custom': (index + 1j * absorption, 1.)}[kind]; P = sca = ext = 0
    for z in (np.arange(sizes) + .5) / sizes * 6 - 3 if spread else [0.]:
        r = np.exp(spread * z); q = mie(m, np.pi * diameter * r * 1000 / nm * k, mu); w = np.exp(-z * z / 2) * r * r
        sca += w * q[1]; ext += w * q[0]; P = P + w * q[1] * q[3]
    return P / sca, sca / sizes, (ext - sca) / sizes


def blend(kind, mu, g=0., g2=0., weight=.5, d=20.):  # the renderer's closed forms at scattering cosines mu
    H = lambda g: (1 - g * g) / (4 * np.pi * (1 + g * g - 2 * g * mu) ** 1.5); mu = np.asarray(mu, float)
    if kind == 'rayleigh': return 3 / (16 * np.pi) * (1 + mu * mu)
    if kind == 'doublehg': return (1 - weight) * H(g) + weight * H(g2)
    a, b, c, w = np.exp(-.0990567 / (d - 1.67154)), np.exp(-2.20679 / (d + 3.91029) - .428934), np.exp(3.62489 - 8.29288 / (d + 5.52825)), np.exp(-.599085 / (d - .641583) - .665888)
    return (1 - w) * H(a) + w * H(b) * (1 + c * mu * mu) / (1 + c * (1 + 2 * b * b) / 3)  # Jendersie and d'Eon 2023


def moments(f, n=64, nodes=2000):  # Legendre moments of a phase function f(cosines)
    x, w = np.polynomial.legendre.leggauss(nodes); return 2 * np.pi * (np.polynomial.legendre.legvander(x, n - 1) * (w * f(x))[:, None]).sum(0)


def rainbow(n, k):  # degrees from the point opposite the sun; k = 1 the primary bow, 2 the secondary
    i = np.arccos(np.sqrt((n * n - 1) / (k * (k + 2)))); t = np.arcsin(np.sin(i) / n)
    d = np.degrees(2 * (i - t) + k * (np.pi - 2 * t)) % 360
    return abs(180 - d)


if __name__ == '__main__':
    bad = 0
    def check(what, got, want, tol):
        global bad; ok = bool(np.all(np.abs(np.asarray(got) - want) <= tol)); bad += not ok
        print(f'{"ok   " if ok else "WRONG"} {what}: {np.round(got, 6)} (right: {np.round(want, 6)})')
    # Published Mie values: Wiscombe's MIEV0 test cases (NCAR/TN-140), Bohren and Huffman's appendix A
    for m, x, qs, g in ((.75, 10, 2.232265, .896473), (.75, 1000, 1.997908, .844944), (1.5, 10, 2.881999, .742913), (1.5, 100, 2.094388, .818246),
                        (1.5, 1000, 2.013945, .827882), (1.33 + 1e-5j, 100, 2.096594, .868959)):
        r = mie(m, x, [1.]); check(f'Mie, index {m}, size {x}: Qsca, g', r[1:3], (qs, g), 2e-6)
    r = mie(1.55, 2 * np.pi * .525 / .6328, [-1.]); check('Mie, Bohren and Huffman: Qext', r[0], 3.10543, 1e-5)
    y, w = np.polynomial.legendre.leggauss(1500)
    for m, x in ((1.333, 60), (.75, 200)):
        r = mie(m, x, y); check(f'Mie phase function, index {m}, size {x}: whole sphere, mean cosine', (2 * np.pi * (w * r[3]).sum(), 2 * np.pi * (w * y * r[3]).sum()), (1, r[2]), 1e-9)
    check('water index at 589.3 nm, 20 C, against vacuum (tables: 1.33299 against air)', water_n(589.3), 1.33299 * 1.000272, 5e-5)
    for o in (.5, .9, .99):
        for mu in (1, .5): check(f'endless depth, albedo {o}, cos {mu}: doubling against the H function', slab(400, o, 0, mu)[0], halfspace(o, mu), 2e-6)
    check("H(1), albedo 1 (Chandrasekhar's table: 2.9078)", H(1, 1), 2.9078, 1e-4)
    for g in (0, .8, -.3): check(f'slab that absorbs nothing, g {g}: R + T', sum(slab(3, 1, g, .7)), 1, 1e-6)
    check('rainbow, Descartes: primary and secondary at 589 nm', (rainbow(water_n(589), 1), rainbow(water_n(589), 2)), (42.1, 50.9), .2)
    th = np.linspace(125, 143, 721)
    for nm in (650, 450):
        for k, lo, hi in ((1, 135.5, 143), (2, 125, 131)):
            s = (th >= lo) & (th <= hi); gaps = []
            for r in (100, 400): P = droplets(nm, r, np.cos(np.radians(th[s])), spread=.08); gaps.append(abs(180 - th[s][P.argmax()] - rainbow(water_n(nm), k)))
            ok = gaps[1] < gaps[0] and gaps[1] < 1; bad += not ok
            print(f'{"ok   " if ok else "WRONG"} bow {k} at {nm} nm: droplets of .1 mm {gaps[0]:.2f}, .4 mm {gaps[1]:.2f} degrees from Descartes\' {rainbow(water_n(nm), k):.2f}')
    print('wrong:', bad); raise SystemExit(bad > 0)
