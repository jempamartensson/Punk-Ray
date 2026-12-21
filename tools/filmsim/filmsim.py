#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
# SPDX-License-Identifier: Apache-2.0
"""Film simulation in post (GPUPLAN L7.3).

    python3 tools/filmsim/filmsim.py in.pfm|in.exr out.pfm|out.exr --stock data/film/<neg>.json
        [--print data/film/<print>.json] [--exposure STOPS] [--printer-lights R G B]
        [--frame N] [--no-grain] [--no-halation] [--no-mtf]
        [--film-width-mm 24.89] [--png preview.png] [--lut out.cube]

Input: the layer exposures pbrt writes with "string sensor" "punkrayfilm" (R, G, B =
red-, green-, blue-sensitive layers; 0.18 = 18% grey at the right exposure), or,
with --spectral, a pbrt "spectral" film EXR whose bands are integrated against
the stock's sensitivities here (needs the OpenEXR module, e.g. under hython).

Chain: halation and MTF (per layer, at exposure level) -> characteristic
curves (log H -> density) -> grain (density dependent, correlated between
layers, seeded by --frame) -> a 64^3 LUT from layer densities to the output:
dye densities -> spectral transmittance -> negative: printer lamp -> print stock
(--print; printer lights balanced so 18% grey prints neutral, offsets in
points of 0.025 log E) -> its curves and dyes -> projector; reversal: viewing
light -> CIE 1931 observer -> ACEScg, with
the light through the developed film's base as white. --lut writes that LUT,
composed with the curves, as a .cube over log2 layer exposure (viewport,
L7.4; no grain, halation or MTF there).

Lights: the print stock's reference illuminant is the printer lamp (through
an assumed UV filter edge, --printer-uv-cut, 410 nm by default: real printers
block UV, which print stocks are sensitive to), each
stock's viewing illuminant the projector / viewing light (CIE daylight as pbrt,
blackbodies otherwise; defaults 3200 K lamp, 6000 K projector). CIE 1931
observer from pbrt's tables (tools/filmsim/cie_data.py). Dye curves are read as datasheets give them (the amounts forming a
visual neutral of density 1.0), so equal layer densities are neutral.
"""
import argparse, json, math, os, sys, time
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cie_data as C

LOG2 = math.log10(2)
LENS_UV_CUT = 410.0  # nm, the camera's lens and UV filter (pbrt:filmUvCut)


# --- spectra -------------------------------------------------------------------

def cie_cmf(wl):
    """CIE 1931 2-degree colour matching functions (pbrt-v4's 1 nm tables)."""
    wl = np.asarray(wl, float)
    lam = np.array(C.CIE_lambda, float)
    return np.stack([np.interp(wl, lam, np.array(t, float), left=0, right=0)
                     for t in (C.CIE_X, C.CIE_Y, C.CIE_Z)], 1)


def blackbody(wl, T):
    l = np.asarray(wl, float) * 1e-9
    c, h, kb = 2.99792458e8, 6.62607015e-34, 1.380649e-23
    v = (2 * h * c * c) / (l ** 5 * (np.exp((h * c) / (l * kb * T)) - 1))
    return v / v.max()


def daylight(wl, T):
    """CIE daylight of correlated colour temperature T, as pbrt's Spectra::D
    (a blackbody below 4000 K)."""
    cct = T * 1.4388 / 1.4380
    if cct < 4000:
        return blackbody(wl, cct)
    x = (-4.607e9 / cct ** 3 + 2.9678e6 / cct ** 2 + 0.09911e3 / cct + 0.244063 if cct <= 7000 else
         -2.0064e9 / cct ** 3 + 1.9018e6 / cct ** 2 + 0.24748e3 / cct + 0.23704)
    y = -3 * x * x + 2.870 * x - 0.275
    M = 0.0241 + 0.2562 * x - 0.7341 * y
    M1 = (-1.3515 - 1.7703 * x + 5.9114 * y) / M
    M2 = (0.0300 - 31.4424 * x + 30.0717 * y) / M
    v = np.array(C.CIE_S0) + M1 * np.array(C.CIE_S1) + M2 * np.array(C.CIE_S2)
    out = np.interp(np.asarray(wl, float), np.array(C.CIE_S_lambda, float), v)
    return out / out.max()


def illuminant(desc, wl, default=5500.0):
    """A stock's illuminant: {"type": "daylight"|"blackbody", "cct": K} or a CCT."""
    if desc is None:
        return blackbody(wl, default)
    if isinstance(desc, (int, float)):
        return blackbody(wl, float(desc))
    if desc.get('type') == 'tabulated':  # {"wavelengths_nm": [...], "values": [...]}
        v = np.interp(np.asarray(wl, float), desc['wavelengths_nm'], desc['values'], left=0, right=0)
        return v / v.max()
    T = float(desc.get('cct', default))
    return daylight(wl, T) if desc.get('type') == 'daylight' else blackbody(wl, T)


