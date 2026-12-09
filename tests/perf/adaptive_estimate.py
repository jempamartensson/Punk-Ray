#!/usr/bin/env python3
# PERFPLAN P4.0: what adaptive sampling would save, before writing it. Reads an
# L16 checkpoint of a render made with
#   Film ... "string punkrayaovs" ["punkray:variance" "punkray:time"]
#            "string punkraycheckpoint" "<ck>"
# (CPU integrators; the AOV sums are the checkpoint's last W*H*4 floats: sum Y,
# sum Y^2, n, seconds). Per pixel, the samples needed for the error metric to
# reach the threshold (min 16, a 3x3 dilation), capped at N; printed as the
# share of uniform sampling's samples and of its time (each pixel's measured
# seconds per sample).
#
#   adaptive_estimate.py <ck> <width> <height> [N ...]
#
# Metrics: "rel" sqrt(var/n) / Y, "sqrt" sqrt(var/n) / sqrt(Y) (Cycles-like),
# Y floored at 1e-3.
import sys

import numpy as np


def main():
    ck, W, H = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    a = np.fromfile(ck, dtype=np.uint8)
    v = a[len(a) - W * H * 16:].view(np.float32).reshape(H, W, 4).astype(np.float64)
    s, s2, n, tm = v[..., 0], v[..., 1], v[..., 2], v[..., 3]
    mean = s / n
    var = np.maximum(s2 / n - mean ** 2, 0) * n / (n - 1)  # per-sample variance
    cps = tm / n  # seconds per sample
    caps = [int(x) for x in sys.argv[4:]] or [int(n.max())]
    print(f"rendered {int(n.max())} spp, {W}x{H}, mean Y {mean.mean():.3g}, "
          f"{tm.sum():.1f} thread-s")
    for name, denom in (("rel", np.maximum(mean, 1e-3)),
                        ("sqrt", np.sqrt(np.maximum(mean, 1e-3)))):
        for N in caps:
            for t in (0.005, 0.01, 0.02, 0.05):
                need = np.clip(np.ceil(var / (t * denom) ** 2), 16, N)
                p = np.pad(need, 1, mode="edge")
                d = need.copy()
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        d = np.maximum(d, p[1 + dy:1 + dy + H, 1 + dx:1 + dx + W])
                print(f"  {name:4} N={N:<5} t={t:<6} samples {d.mean() / N:6.1%}  "
                      f"time {(d * cps).sum() / (N * cps).sum():6.1%}  "
                      f"pixels done early {np.mean(d < N):6.1%}")


if __name__ == "__main__":
    main()
