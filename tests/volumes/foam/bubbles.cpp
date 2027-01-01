// Light in a real packing of bubbles, by ray optics: a reference for the foam medium (CLOSUREPLAN V6).
//   g++ -O3 -march=native -fopenmp bubbles.cpp -o bubbles; ./bubbles <liquid fraction> [index 1.333] [photons] [seed]
// Spheres (radii spread 15%) in a periodic box, pushed apart until they fit; where they can't (under about 36% liquid) they
// overlap, and open into each other: the films between bubbles are left out. Prints, in mean bubble diameters D:
//   l*/D     transport mean free path, from how far light gets: <r^2> = 2 l* s
//   g        from how fast directions forget: the rates of <cos> and <P2>; for Henyey-Greenstein their ratio is 1 + g
//   f        the share of the path in the liquid, beside the two limits: eps, and n^2 eps / (n^2 eps + 1 - eps)
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <omp.h>
using namespace std;
struct V { double x, y, z; };
static V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static V operator*(double s, V a) { return {s * a.x, s * a.y, s * a.z}; }
static double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V unit(V a) { return (1 / sqrt(dot(a, a))) * a; }
int main(int c, char **v) {
    const double eps = atof(v[1]), n = c > 2 ? atof(v[2]) : 1.333;
    const int photons = c > 3 ? atoi(v[3]) : 4000, seed = c > 4 ? atoi(v[4]) : 1, N = 400;
    mt19937_64 r(seed); uniform_real_distribution<double> U; normal_distribution<double> G;
    vector<V> p(N); vector<double> R(N); double R1 = 0;
    for (auto &x : R) { x = max(.5, 1 + .15 * G(r)); R1 += x / N; }
    // The box for this fraction; overlapping spheres fill less than their volumes' sum, so it is found by measuring.
    double box = 0, got = 0, fill = 1 - eps;
    auto wrap = [&](double d) { return d - box * round(d / box); };
    auto inside = [&](V q, int skip) { for (int i = 0; i < N; ++i) { if (i == skip) continue; V d = q - p[i]; d = {wrap(d.x), wrap(d.y), wrap(d.z)}; if (dot(d, d) < R[i] * R[i]) return i; } return -1; };
    for (int i = 0; i < N; ++i) p[i] = {U(r), U(r), U(r)};
    for (int pass = 0; pass < 8; ++pass) {
        double vol = 0, old = box; for (double x : R) vol += 4 / 3. * M_PI * x * x * x;
        box = cbrt(vol / fill); for (auto &q : p) q = (pass ? box / old : box) * q;
        for (int it = 0; it < 3000; ++it) {
            vector<V> m(N, V{0, 0, 0}); double worst = 0;
#pragma omp parallel for reduction(max : worst) schedule(static) num_threads(8)
            for (int i = 0; i < N; ++i) for (int j = 0; j < N; ++j) if (i != j) {
                V d = p[i] - p[j]; d = {wrap(d.x), wrap(d.y), wrap(d.z)};
                double l2 = dot(d, d), s = R[i] + R[j]; if (l2 >= s * s || l2 == 0) continue;
                double l = sqrt(l2), o = s * 1.0005 - l; worst = max(worst, o); m[i] = m[i] + (.3 * o / l) * d; }
            for (int i = 0; i < N; ++i) p[i] = p[i] + m[i];
            if (worst < 2e-3) break;
        }
        int in = 0; const int T = 200000; for (int i = 0; i < T; ++i) in += inside({box * U(r), box * U(r), box * U(r)}, -1) >= 0;
        got = 1 - double(in) / T; if (fabs(got - eps) < .002) break;
        fill *= log(eps) / log(got) > 0 ? pow(log(eps) / log(got), .7) : 1;
    }
    if (c > 5) {  // ./bubbles eps n photons seed L: slabs L diameters thick, open bubbles at their faces, against a medium
        const double D = 2 * R1, ls = atof(v[6]) * D;  // (and the l*/D to give the medium)
        for (double L0 : {.5, 1., 2., 4., 8.}) for (double ci0 : {1., .5}) {
            const double L = L0 * D; if (L > box * .98) continue; long up = 0, down = 0;
#pragma omp parallel for reduction(+ : up, down) schedule(dynamic, 64) num_threads(8)
            for (int k = 0; k < photons; ++k) {
                mt19937_64 q(seed * 7777777ull + k); auto u = [&] { return uniform_real_distribution<double>()(q); };
                V d{sqrt(1 - ci0 * ci0), 0, -ci0}, o{box * u(), box * u(), L}; bool air = inside(o, -1) >= 0;
                auto cross = [&](V N1, bool from) {  // true: through
                    double e = from ? 1 / n : n, ci = -dot(N1, d), k2 = 1 - e * e * (1 - ci * ci), F = 1, ct = 0;
                    if (k2 > 0) { ct = sqrt(k2); double x = (e * ci - ct) / (e * ci + ct), y = (ci - e * ct) / (ci + e * ct); F = .5 * (x * x + y * y); }
                    if (u() < F) { d = unit(d + (2 * ci) * N1); return false; } d = unit(e * d + (e * ci - ct) * N1); return true; };
                if (!air && !cross({0, 0, 1}, true)) { ++up; continue; }
                for (int guard = 0; guard < 100000; ++guard) {
                    double t = 1e30; int hit = -1; const double face = d.z < 0 ? -o.z / d.z : d.z > 0 ? (L - o.z) / d.z : 1e30;
                    if (!air) { for (int i = 0; i < N; ++i) { V e = o - p[i]; for (int X = -1; X <= 1; ++X) for (int Y = -1; Y <= 1; ++Y) for (int Z = -1; Z <= 1; ++Z) {
                            V w{wrap(e.x) + X * box, wrap(e.y) + Y * box, wrap(e.z) + Z * box}; double b = dot(w, d); if (b >= 0) continue;
                            double q2 = b * b - dot(w, w) + R[i] * R[i]; if (q2 <= 0) continue; double x = -b - sqrt(q2); if (x > 1e-9 && x < t) { t = x; hit = i; } } } }
                    else { double e = 0; for (bool more = true; more && e < face;) { more = false; V a = o + (e + 1e-9) * d;
                            for (int i = 0; i < N; ++i) { V w = a - p[i]; w = {wrap(w.x), wrap(w.y), wrap(w.z)}; double cc = dot(w, w) - R[i] * R[i]; if (cc >= 0) continue;
                                double b = dot(w, d), x = -b + sqrt(b * b - cc); if (x > 1e-9) { e += 1e-9 + x; hit = i; more = true; break; } } } t = e; }
                    if (face <= t && face <= .5 * box) { o = o + face * d; if (air || cross({0, 0, d.z > 0 ? -1. : 1.}, false)) { ++(d.z > 0 ? up : down); break; } o.z = d.z < 0 ? L - 1e-9 : 1e-9; continue; }
                    if (!air && t > .5 * box) { o = o + (.5 * box) * d; continue; }
                    o = o + t * d; V w = o - p[hit]; V N1 = unit({wrap(w.x), wrap(w.y), wrap(w.z)}); if (dot(N1, d) > 0) N1 = -1. * N1;
                    if (cross(N1, air)) air = !air; o = o + 1e-7 * d;
                }
            }
            printf("slab %.1f D, cos %.1f: bubbles R %.4f |", L0, ci0, double(up) / (up + down));
            for (double g : {0., .5, .8, .9, .95}) { long r1 = 0; const double ss = 1 / (ls * (1 - g));
#pragma omp parallel for reduction(+ : r1) num_threads(8)
                for (int k = 0; k < photons * 4; ++k) { mt19937_64 q(seed * 99991ull + k); auto u = [&] { return uniform_real_distribution<double>()(q); };
                    double z = L, m = -ci0; for (;;) { z += -log(1 - u()) / ss * m; if (z >= L) { ++r1; break; } if (z <= 0) break;
                        double x = u(), ct = g < 1e-3 ? 2 * x - 1 : (1 + g * g - pow((1 - g * g) / (1 - g + 2 * g * x), 2)) / (2 * g), ph = 2 * M_PI * u();
                        m = m * ct + sqrt(max(0., (1 - m * m) * (1 - ct * ct))) * cos(ph); } }
                printf(" g %.2f: %.4f", g, double(r1) / photons / 4); }
            puts("");
        }
        return 0;
    }
    const double D = 2 * R1, S = max(120., 12 / (1 - eps + .03) / 1.) * D * (eps > .6 ? 4 : 1); const int K = 400; const double step = (eps > .6 ? .5 : .1) * D;
    vector<double> c1(K), c2(K); double r2 = 0, r2h = 0, liquid = 0, all = 0;
#pragma omp parallel num_threads(8)
    {
        vector<double> a1(K), a2(K); double b2 = 0, bh = 0, bl = 0, ba = 0;
#pragma omp for schedule(dynamic, 16)
        for (int k = 0; k < photons; ++k) {
            mt19937_64 q(seed * 1000003ull + k); auto u = [&] { return uniform_real_distribution<double>()(q); };
            V o{box * u(), box * u(), box * u()}, at{0, 0, 0}, half{0, 0, 0}, d; double z = 2 * u() - 1, h = 2 * M_PI * u();
            d = {sqrt(1 - z * z) * cos(h), sqrt(1 - z * z) * sin(h), z};
            bool air = inside(o, -1) >= 0;
            // (a warm-up: light starts evenly in space, not as it settles)
            double s = -20 * D; V d0 = d; double s0 = 0; int next = 0; bool begun = false, halfway = false;
            while (s < S) {
                // the next wall: leaving air = the end of the union of spheres along the ray; entering = the nearest sphere
                double t = 1e30; int hit = -1;
                if (!air) { for (int i = 0; i < N; ++i) { V e = o - p[i]; // all periodic images near the ray, out to 1.5 boxes
                        for (int X = -1; X <= 1; ++X) for (int Y = -1; Y <= 1; ++Y) for (int Z = -1; Z <= 1; ++Z) {
                            V w{wrap(e.x) + X * box, wrap(e.y) + Y * box, wrap(e.z) + Z * box}; double b = dot(w, d); if (b >= 0) continue;
                            double q2 = b * b - dot(w, w) + R[i] * R[i]; if (q2 <= 0) continue; double x = -b - sqrt(q2);
                            if (x > 1e-9 && x < t) { t = x; hit = i; } } } }
                else { double e = 0; for (bool more = true; more;) { more = false; V a = o + (e + 1e-9) * d;
                        for (int i = 0; i < N; ++i) { V w = a - p[i]; w = {wrap(w.x), wrap(w.y), wrap(w.z)}; double cc = dot(w, w) - R[i] * R[i]; if (cc >= 0) continue;
                            double b = dot(w, d), x = -b + sqrt(b * b - cc); if (x > 1e-9) { e += 1e-9 + x; hit = i; more = true; break; } } }
                    t = e; }
                const bool free = !air && t > .5 * box; if (free) t = .5 * box;  // (a long flight, in pieces)
                const double s1 = min(s + t, S);
                if (!begun && s1 > 0) { begun = true; d0 = d; at = -1. * ((0 - s) * d); next = 0; s0 = max(s, 0.); }
                if (begun) { double from = max(s, 0.); ba += s1 - from; if (!air) bl += s1 - from; s0 = s1;
                    for (; next < K && next * step <= s1; ++next) { double m = dot(d, d0); a1[next] += m; a2[next] += 1.5 * m * m - .5; }
                    if (!halfway && s1 >= S / 2) { halfway = true; half = at + (S / 2 - s) * d; }
                    at = at + (s1 - s) * d; }
                s += t; o = o + t * d; o = {wrap(o.x), wrap(o.y), wrap(o.z)};
                if (free) continue;
                V w = o - p[hit]; V N1 = unit({wrap(w.x), wrap(w.y), wrap(w.z)}); if (dot(N1, d) > 0) N1 = -1. * N1;
                double e = air ? 1 / n : n, ci = -dot(N1, d), k2 = 1 - e * e * (1 - ci * ci), F = 1, ct = 0;
                if (k2 > 0) { ct = sqrt(k2); double x = (e * ci - ct) / (e * ci + ct), y = (ci - e * ct) / (ci + e * ct); F = .5 * (x * x + y * y); }
                if (u() < F) d = unit(d + (2 * ci) * N1); else { d = unit(e * d + (e * ci - ct) * N1); air = !air; }
                o = o + 1e-7 * d;
            }
            b2 += dot(at, at); bh += dot(half, half);
        }
#pragma omp critical
        { for (int i = 0; i < K; ++i) c1[i] += a1[i], c2[i] += a2[i]; r2 += b2; r2h += bh; liquid += bl; all += ba; }
    }
    const double l = (r2 - r2h) / photons / S;  // (slope between S/2 and S: 2 l* S/2)
    double I1 = 0, I2 = 0; for (int i = 0; i < K; ++i) { double w = (i ? 1 : .5) * step; I1 += w * c1[i] / photons; I2 += w * c2[i] / photons; }
    printf("eps %.3f  l*/D %.3f (from <cos> %.3f, law %.3f)  g %.3f  f %.4f (eps %.4f, full mixing %.4f, measured law %.4f)  box %.1f D\n", got, l / D, I1 / D, .14 / got + 1.5, I1 / I2 - 1,
           liquid / all, got, n * n * got / (n * n * got + 1 - got), got / (got + .75 * (1 - got)), box / D);
}