def uv_edge(wl, cut, width):
    """Transmission of a UV filter: half at cut (nm), 0 = no filter."""
    if not cut > 0:
        return np.ones_like(np.asarray(wl, float))
    return 0.5 + 0.5 * np.vectorize(math.erf)((np.asarray(wl, float) - cut) / width)


# ACEScg from XYZ (D60 white; AP1)
XYZ_TO_ACESCG = np.array([[1.6410234, -0.3248033, -0.2364247],
                          [-0.6636629, 1.6153316, 0.0167563],
                          [0.0117219, -0.0082844, 0.9883949]])
ACES_WHITE_XYZ = np.array([0.95265, 1.0, 1.00883])
BRADFORD = np.array([[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]])


def adapt(src_white, dst_white):
    s, d = BRADFORD @ src_white, BRADFORD @ dst_white
    return np.linalg.inv(BRADFORD) @ np.diag(d / s) @ BRADFORD


# --- stock ---------------------------------------------------------------------

class Stock:
    def __init__(self, path):
        d = json.load(open(path))
        self.d = d
        self.name = d['name']
        self.type = d['type']
        self.wl = np.array(d['wavelengths_nm'], float)
        self.sens = np.stack([10.0 ** np.array(d['log_sensitivity'][c]) for c in 'rgb'], 1)
        cc = d['characteristic_curve']
        self.logh = np.array(cc['log_exposure'], float)
        self.dens = np.stack([np.array(cc['density'][c], float) for c in 'rgb'], 1)
        self.mid = float(d.get('mid_grey_log_exposure', -1.0))
        dd = d['dye_density']
        dyes = np.stack([np.array(dd[k], float) for k in ('c', 'm', 'y')], 1)
        # As the makers' datasheets give them: the three dyes at the amounts
        # that together form a visual neutral of density 1.0; layer density
        # D scales its dye's curve.
        self.dyes = dyes
        self.base = np.array(dd.get('base', np.zeros_like(self.wl)), float)
        self.dmin = self.dens.min(0)  # (a reversal's curve falls)
        self.ill = d.get('reference_illuminant', {'cct': 5500})
        self.view = d.get('viewing_illuminant')  # None: the tool's default

    def density(self, logh):
        """Per-layer characteristic curves; logh (..., 3)."""
        return np.stack([np.interp(logh[..., c], self.logh, self.dens[:, c]) for c in range(3)], -1)

    def transmittance(self, D):
        """Spectral transmittance for layer densities D (N, 3)."""
        od = D @ self.dyes.T + self.base[None, :]
        return 10.0 ** (-od)

    def layer_response(self, spectrum, lens_uv_cut=LENS_UV_CUT):
        """Relative layer exposures of a spectrum (N, nwl), normalized as pbrt's
        punkrayfilm sensor: the reference illuminant at 1 nit reads 1. Through
        the camera's lens and UV filter, as the delegate's pbrt:filmUvCut."""
        sens = self.sens * uv_edge(self.wl, lens_uv_cut, 8.0)[:, None]
        ref = illuminant(self.ill, self.wl)
        y = cie_cmf(self.wl)[:, 1]
        norm = (ref / (ref @ y)) @ sens  # (3,)
        return (spectrum @ sens) / norm


# --- the LUT: densities -> ACEScg ------------------------------------------------

