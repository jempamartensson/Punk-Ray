#!/usr/bin/env python3
# Copyright 2026 Jens Mårtensson. Part of Punk Ray.
# SPDX-License-Identifier: Apache-2.0
"""water.csv from the tables at https://omlc.org/spectra/water/data/ : make_water.py DIR (with pope97.dat, segelstein81.dat).
Wavelength (nm), absorption of pure water per metre (base e). 380-700 nm Pope and Fry 1997, else Segelstein 1981."""
import os, re, sys
import numpy as np
def read(n): return np.array([[float(v) for v in l.split()] for l in open(os.path.join(sys.argv[1], n), encoding='latin1') if re.match(r'^\s*[\d.]+\s+[\d.eE+-]+\s*$', l)])
p, s = read('pope97.dat'), read('segelstein81.dat'); p = p[p[:, 0] <= 700]
s = s[(s[:, 0] >= 300) & (s[:, 0] <= 1110)]; at = np.interp([380, 700], *s.T) / np.interp([380, 700], *p.T)
print('Segelstein / Pope and Fry at 380 and 700 nm:', at)
d = np.vstack([s[s[:, 0] < 379], p, s[s[:, 0] > 701]]); d[:, 1] *= 100
np.savetxt(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'water.csv'), d, fmt='%g', delimiter=',',
           header='Pure water: wavelength (nm), absorption per metre. 380-700 nm R. M. Pope and E. S. Fry, Appl. Opt. 36, 8710 (1997);\nelse D. J. Segelstein, University of Missouri-Kansas City (1981). Through omlc.org/spectra/water (S. Prahl). make_water.py.\nThe two differ 5.6x at 380 nm (Segelstein higher): below 380 nm this is a rough guess.')
