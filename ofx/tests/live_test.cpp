// Live tracking on synthetic film frames with known weave.
//   c++ -std=c++17 -O2 -Iofx/src ofx/tests/live_test.cpp -o live_test && ./live_test
// Each frame has a fixed black scanner border, film base with perforations, a dark frame
// surround and a picture whose content changes every frame. The film (perforations, frame
// and picture together) moves by a known amount. Optionally the picture goes dark.
#include "fgs_live.h"
#include <cstdio>
#include <cstdlib>
#include <random>

using fgs::Gray;

static double box(double a, double b, double x) {  // coverage of pixel [x, x+1) by [a, b)
  return std::max(0.0, std::min(b, x + 1) - std::max(a, x));
}

static Gray frame(int w, int h, double dx, double dy, unsigned seed, double pictureLevel, bool brightSurround) {
  Gray g;
  g.width = w;
  g.height = h;
  g.v.assign(size_t(w) * h, 0.f);
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> noise(-1, 1);
  const double L = 90 + dx, R = 360 + dx, T = 40 + dy, B = 260 + dy;  // picture
  const double surround = brightSurround ? 0.85 : 0.04;
  // Content blobs: different every frame.
  std::vector<std::array<double, 4>> blobs;
  for (int i = 0; i < 12; ++i)
    blobs.push_back({L + (R - L) * (0.1 + 0.8 * (rng() % 1000) / 1000.0), T + (B - T) * (0.1 + 0.8 * (rng() % 1000) / 1000.0),
                     double(6 + rng() % 30), (rng() % 1000) / 1000.0});
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      double v;
      if (x < 6) v = 0.0;  // scanner border, does not move
      else {
        // Film base with holes: column 20..44 (+dx), holes 30 px tall every 60 px (+dy).
        v = 0.55;
        const double hx = box(20 + dx, 44 + dx, x);
        double hy = 0;
        for (int k = -2; k < h / 60 + 2; ++k) hy += box(k * 60 + 10 + dy, k * 60 + 40 + dy, y);
        v = v * (1 - hx * hy) + 0.95 * hx * hy;
        // Frame surround from x 70 (+dx) to the right edge, all rows.
        const double sx = box(70 + dx, w + 100, x);
        v = v * (1 - sx) + surround * sx;
        // Picture.
        const double cov = box(L, R, x) * box(T, B, y);
        if (cov > 0) {
          double p = 0.45;
          for (auto& b : blobs) {
            const double d = std::hypot(x + .5 - b[0], y + .5 - b[1]);
            if (d < b[2]) p = 0.2 + 0.6 * b[3];
          }
          p = p * pictureLevel + 0.02 * noise(rng);
          v = v * (1 - cov) + p * cov;
        }
      }
      g.v[size_t(y) * w + x] = float(v + 0.01 * noise(rng));
    }
  return g;
}

static int failures = 0;
static void expect(bool ok, const char* what, double got, double want) {
  if (!ok) { ++failures; std::printf("FAIL %s: got %.3f want %.3f\n", what, got, want); }
}

static void run(const char* name, bool brightSurround, bool darkMiddle) {
  const int w = 420, h = 300, n = 40, radius = 16;
  std::mt19937 rng(11);
  std::uniform_real_distribution<double> wob(-6, 6);
  std::vector<std::array<double, 2>> moves;
  std::vector<Gray> frames;
  for (int i = 0; i < n; ++i) {
    moves.push_back({wob(rng), wob(rng)});
    const double level = darkMiddle && i > 15 && i < 25 ? 0.08 : 1.0;
    frames.push_back(frame(w, h, moves.back()[0], moves.back()[1], 100 + i, level, brightSurround));
  }
  const int ref = 0;
  std::vector<const Gray*> samples{&frames[ref], &frames[8], &frames[16], &frames[24], &frames[32]};
  const fgs::Geometry geo = fgs::detectGeometry(samples, radius);
  std::printf("%s: found L%d R%d T%d B%d at %.1f %.1f %.1f %.1f bright %d%d%d%d\n", name, geo.found[0], geo.found[1], geo.found[2],
              geo.found[3], geo.center[0], geo.center[1], geo.center[2], geo.center[3], geo.bright[0], geo.bright[1], geo.bright[2], geo.bright[3]);
  expect(geo.found[0] && std::abs(geo.center[0] - (90 + moves[ref][0])) < 1, "left edge found", geo.center[0], 90 + moves[ref][0]);
  expect(geo.found[1] && std::abs(geo.center[1] - (360 + moves[ref][0])) < 1, "right edge found", geo.center[1], 360 + moves[ref][0]);
  expect(geo.found[2] && std::abs(geo.center[2] - (40 + moves[ref][1])) < 1, "top edge found", geo.center[2], 40 + moves[ref][1]);
  const bool use[4] = {true, true, true, true};
  const auto rm = fgs::measureEdges(frames[ref], geo, use, radius);
  double worst = 0;
  int solved = 0;
  for (int i = 0; i < n; ++i) {
    const auto m = fgs::measureEdges(frames[i], geo, use, radius);
    const auto x = fgs::solveAxis(m.edge[0], m.edge[1], rm.edge[0], rm.edge[1], radius, w);
    const auto y = fgs::solveAxis(m.edge[2], m.edge[3], rm.edge[2], rm.edge[3], radius, h);
    const double wx = -(moves[i][0] - moves[ref][0]), wy = -(moves[i][1] - moves[ref][1]);
    if (std::isfinite(x.shift)) { worst = std::max(worst, std::abs(x.shift - wx)); ++solved; }
    if (std::isfinite(y.shift)) { worst = std::max(worst, std::abs(y.shift - wy)); ++solved; }
  }
  std::printf("  edges: %d/%d axes solved, worst error %.3f px\n", solved, 2 * n, worst);
  expect(worst < 0.35, "edge error", worst, 0.35);
  expect(solved >= (darkMiddle ? 2 * n - 20 : 2 * n), "edge axes solved", solved, 2 * n);

  const fgs::Strip strip = fgs::detectStrip(samples, geo, fgs::kLeft, radius);
  std::printf("  strip found %d holes %d..%d\n", strip.found, strip.hole0, strip.hole1);
  expect(strip.found && strip.hole0 >= 20 + moves[ref][0] - 3 && strip.hole1 <= 44 + moves[ref][0] + 3 && strip.hole1 - strip.hole0 >= 6, "strip inside the holes", strip.hole0, 20 + moves[ref][0]);
  double sworst = 0;
  int ssolved = 0;
  for (int i = 0; i < n; ++i) {
    const auto s = fgs::measureStrip(frames[i], strip, radius);
    const double mx = moves[i][0] - moves[ref][0], my = moves[i][1] - moves[ref][1];
    if (std::isfinite(s[0])) { sworst = std::max(sworst, std::abs(s[0] - mx)); ++ssolved; }
    if (std::isfinite(s[1])) { sworst = std::max(sworst, std::abs(s[1] - my)); ++ssolved; }
  }
  std::printf("  perforations: %d/%d axes solved, worst error %.3f px\n", ssolved, 2 * n, sworst);
  expect(sworst < 0.35, "perforation error", sworst, 0.35);
  expect(ssolved == 2 * n, "perforation axes solved", ssolved, 2 * n);
}

int main() {
  run("dark surround", false, false);
  run("bright surround", true, false);
  run("dark scene in the middle", false, true);
  std::vector<double> v{1, fgs::kNaN, fgs::kNaN, 4};
  expect(std::abs(fgs::bridge(v, 1) - 2) < 1e-9, "bridge", fgs::bridge(v, 1), 2);
  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