def build_density_lut(neg, prt, n, printer_lights, projector_T=6000.0, view=None, uv_cut=410.0):
    """Return (grid (n,), lut (n,n,n,3)) over negative/reversal layer densities."""
    dmax = neg.dens.max() + 0.3
    grid = np.linspace(0.0, dmax, n)
    D = np.stack(np.meshgrid(grid, grid, grid, indexing='ij'), -1).reshape(-1, 3)
    wl = neg.wl
    cmf = cie_cmf(wl)
    Tn = neg.transmittance(D)
    if neg.type == 'negative':
        if prt is None:
            sys.exit('a negative needs --print')
        lamp = illuminant(prt.ill, wl, 3200.0)  # the printer lamp the print is made for
        if uv_cut > 0:  # the printer's UV filter / glass (assumed: an edge, 10 nm wide)
            lamp = lamp * uv_edge(wl, uv_cut, 10.0)
    if neg.type == 'negative' and prt.d.get('enlarger'):
        # A colour enlarger (spektrafilm's model): the lamp through dichroic
        # C/M/Y filters, exposure normalized by the geometric mean of the
        # mid-grey negative's print exposure. Magenta and yellow are solved so
        # that mid grey prints neutral under the projector (starting from the
        # stock's neutral table, which is for spektrafilm's fuller develop
        # model); printer lights then shift them, 1 point = 2.5 CC.
        en = prt.d['enlarger']
        e, t = en['dichroic']['edges'], en['dichroic']['transitions']
        erf = np.vectorize(math.erf)
        yel = 0.5 + 0.5 * erf((wl - e[0]) / t[0])
        mag = np.where(wl <= 550, 0.5 - 0.5 * erf((wl - e[1]) / t[1]), 0.5 + 0.5 * erf((wl - e[2]) / t[2]))
        cya = 0.5 - 0.5 * erf((wl - e[3]) / t[3])
        mid = neg.density(np.zeros((1, 3)))  # log exposure 0 = spektrafilm's mid grey
        light = illuminant(prt.view, wl, projector_T)
        white = ((prt.transmittance(prt.dmin[None, :]) * light[None, :]) @ cmf)[0]

        def printing(cc, Dneg):
            tv = 10.0 ** (-np.asarray(cc, float) / 100.0)
            lp = lamp * np.prod([1 - (1 - f) * (1 - v) for f, v in zip((cya, mag, yel), tv)], 0)
            raw_mid = ((lp[None, :] * neg.transmittance(mid)) @ prt.sens)[0]
            norm = math.exp(np.mean(np.log(np.maximum(raw_mid, 1e-10))))
            return prt.density(np.log10(np.maximum((lp[None, :] * neg.transmittance(Dneg)) @ prt.sens / norm, 1e-12)))

        def mid_xy(cc):
            xyz = ((prt.transmittance(printing(cc, mid)) * light[None, :]) @ cmf)[0]
            return np.array([xyz[0] / xyz.sum(), xyz[1] / xyz.sum()])

        cc = np.array(en['neutral_cc'].get(neg.d.get('id', ''), en['default_cc']), float)
        target = np.array([white[0] / white.sum(), white[1] / white.sum()])
        for _ in range(20):
            f0 = mid_xy(cc) - target
            if np.abs(f0).max() < 1e-5:
                break
            J = np.zeros((2, 2))
            for k, idx in enumerate((1, 2)):  # magenta, yellow
                d = cc.copy(); d[idx] += 0.5
                J[:, k] = (mid_xy(d) - target - f0) / 0.5
            step = np.linalg.solve(J, -f0)
            cc[1:] += np.clip(step, -20, 20)
        cc -= 2.5 * np.asarray(printer_lights, float)
        Tp = prt.transmittance(printing(cc, D))
        T, white_T = Tp, prt.transmittance(prt.dmin[None, :])
    elif neg.type == 'negative':
        # Printer balance: an 18% grey on the negative prints at the print's mid.
        grey_neg = neg.density(np.full((1, 3), math.log10(1.0) + neg.mid))
        e_grey = (lamp[None, :] * neg.transmittance(grey_neg)) @ prt.sens
        bal = prt.mid - np.log10(e_grey[0]) + np.asarray(printer_lights, float) * 0.025
        logh_p = np.log10(np.maximum((lamp[None, :] * Tn) @ prt.sens, 1e-12)) + bal
        Dp = prt.density(logh_p)
        Tp = prt.transmittance(Dp)
        light = illuminant(prt.view, wl, projector_T)
        T, white_T = Tp, prt.transmittance(prt.dmin[None, :])
    else:  # reversal or B&W viewed directly
        light = illuminant(view or neg.view or neg.ill, wl)
        T, white_T = Tn, neg.transmittance(neg.dmin[None, :])
    XYZ = (T * light[None, :]) @ cmf
    white = ((white_T * light[None, :]) @ cmf)[0]
    XYZ = XYZ / white[1]  # the base (D-min) is display white
    M = XYZ_TO_ACESCG @ adapt(white / white[1], ACES_WHITE_XYZ)
    rgb = XYZ @ M.T
    return grid, rgb.reshape(n, n, n, 3)


def apply_lut(grid, lut, D):
    """Trilinear lookup; D (..., 3) in grid units."""
    n = len(grid)
    f = np.clip((D - grid[0]) / (grid[-1] - grid[0]) * (n - 1), 0, n - 1 - 1e-6)
    i0 = f.astype(np.int32)
    t = f - i0
    out = np.zeros(D.shape[:-1] + (3,), np.float32)
    for dx in (0, 1):
        wx = t[..., 0] if dx else 1 - t[..., 0]
        for dy in (0, 1):
            wy = t[..., 1] if dy else 1 - t[..., 1]
            for dz in (0, 1):
                wz = t[..., 2] if dz else 1 - t[..., 2]
                out += (wx * wy * wz)[..., None] * lut[i0[..., 0] + dx, i0[..., 1] + dy, i0[..., 2] + dz]
    return out


# --- image I/O -------------------------------------------------------------------

def read_pfm(p):
    with open(p, 'rb') as f:
        f.readline()
        w, h = map(int, f.readline().split())
        s = float(f.readline())
        a = np.fromfile(f, dtype='<f4' if s < 0 else '>f4').reshape(h, w, 3)
    return a[::-1].astype(np.float32)


def write_pfm(p, a):
    a = np.ascontiguousarray(a[::-1], dtype='<f4')
    with open(p, 'wb') as f:
        f.write(b'PF\n%d %d\n-1\n' % (a.shape[1], a.shape[0]))
        a.tofile(f)


def read_image(p, stock, spectral, lens_uv_cut=LENS_UV_CUT):
    if p.endswith('.pfm'):
        return read_pfm(p)
    import OpenEXR
    with OpenEXR.File(p) as f:
        ch = f.channels()
        if spectral:  # integrate the bands against the stock
            bands = sorted((float(k.split('.', 1)[1].replace(',', '.').rstrip('nm')), k)
                           for k in ch if k.startswith('S0.'))
            lam = np.array([b[0] for b in bands])
            cube = np.stack([np.asarray(ch[k].pixels, np.float32) for _, k in bands], -1)
            # pbrt's spectral film stores mean radiance x CIE_Y_integral per
            # bucket; integrate over each bucket's width.
            cube = cube * (np.gradient(lam) / 106.856895)
            sens = np.stack([np.interp(lam, stock.wl, stock.sens[:, c]) for c in range(3)], 1)
            sens = sens * uv_edge(lam, lens_uv_cut, 8.0)[:, None]
            ref = illuminant(stock.ill, lam)
            y = np.interp(lam, stock.wl, cie_cmf(stock.wl)[:, 1])
            norm = (ref / (ref @ y)) @ sens
            return (cube @ sens / norm).astype(np.float32)
        if 'RGB' in ch:
            return np.asarray(ch['RGB'].pixels, np.float32)
        return np.stack([np.asarray(ch[c].pixels, np.float32) for c in 'RGB'], -1)


def write_image(p, a):
    if p.endswith('.pfm'):
        write_pfm(p, a)
        return
    import OpenEXR
    with OpenEXR.File({'compression': OpenEXR.ZIP_COMPRESSION}, {'RGB': a.astype(np.float32)}) as f:
        f.write(p)


def write_png(p, rgb):
    import zlib, struct
    M = np.array([[1.70505, -0.62179, -0.08326], [-0.13026, 1.14080, -0.01055], [-0.02400, -0.12897, 1.15297]])
    x = np.clip(rgb @ M.T, 0, None)
    x = np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(x, 1 / 2.4) - 0.055)
    img = (np.clip(x, 0, 1) * 255 + 0.5).astype(np.uint8)
    h, w, _ = img.shape
    raw = b''.join(b'\x00' + img[y].tobytes() for y in range(h))
    ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(p, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                        ch(b'IDAT', zlib.compress(raw, 6)) + ch(b'IEND', b''))


# --- spatial effects -------------------------------------------------------------

def gaussian_blur(img, sigma):
    if sigma <= 0.3:
        return img
    r = int(3 * sigma + 1)
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    out = img
    for axis in (0, 1):
        pad = [(0, 0)] * out.ndim
        pad[axis] = (r, r)
        p = np.pad(out, pad, mode='edge')
        acc = np.zeros_like(out)
        for i, kv in enumerate(k):
            sl = [slice(None)] * out.ndim
            sl[axis] = slice(i, i + out.shape[axis])
            acc += kv * p[tuple(sl)]
        out = acc
    return out


def mtf_sigma_px(stock, layer, px_mm):
    """Gaussian blur matching the layer's MTF50 (sigma in pixels)."""
    m = stock.d.get('mtf')
    if not m:
        return 0.0
    f = np.array(m['cycles_per_mm'], float)
    v = np.array(m['rgb'[layer]], float)
    if v.min() > 0.5:
        return 0.0
    f50 = np.interp(0.5, v[::-1], f[::-1])
    sigma_mm = math.sqrt(math.log(2) / 2) / (math.pi * f50)  # exp(-2 pi^2 s^2 f^2) = 0.5
    return sigma_mm / px_mm


# --- main ------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--stock', required=True)
    ap.add_argument('--print', dest='print_stock')
    ap.add_argument('--spectral', action='store_true', help='input is a pbrt spectral EXR')
    ap.add_argument('--exposure', type=float, default=0.0, help='stops')
    ap.add_argument('--printer-lights', type=float, nargs=3, default=(0, 0, 0))
    ap.add_argument('--printer-uv-cut', type=float, default=410.0,
                    help='nm, the printer\'s UV filter edge (0: none)')
    ap.add_argument('--lens-uv-cut', type=float, default=LENS_UV_CUT,
                    help='nm, with --spectral: the camera\'s UV filter edge (0: none)')
    ap.add_argument('--frame', type=int, default=1)
    ap.add_argument('--no-grain', action='store_true')
    ap.add_argument('--no-halation', action='store_true')
    ap.add_argument('--no-mtf', action='store_true')
    ap.add_argument('--film-width-mm', type=float, default=24.89, help='Super 35 by default')
    ap.add_argument('--png')
    ap.add_argument('--lut', help='also write the viewport .cube')
    ap.add_argument('--lut-size', type=int, default=64)
    args = ap.parse_args()

    t0 = time.time()
    neg = Stock(args.stock)
    prt = Stock(args.print_stock) if args.print_stock else None
    E = np.maximum(read_image(args.input, neg, args.spectral, args.lens_uv_cut), 0)
    h, w, _ = E.shape
    px_mm = args.film_width_mm / w

    # 2. spatial effects at exposure level
    hal = neg.d.get('halation', {})
    if not args.no_halation and hal.get('strength', 0) > 0:
        glow = gaussian_blur(E.mean(-1), hal.get('radius_um', 200) / 1000 / px_mm)
        E[..., 0] += hal['strength'] * glow
        E[..., 1] += 0.25 * hal['strength'] * glow
    if not args.no_mtf:
        for c in range(3):
            E[..., c] = gaussian_blur(E[..., c], mtf_sigma_px(neg, c, px_mm))

    # 3. characteristic curves
    logh = np.log10(np.maximum(E / 0.18, 1e-8)) + neg.mid + args.exposure * LOG2
    D = neg.density(logh)

    # 4. grain: RMS granularity (x1000, 48 um aperture at D = 1) scaled to the
    # pixel and with density; 30% correlated between layers.
    rg = neg.d.get('rms_granularity', 0)
    if not args.no_grain and rg > 0:
        rng = np.random.default_rng(args.frame)
        common = rng.standard_normal((h, w)).astype(np.float32)
        scale = rg / 1000 * (0.048 / px_mm) * np.sqrt(np.maximum(D - neg.dmin, 0.02))
        for c in range(3):
            n = math.sqrt(0.3) * common + math.sqrt(0.7) * rng.standard_normal((h, w)).astype(np.float32)
            D[..., c] += scale[..., c] * n

    # 5-7. densities -> ACEScg through the LUT
    grid, lut = build_density_lut(neg, prt, args.lut_size, args.printer_lights, uv_cut=args.printer_uv_cut)
    rgb = apply_lut(grid, lut, D)
    write_image(args.output, rgb)
    if args.png:
        write_png(args.png, rgb)
    if args.lut:
        write_cube(args.lut, neg, grid, lut, args.exposure)
    print('%s%s: %dx%d in %.1f s -> %s' % (neg.name, (' -> ' + prt.name) if prt else '', w, h,
                                          time.time() - t0, args.output))


def write_cube(path, neg, grid, lut, exposure, n=33):
    """Viewport LUT: input log2(layer exposure / 0.18) in [-8, 8] (shaper-free,
    an OCIO log2 allocation maps it), output ACEScg."""
    x = np.linspace(-8, 8, n)
    E = np.stack(np.meshgrid(x, x, x, indexing='ij'), -1)
    logh = E * LOG2 + neg.mid + exposure * LOG2
    rgb = apply_lut(grid, lut, neg.density(logh))
    with open(path, 'w') as f:
        f.write('TITLE "hdPunkRay film: %s"\nLUT_3D_SIZE %d\n' % (neg.name, n))
        f.write('# input: log2(layer exposure / 0.18) mapped from [-8, 8] to [0, 1]; output ACEScg\n')
        for b in range(n):  # .cube: red changes fastest
            for g in range(n):
                for r in range(n):
                    v = rgb[r, g, b]
                    f.write('%.6f %.6f %.6f\n' % tuple(v))


if __name__ == '__main__':
    main()
