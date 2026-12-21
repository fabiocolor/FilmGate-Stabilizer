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

static void clippedPerforationFallback() {
  fgs::Reading holes, edge;
  holes.value = -34.3;
  edge.a = 47.9;
  edge.b = -38.3;
  edge.disagree = true;
  fgs::checkClippedPerforationReading(holes, edge, 1152);
  expect(holes.supported() && holes.value == -38.3, "aperture corroborates the surviving row", holes.value, -38.3);

  holes = fgs::Reading{};
  holes.value = -34.3;
  edge = fgs::Reading{};
  edge.value = -33.6;
  edge.quality = 0.4;
  fgs::checkClippedPerforationReading(holes, edge, 1152);
  expect(holes.value == -34.3, "weak aperture alone cannot replace the perforations", holes.value, -34.3);

  holes = fgs::Reading{};
  holes.a = 4.4;
  holes.b = -33.9;
  holes.disagree = true;
  fgs::checkClippedPerforationReading(holes, fgs::Reading{}, 1152);
  expect(!holes.disagree && !std::isfinite(holes.value), "unconfirmed large split is left to gap filling", holes.disagree, 0);
}

static void thinFrameLineNearCrop() {
  const int w = 480, h = 360, radius = 12;
  const bool use[4] = {true, true, true, true};
  const std::array<double, 4> moves{0, 2, -1.5, 3};
  std::vector<Gray> frames(moves.size());
  std::vector<const Gray*> samples;
  for (size_t i = 0; i < moves.size(); ++i) {
    Gray& g = frames[i];
    g.width = w;
    g.height = h;
    g.v.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
      const double seam = box(2 + moves[i], 6 + moves[i], y);
      for (int x = 0; x < w; ++x) {
        const double scene = 0.59 + 0.06 * std::cos(0.025 * x - 0.07 * y + i);
        g.v[size_t(y) * w + x] = float(scene * (1 - seam) + 0.19 * seam);
      }
    }
    samples.push_back(&g);
  }
  const fgs::Setup setup = fgs::setupTracking(samples, samples, fgs::kTrackAutomatic, 2, use, radius);
  expect(setup.geometry.frameLineWidth[fgs::kTop] > 0 && setup.trusted[1],
         "automatic finds the top frame line beside the crop", setup.geometry.frameLineWidth[fgs::kTop], 4);
  for (size_t i = 0; i < moves.size(); ++i) {
    const auto r = fgs::readFrame(frames[i], frames[i], setup, use, radius);
    expect(std::abs(r[1].value + moves[i]) < 0.6, "track the real top frame line", r[1].value, -moves[i]);
    expect(!std::isfinite(r[0].value), "horizontal frame line leaves X alone", r[0].value, fgs::kNaN);
  }

  // A stationary strip at the same location is not evidence of film movement.
  samples.assign(moves.size(), &frames.front());
  fgs::Geometry stationary;
  stationary.width = w;
  stationary.height = h;
  expect(!fgs::detectThinFrameEdges(stationary, samples, use, radius),
         "reject a stationary strip", stationary.frameLineWidth[fgs::kTop], 0);
}

static void lineSpacing() {
  // Four-pixel slopes have a plateau on a hard cut. Moving texture
  // beside a stationary line must not move either lip of the line.
  for (bool dark : {false, true}) {
    for (double dy : {0., 1., -2., 1.25, 1.5, 1.75, 0.1, 0.95}) {
      std::vector<double> profile;
      for (int i = 0; i < 51; ++i) {
        const double scene = 0.56 + 0.021*std::cos(0.24*i + 4*dy);
        const double level = scene - 0.4*box(21 + dy, 30 + dy, i);
        profile.push_back(dark ? level : 1. - level);
      }
      const auto edge = fgs::lineInProfile(profile, 0, dark, 6);
      expect(std::abs(edge.position - 25.5 - dy) < 0.04, "sharp frame line", edge.position, 25.5 + dy);
      expect(std::abs(edge.width - 9) < 0.06, "sharp frame line width", edge.width, 9);
    }
  }
  fgs::Reading pair;
  pair.value = 12.; pair.a = 10.; pair.b = 14.; pair.fromLines = true;
  expect(pair.stableLinePair(), "matching pair of dividers", 0, 0);
  std::vector<fgs::Reading> win(7, pair);
  for (auto& v : win) { v.b = 1.; v.value = 5.5; }
  win[3] = pair;
  expect(fgs::resolveReading(win, 3, 5.) == 12., "spacing matches reference", 0, 0);
  win.assign(7, pair);
  win[3].b = -1.; win[3].value = 4.5;
  expect(!win[3].stableLinePair(), "divergent pair needs context", 0, 0);
  expect(fgs::resolveReading(win, 3, 5.) == 10., "outlier line replaced by confirmed partner", 0, 0);
  pair.b = fgs::kNaN;
  expect(!pair.stableLinePair(), "single line needs context", 0, 0);
}

static void pairedApertureMidpoint() {
  fgs::Edge top, bottom, refTop, refBottom;
  refTop.position = top.position = 32;
  refBottom.position = 1040;
  bottom.position = 1048;
  refTop.strength = refBottom.strength = top.strength = bottom.strength = 0.4;
  const auto ordinary = fgs::solveAxis(top, bottom, refTop, refBottom, 36, 1080);
  expect(ordinary.disagree, "unconfirmed edges keep the normal agreement limit", ordinary.used, 0);
  const auto paired = fgs::solveAxis(top, bottom, refTop, refBottom, 36, 1080, true);
  expect(paired.used == 2 && paired.shift == -4, "registered aperture edges hold the midpoint", paired.shift, -4);
  bottom.position = 1056;
  const auto lost = fgs::solveAxis(top, bottom, refTop, refBottom, 36, 1080, true);
  expect(lost.disagree, "a large separation change is still rejected", lost.used, 0);
}

// A print scanned with the neighbouring pictures above and below. The dark
// frame lines have textured picture on both sides, and the far lip of each
// line belongs to the neighbouring exposure, which weaves on its own. Follow
// the lips facing this picture.
static void neighbourFrameLines() {
  const int w = 1280, h = 960, radius = 32;
  const bool use[4] = {true, true, true, true};
  const std::array<double, 7> moves{0, 2.5, -3, 4, -1.5, 1, -2.25};       // this picture, vertical
  const std::array<double, 7> neighbours{0, -1, 1.5, 0.5, -2, 1, 2};      // the pictures above and below
  const std::array<double, 7> sideways{0, -1.25, 2, 0.75, -2.5, 1.5, -0.5};  // the whole strip
  auto scan = [&](size_t i) {
    Gray g;
    g.width = w;
    g.height = h;
    g.v.resize(size_t(w) * h);
    std::mt19937 rng(unsigned(97 + i));
    std::uniform_real_distribution<double> unit(0, 1);
    std::vector<std::array<double, 4>> blobs;
    for (int k = 0; k < 60; ++k) blobs.push_back({unit(rng) * w, unit(rng) * h, 10 + 40 * unit(rng), unit(rng)});
    const double top = 84 + moves[i], bottom = 876 + moves[i];               // this picture's lips
    const double above = 44 + neighbours[i], below = 916 + neighbours[i];    // the neighbours' lips
    const double left = 120 + sideways[i], right = 1160 + sideways[i];
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        double p = 0.5 + 0.12 * std::sin(0.03 * x + 0.05 * y + double(i));
        for (const auto& b : blobs)
          if (std::abs(x + .5 - b[0]) < b[2] && std::abs(y + .5 - b[1]) < b[2] &&
              std::hypot(x + .5 - b[0], y + .5 - b[1]) < b[2]) p = 0.25 + 0.6 * b[3];
        const double picture = box(-100, above, y) + box(top, bottom, y) + box(below, h + 100, y);
        const double v = 0.05 + (p - 0.05) * picture * box(left, right, x);
        g.v[size_t(y) * w + x] = float(v + 0.01 * (unit(rng) - 0.5));
      }
    return g;
  };
  std::vector<Gray> frames;
  for (size_t i = 0; i < moves.size(); ++i) frames.push_back(scan(i));
  std::vector<const Gray*> samples;
  for (const auto& f : frames) samples.push_back(&f);
  const fgs::Setup setup = fgs::setupAutomatic(samples, samples, fgs::kTrackAutomatic, 2, use, radius);
  for (size_t i = 0; i < moves.size(); ++i) {
    const auto r = fgs::readFrame(frames[i], frames[i], setup, use, radius);
    expect(std::abs(r[1].value + moves[i]) < 0.6, "follow this picture's frame lines, not the neighbours'", r[1].value, -moves[i]);
    expect(std::abs(r[0].value + sideways[i]) < 0.6, "side edges beside neighbouring frames", r[0].value, -sideways[i]);
  }
}

// A picture that is dark at the bottom, a thin frame line, then the bright top of the next
// exposure. The line's far lip is the stronger step, but it belongs to the next frame and
// moves with that exposure. The picture's own bottom edge is the one to follow.
static void brightNeighbourBelow() {
  const int w = 1440, h = 1080, radius = 36;
  const bool use[4] = {true, true, true, true};
  const std::array<double, 7> moves{0, 2.5, -3, 4, -1.5, 1, -2.25};   // this picture, vertical
  const std::array<double, 7> neighbours{0, -1.5, 2, 0.5, -2.5, 1.5, 3};  // the pictures above and below
  auto scan = [&](size_t i) {
    Gray g;
    g.width = w;
    g.height = h;
    g.v.resize(size_t(w) * h);
    std::mt19937 rng(unsigned(211 + i));
    std::uniform_real_distribution<double> unit(0, 1);
    const double top = 38 + moves[i], bottom = 1042 + moves[i];            // this picture's lips
    const double above = 28 + neighbours[i], below = 1052 + neighbours[i];  // the neighbours' lips
    for (int y = 0; y < h; ++y) {
      const double here = 0.86 - 0.42 * std::clamp((y - top) / (bottom - top), 0.0, 1.0);  // sky down to dark ground
      for (int x = 0; x < w; ++x) {
        const double texture = 0.03 * std::sin(0.021 * x + 0.013 * y + double(i));
        const double v = 0.08 + (0.44 + texture - 0.08) * box(-100, above, y) + (here + texture - 0.08) * box(top, bottom, y) +
                         (0.86 + texture - 0.08) * box(below, h + 100, y);
        g.v[size_t(y) * w + x] = float(v + 0.01 * (unit(rng) - 0.5));
      }
    }
    return g;
  };
  std::vector<Gray> frames;
  for (size_t i = 0; i < moves.size(); ++i) frames.push_back(scan(i));
  std::vector<const Gray*> samples;
  for (const auto& f : frames) samples.push_back(&f);
  const fgs::Setup setup = fgs::setupAutomatic(samples, samples, fgs::kTrackAutomatic, 2, use, radius);
  for (size_t i = 0; i < moves.size(); ++i) {
    const auto r = fgs::readFrame(frames[i], frames[i], setup, use, radius);
    expect(std::abs(r[1].value + moves[i]) < 0.6, "follow the picture's own bottom edge, not the next frame's top", r[1].value, -moves[i]);
  }
}

static void preferVerifiedPictureEdge() {
  const bool follow[2] = {false, true};
  std::array<fgs::Reading, 2> perforations, aperture;
  perforations[1].value = 2;
  aperture[1].a = 23;
  aperture[1].b = 25;
  aperture[1].value = 24;
  auto r = perforations;
  fgs::followFrameEdges(r, aperture, follow, 1440, 1080);
  expect(r[1].value == 24 && r[1].fromLines && r[1].holes == 2,
         "two verified picture edges can move independently of the perforations", r[1].value, 24);

  aperture[1].wide = true;
  r = perforations;
  fgs::followFrameEdges(r, aperture, follow, 1440, 1080);
  expect(r[1].needsLines && r[1].value == 2, "a distant wide match needs corroboration", r[1].value, 2);

  aperture[1].wide = false;
  aperture[1].b = fgs::kNaN;
  r = perforations;
  fgs::followFrameEdges(r, aperture, follow, 1440, 1080);
  expect(r[1].needsLines && r[1].value == 2, "a distant single edge needs corroboration", r[1].value, 2);
}

// A tall vertical slip can place both halves of one template on the
// wrong part of each hole. Their horizontal errors then agree with each
// other even though neither half established the vertical position.
static void pairedHoleAlignment() {
  constexpr int w = 420, h = 300, radius = 16;
  auto scan = [=](double dx, double dy) {
    Gray image = frame(w, h, dx, dy, 101, 1., false);
    for (int y = 0; y < h; ++y) {
      double holes = 0;
      for (int k = -1; k <= h / 60; ++k) holes += box(k * 60 + 12 + dy, k * 60 + 32 + dy, y);
      for (int x = 0; x < 55; ++x)
        image.v[size_t(y) * w + x] = float(0.55 + 0.4 * box(20 + dx, 44 + dx, x) * holes);
      for (int x = w - 55; x < w; ++x)
        image.v[size_t(y) * w + x] = float(0.55 + 0.4 * box(w - 44 + dx, w - 20 + dx, x) * holes);
    }
    return image;
  };
  const Gray ref = scan(0, 0), cur = scan(3, -12);
  fgs::Geometry geo;
  auto strip = [&](int side) {
    fgs::Strip s;
    s.found = true; s.side = side; s.pitch = 60; s.brightHoles = true;
    s.x0 = side == fgs::kLeft ? 0 : w - 55;
    s.x1 = side == fgs::kLeft ? 55 : w;
    s.hole0 = side == fgs::kLeft ? 20 : w - 44;
    s.hole1 = s.hole0 + 24;
    s.y0 = radius; s.y1 = h - radius; s.radius = radius;
    s.rows = fgs::rowProfile(ref, s.hole0, s.hole1, 0, h);
    fgs::buildHolePatches(s, ref, geo, side, radius);
    expect(!s.holePatches.empty(), "paired hole templates", s.holePatches.size(), 4);
    return s;
  };
  const auto left = strip(fgs::kLeft), right = strip(fgs::kRight);
  const auto wide = fgs::readStrips(cur, left, right, radius);
  expect(wide[1].pairedPerforations && std::abs(wide[1].value - 12) < 0.2,
         "opposite rows confirm the vertical slip", wide[1].value, 12);
  expect(wide[0].supported() && std::abs(wide[0].value + 3) < 0.2,
         "opposite rows measure the horizontal position after alignment", wide[0].value, -3);
  std::array<fgs::Reading, 2> normal{};
  normal[0].value = normal[0].a = normal[0].b = -9;
  normal[1].value = 6;
  auto result = normal;
  fgs::takeWide(result, wide, true);
  expect(std::abs(result[0].value + 3) < 0.2, "use the horizontally aligned hole walls", result[0].value, -3);
  expect(result[1].wide && result[1].hasNormal, "keep the normal vertical candidate", result[1].value, 12);
  result = normal;
  const auto oneRow = fgs::readStrip(cur, left, radius);
  fgs::takeWide(result, oneRow, true);
  expect(result[0].value == -9, "a single row cannot replace a supported horizontal reading", result[0].value, -9);
  result = normal;
  result[1].a = result[1].b = result[1].value;
  fgs::takeWide(result, wide, true);
  expect(result[0].value == -9, "keep a reliable normal alignment", result[0].value, -9);
}

// A nearby picture edge can cap the single-row search on both sides.
// Two rows can verify a larger movement, even on a tilted frame.
static void pairedWallSearch() {
  constexpr int w = 420, h = 300, radius = 16;
  auto scan = [&](int dx, int leftY, int rightY) {
    Gray g;
    g.width = w; g.height = h;
    g.v.assign(w * h, 0.25f);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int u = x - dx;
        const bool left = u < w / 2;
        const int phase = (y - (left ? leftY : rightY) + 60) % 60;
        const int col = left ? u : w - 1 - u;
        if (col < 64)
          g.v[size_t(y) * w + x] = col >= 20 && col < 44 && phase >= 12 && phase < 32 ? 0.95f : 0.55f;
      }
    }
    return g;
  };
  const auto ref = scan(0, 0, 0);
  fgs::Geometry geo;
  geo.found[0] = geo.found[1] = true;
  geo.center[0] = 64; geo.center[1] = w - 64;
  auto strip = [&](int side) {
    fgs::Strip s;
    s.found = true; s.pitch = 60; s.radius = s.radiusX = radius;
    s.hole0 = side == fgs::kLeft ? 20 : w - 44;
    s.hole1 = s.hole0 + 24;
    s.y0 = radius; s.y1 = h - radius;
    s.rows = fgs::rowProfile(ref, s.hole0, s.hole1, 0, h);
    fgs::buildHolePatches(s, ref, geo, side, radius);
    expect(s.holePatches.size() >= 2 && s.patchRx < 13, "limited wall search", s.patchRx, 10);
    return s;
  };
  auto left = strip(fgs::kLeft), right = strip(fgs::kRight);
  fgs::allowPairedWallSearch(left, right, w);
  for (int dx : {-13, 13}) {
    const auto g = scan(dx, 5, -4);
    const auto r = fgs::readStrips(g, left, right, radius);
    expect(r[0].pairedPerforations && std::abs(r[0].value + dx) < 0.1,
           "match the two rows at their own heights", r[0].value, -dx);
    const auto& single = dx > 0 ? left : right;
    const auto one = fgs::readStrip(g, single, radius);
    expect(!one[0].supported(), "one row keeps its aperture limit", one[0].value, 0);
  }
}

static void missingWallChecks() {
  fgs::Setup st;
  st.geometry.width = 800;
  fgs::Reading holes, edges;
  edges.value = edges.a = edges.b = 15;
  auto rejected = [&](const char* label) {
    auto x = holes;
    fgs::recoverHoleWall(st, x, edges);
    expect(!std::isfinite(x.value), label, x.value, 0);
  };
  rejected("unverified aperture");
  st.edgesFollowHoles = true;
  edges.b = fgs::kNaN;
  rejected("lone side of an aperture");
  edges.b = 13;
  rejected("changing aperture width");
  edges.b = 15; edges.wide = true;
  rejected("distant aperture");
  edges.wide = false; holes.disagree = true;
  rejected("conflicting hole walls");
  holes.disagree = false;
  fgs::recoverHoleWall(st, holes, edges);
  expect(holes.value == 15, "both aperture edges recover a missing row", holes.value, 15);
  edges.value = edges.a = edges.b = -9;
  fgs::recoverHoleWall(st, holes, edges);
  expect(holes.value == 15, "keep a measured wall", holes.value, 15);
}

static void pairedPerforationWallLoss() {
  const int w = 420, h = 300, radius = 16;
  constexpr double dx = 4, dy = -3;
  Gray ref = frame(w, h, 0, 0, 100, 1, false);
  Gray cur = frame(w, h, dx, dy, 101, 1, false);
  const int sideWidth = 55;
  for (int y = 0; y < h; ++y) {
    for (int x = w - sideWidth; x < w; ++x) {
      ref.v[size_t(y) * w + x] = float(0.55 + 0.4 * box(w - 44, w - 20, x) * box(12, 32, y % 60));
      cur.v[size_t(y) * w + x] = float(0.55 + 0.4 * box(w - 44 + dx, w - 20 + dx, x) * box(12 + dy, 32 + dy, y % 60));
    }
  }
  fgs::Geometry geo;
  fgs::Strip primary = fgs::detectStrip(std::vector<const Gray*>{&ref, &cur}, geo, fgs::kLeft, radius);
  primary.holePatches.clear();
  primary.holeCols.clear();  // the primary can only read the whole margin sideways
  const fgs::Reading margin = fgs::readStrip(cur, primary, radius)[0];
  expect(margin.supported(), "whole margin offers a sideways candidate", margin.value, -dx);

  fgs::Strip secondary = primary;
  secondary.x0 = w - sideWidth;
  secondary.x1 = w;
  secondary.hole0 = w - 44;
  secondary.hole1 = w - 20;
  secondary.pitch = 60;
  secondary.brightHoles = true;
  secondary.rows = fgs::rowProfile(ref, secondary.hole0, secondary.hole1,
                                   secondary.y0 - radius, secondary.y1 + radius);
  fgs::buildHolePatches(secondary, ref, geo, fgs::kRight, radius);
  const auto both = fgs::readStrips(cur, primary, secondary, radius);
  expect(!secondary.holePatches.empty() && std::abs(both[0].value + dx) < 0.35,
         "read sideways motion from the visible hole walls", both[0].value, -dx);

  // Remove the cue across its full search area.
  for (int y = 0; y < h; ++y)
    std::fill_n(cur.v.begin() + size_t(y) * w + w / 2, w / 2, 0.55f);
  const auto lost = fgs::readStrips(cur, primary, secondary, radius);
  expect(!std::isfinite(lost[0].value) && !lost[0].disagree,
         "missing wall gives no sideways reading", lost[0].value, fgs::kNaN);
  expect(std::abs(lost[1].value + dy) < 0.35,
         "missing wall preserves vertical tracking", lost[1].value, -dy);
}

// Letterbox and pillarbox bars are reported; a film's own dark border is not.
static void blackBarWarning() {
  const int w = 420, h = 300;
  const auto bars = [&](int l, int r, int t, int b, double level, double grain, bool weave) {
    std::vector<Gray> f;
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> noise(-1, 1);
    for (int i = 0; i < 5; ++i) {
      f.push_back(frame(w, h, i * 1.5, -i, 40 + i, 1.0, false));
      const int m = weave ? i * 3 : 0;  // a real border moves with the film
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          if (x < l + m || x >= w - r + m || y < t || y >= h - b) f.back().v[size_t(y) * w + x] = float(level + grain * noise(rng));
    }
    std::vector<const Gray*> views;
    for (const auto& g : f) views.push_back(&g);
    return fgs::blackBars(views);
  };
  const auto is = [&](const char* what, int got, int want) { expect(got == want, what, got, want); };
  is("no bars", bars(0, 0, 0, 0, 0, 0, false), 0);
  is("pillarbox", bars(50, 50, 0, 0, 0, 0, false), 1);
  is("pillarbox, video black with codec noise", bars(50, 50, 0, 0, 0.0625, 0.004, false), 1);
  is("letterbox", bars(0, 0, 30, 30, 0, 0, false), 2);
  is("both", bars(40, 40, 20, 20, 0, 0, false), 3);
  is("bar on one side only", bars(50, 0, 0, 0, 0, 0, false), 0);
  is("dark film border with grain", bars(50, 50, 0, 0, 0.04, 0.012, false), 0);
  is("clipped black border that weaves", bars(50, 50, 0, 0, 0, 0, true), 0);
  is("black frames", bars(w, 0, 0, 0, 0, 0, false), 0);
}

// Reference: Automatic starts from the middle of the clip. Were the middle frame a splice, the
// film is set up from another frame and still held.
static void automaticReference() {
  const auto t = fgs::automaticSampleTimes(100, 195);
  expect(t.size() == 7 && t.front() == 147, "automatic samples start in the middle", double(t.front()), 147);
  for (long s : t) expect(s >= 100 && s <= 195, "automatic sample inside the clip", double(s), 100);
  expect(fgs::automaticSampleTimes(5, 5).size() == 1, "automatic samples, one frame", 0, 1);
  expect(fgs::automaticSampleTimes(0, 100000).back() == 50048, "automatic samples stay near the middle", double(fgs::automaticSampleTimes(0, 100000).back()), 50048);
  const int w = 420, h = 300, radius = 16;
  for (bool splice : {false, true}) {
    std::vector<std::array<double, 2>> moves{{2, -3}, {-4, 1}, {5, 2}, {0, -5}, {-2, 4}, {3, 3}, {-5, -1}};
    std::vector<Gray> raw, edge;
    for (size_t i = 0; i < moves.size(); ++i) {
      raw.push_back(frame(w, h, moves[i][0], moves[i][1], unsigned(60 + i), 1.0, false));
      if (splice && i == 0) std::fill(raw[0].v.begin(), raw[0].v.end(), 0.02f);
      edge.push_back(raw.back());
      for (float& v : edge.back().v) v = fgs::perceptual(v);
    }
    std::vector<const Gray*> r, e;
    for (size_t i = 0; i < raw.size(); ++i) { r.push_back(&raw[i]); e.push_back(&edge[i]); }
    const bool use[4] = {true, true, true, true};
    const auto st = fgs::setupAutomatic(r, e, fgs::kTrackAutomatic, 2, use, radius);
    expect(splice ? st.profileSample != 0 : st.profileSample == 0, splice ? "spliced middle replaced" : "middle kept", st.profileSample, 0);
    const auto& held = moves[size_t(st.profileSample)];
    for (size_t i = splice ? 1 : 0; i < raw.size(); ++i) {
      const auto m = fgs::readFrame(raw[i], edge[i], st, use, radius);
      for (size_t a = 0; a < 2; ++a)
        expect(std::abs(m[a].value - (held[a] - moves[i][a])) < 0.5, "automatic reference holds the film", m[a].value, held[a] - moves[i][a]);
    }
  }
}

// One hole per frame: the frame lines must not pass for two more holes.
static void frameLinesAreNotHoles() {
  const int w = 480, h = 360, radius = 16;
  std::vector<Gray> frames;
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> noise(-1, 1);
  for (double dy : {0.0, 3.0, -2.0, 4.0, -3.0}) {
    Gray g;
    g.width = w; g.height = h; g.v.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const double line = std::min(1.0, box(12 + dy, 18 + dy, y) + box(344 + dy, 350 + dy, y));
        g.v[size_t(y) * w + x] = float((1 - line) * 0.6 + line * 0.02 + 0.01 * noise(rng));
      }
    frames.push_back(g);
  }
  std::vector<const Gray*> p;
  for (const Gray& g : frames) p.push_back(&g);
  const bool use[4] = {true, true, true, true};
  fgs::Setup st;
  st.geometry = fgs::detectGeometry(p, radius);
  st.strip.found = true;
  st.strip.pitch = 185;  // frame lines 332 apart: 1.8 spacings
  expect(fgs::holesAreFrameLines(p, st, use, radius), "frame lines taken for holes are caught", 0, 1);
  for (int pitch : {332, 166, 83}) {  // one, two and four holes per frame
    st.strip.pitch = pitch;
    expect(!fgs::holesAreFrameLines(p, st, use, radius), "real hole spacing is kept", pitch, 0);
  }
}

// Video black expands to zero in Resolve. The seven-pixel scanner border then
// has a stronger perceptual gradient than the moving aperture on all four sides.
static void scannerBorder() {
  Gray g;
  g.width = g.height = 200;
  g.v.resize(200 * 200);
  fgs::Geometry geo;
  geo.width = geo.height = 200;
  const bool use[] = {true, true, true, true};
  for (int side = 0; side < 4; ++side) {
    geo.found[side] = true;
    geo.center[side] = fgs::inward(side) > 0 ? 35 : 165;
  }
  for (int shift : {0, -4, 3}) {
    for (int y = 0; y < 200; ++y)
      for (int x = 0; x < 200; ++x) {
        const bool black = std::min({x, y, 199-x, 199-y}) < 7;
        const bool picture = x >= 35+shift && x < 165+shift && y >= 35+shift && y < 165+shift;
        g.v[y*200+x] = fgs::perceptual(black ? 0.f : picture ? 0.30f : 0.08f);
      }
    const auto m = fgs::measureEdges(g, geo, use, 51);
    for (int side = 0; side < 4; ++side) {
      const double want = geo.center[side] + shift;
      expect(std::abs(m.edge[side].position - want) < 0.01, "ignore fixed scanner border", m.edge[side].position, want);
    }
  }
}

static void verifyBoundary() {
  constexpr int w = 350, h = 240, jump = 27;
  Gray g, next;
  g.width = w; g.height = h; g.v.resize(w*h);
  std::mt19937 random(17);
  for (auto& v : g.v) v = float(random() % 1000) / 1000;
  next = g;
  for (int y = jump; y < h; ++y)
    for (int x = 0; x < w; ++x) next.v[y*w+x] = g.at(x,y-jump);
  fgs::Reading edge;
  edge.value = jump - 2;
  auto vote = [&]() { return fgs::confirmEndShift(g, next, edge, -2, 20, 2*h); };
  expect(vote() == edge.value, "confirmed boundary slip", vote(), edge.value);
  fgs::Reading split;
  split.disagree = true;
  split.a = -jump;
  split.b = jump - 2;
  const double chosen = fgs::confirmEndShift(g, next, split, -2, 20, 2*h);
  expect(chosen == split.b, "picture selects one of two borders", chosen, split.b);
  const double reverse = fgs::confirmEndShift(next, g, split, 0, 20, 2*h);
  expect(reverse == split.a, "opposite endpoint", reverse, split.a);
  edge.value = -jump;
  expect(!std::isfinite(vote()), "reject contradictory border", vote(), fgs::kNaN);
  edge.value = jump - 2;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w/2; ++x) next.v[y*w+x] = g.at(x,y);
  expect(!std::isfinite(vote()), "moving foreground cannot confirm slip", vote(), fgs::kNaN);

  std::fill(next.v.begin(), next.v.end(), 0.4f);
  expect(!std::isfinite(vote()), "blank neighbour cannot confirm slip", vote(), fgs::kNaN);
  fgs::Geometry geo;
  geo.width = w; geo.height = h;
  bool use[4] = {true,true,true,true};
  std::vector<const Gray*> samples{&g,&next};
  const auto trust = fgs::edgeTrust(samples, geo, {}, use, 12);
  expect(!trust[0] && !trust[1], "absent edges have no trusted axis", trust[0] || trust[1], 0);
}

static void largePerforations() {
  auto scan = [](int dx, int dy, bool both) {
    Gray g;
    g.width = 800; g.height = 600;
    g.v.assign(800*600, 0.35f);
    for (int y0 : {65, 460}) {
      if (y0 == 460 && !both) break;
      for (int y = y0; y < y0 + 64; ++y)
        for (int x = 640; x < 736; ++x) g.v[(y+dy)*800+x+dx] = 0.98f;
    }
    return g;
  };
  fgs::Strip s;
  s.found = true; s.side = fgs::kRight; s.radius = 45; s.pitch = 395;
  s.pair = fgs::largeHoles(scan(0,0,true),s.side);
  auto reading = fgs::readStrip(scan(-11,14,true),s,20);
  expect(reading[0].value == 11 && reading[1].value == -14, "two large holes", reading[0].value, 11);
  reading = fgs::readStrip(scan(-49,14,true),s,20);
  expect(!std::isfinite(reading[0].value), "out of range hole pair", reading[0].value, fgs::kNaN);
  auto tilted = scan(10, 0, true);
  const auto opposite = scan(-10, 0, true);
  std::copy_n(opposite.v.begin(), 800 * 300, tilted.v.begin());
  reading = fgs::readStrip(tilted, s, 20);
  expect(reading[0].value == 0, "tilted holes retain midpoint", reading[0].value, 0);
  auto damaged = scan(-11,14,true);
  for (int y = 100; y < 104; ++y)
    for (int x = 620; x < 750; ++x) damaged.v[y*800+x] = 0.25f;
  reading = fgs::readStrip(damaged,s,20);
  expect(std::abs(reading[1].value + 14) < 1, "scratched hole pair", reading[1].value, -14);
  reading = fgs::readStrip(scan(-11,14,false),s,20);
  expect(!std::isfinite(reading[0].value), "unpaired mark ignored", reading[0].value, fgs::kNaN);
}

static void softEdges() {
  // A hard gate with a rising picture behind it keeps its original location.
  std::vector<double> step(64, 0.2);
  for (int i = 32; i < 64; ++i) step[size_t(i)] = std::sqrt(0.4 + 0.018 * (i - 32));
  auto sharp = fgs::edgeInProfile(step, 0, fgs::kLeft, false);
  const double old = sharp.position;
  fgs::refineSoftEdge(step, 0, fgs::kLeft, false, sharp);
  expect(sharp.ok() && sharp.position == old, "sharp edge with a ramp", sharp.position, old);

  // Keep the position of a defocused aperture as its blur and subpixel phase change.
  for (int side : {fgs::kLeft, fgs::kRight, fgs::kTop, fgs::kBottom}) {
    for (bool bright : {false, true}) {
      for (double sigma : {3.5, 4.2, 5.0}) {
        for (double shift : {-11.65, -0.19, 0.0, 3.46, 13.89}) {
          const double centre = 64 + shift;
          const double sign = fgs::inward(side) * (bright ? -1 : 1);
          Gray g;
          g.width = g.height = 128;
          g.v.resize(128 * 128);
          for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x) {
              const double u = (fgs::vertical(side) ? x : y) + 0.5 - centre;
              g.v[y * 128 + x] = float(std::sqrt(0.25 + 0.24 * std::erf(sign * u / (sigma * std::sqrt(2.0)))));
            }
          const auto m = fgs::findEdge(g, side, 64, 32, bright, 20, 108, 128);
          expect(std::abs(m.position - centre) < 0.12, "soft edge centre", m.position, centre);
        }
      }
    }
  }
}

static void correlationOffsets() {
  // Exercise the first and last vector groups and the scalar tail. The
  // pattern slides by known whole samples with an exposure change.
  std::mt19937 rng(44);
  std::uniform_real_distribution<double> noise(-1, 1);
  for (int radius : {2, 4, 6, 7, 8, 11, 13, 19, 32, 51}) {
    const int length = 203;
    std::vector<double> ref(size_t(length + radius * 2));
    for (auto& x : ref) x = noise(rng);
    for (int offset = 0; offset <= radius * 2; ++offset) {
      std::vector<double> cur(length);
      for (int i = 0; i < length; ++i) cur[i] = 0.4 + 0.25 * ref[size_t(i + offset)];
      double quality = 0;
      const double shift = fgs::bestShift(ref, cur, radius, &quality);
      expect(std::abs(quality - 1) < 1e-10, "peak correlation", quality, 1);
      if (offset == 0 || offset == 2 * radius)
        expect(!std::isfinite(shift), "no peak outside search", shift, fgs::kNaN);
      else
        expect(std::abs(shift - (radius - offset)) < 0.03, "profile displacement", shift, radius - offset);
    }
    expect(!std::isfinite(fgs::bestShift(ref, std::vector<double>(length, 0.5), radius)),
           "uniform profile", 0, 0);
  }
  for (int size = 12; size <= 26; ++size) {
    Gray tiny;
    tiny.width = tiny.height = size;
    tiny.v.assign(size_t(size * size), 0.2f);
    for (int y = 0; y < size; ++y) tiny.v[size_t(y * size + 4)] = 0.9f;
    const auto g = fgs::detectGeometry<Gray>({&tiny}, 4);
    expect(!g.found[fgs::kLeft], "tiny scan without a usable margin", size, size);
  }
}

static void croppedPerforations() {
  const int w = 640, h = 480;
  auto scan = [&](int side, double dx, double dy, bool second = true) {
    Gray g;
    g.width = w;
    g.height = h;
    g.v.assign(size_t(w) * h, 0.26f);
    for (int y = 0; y < h; ++y) {
      const double hole = box(-9 + dy, 95 + dy, y) + (second ? box(358 + dy, 483 + dy, y) : 0.);
      for (int x = 0; x < w; ++x) {
        const double wall = side == fgs::kLeft ? box(-30, 85 + dx, x) : box(w - 85 + dx, w + 30, x);
        g.v[size_t(y)*w + x] += float(0.53 * wall * hole);
      }
    }
    return g;
  };
  const bool use[4] = {true, true, true, true};
  for (int side : {fgs::kLeft, fgs::kRight}) {
    std::vector<Gray> frames;
    for (double offset : {0., 3.25, -1.5, 5.75, -2.25}) frames.push_back(scan(side, offset, -offset));
    std::vector<const Gray*> views;
    for (const auto& f : frames) views.push_back(&f);
    const auto st = fgs::setupAutomatic(views, views, fgs::kTrackAutomatic, 2, use, 16);
    expect(st.strip.cropped && st.side == side, "cropped perforation pair", st.side, side);
    const auto r = fgs::readFrame(frames[1], frames[1], st, use, 16);
    expect(r[0].supported() && std::abs(r[0].value + 3.25) < 0.01, "inside walls of cropped holes", r[0].value, -3.25);
    expect(r[1].supported() && std::abs(r[1].value - 3.25) < 0.01, "facing edges of cropped holes", r[1].value, 3.25);
    for (double shift : {0., 3., -3.}) {
      // A sharp chip across part of the upper hole is stronger than the soft intact wall.
      Gray chipped = scan(side, shift, 0);
      const double wall = 85 + (side == fgs::kLeft ? shift : -shift);
      for (int y = 0; y < 95; ++y)
        for (int x = 0; x < w / 4; ++x) {
          const double v = y < 40 ? box(-30, wall - 10, x) : 0.5 * (1 + std::erf((wall - x - 0.5) / 4));
          chipped.v[size_t(y)*w + (side == fgs::kLeft ? x : w-1-x)] = float(0.26 + 0.53*v);
        }
      const auto m = fgs::readStrip(chipped, st.strip, 16);
      expect(m[0].supported() && std::abs(m[0].value + shift) < 0.3,
             "chip on a cropped perforation", m[0].value, -shift);
    }
    const Gray torn = scan(side, 0, 0, false);
    const auto lost = fgs::readStrip(torn, st.strip, 16);
    expect(!std::isfinite(lost[0].value) && !std::isfinite(lost[1].value),
           "a single bright patch is insufficient", lost[0].value, fgs::kNaN);
    views.back() = &torn;
    expect(!fgs::croppedSetup(views, views, side, 16).strip.found,
           "incomplete pair requires a full search", 0, 0);
    const auto far = fgs::readStrip(scan(side, 20, 0), st.strip, 16);
    expect(!std::isfinite(far[0].value), "cropped holes respect the search limit", far[0].value, fgs::kNaN);

    // A long tear leaves a perfectly straight but displaced wall. The
    // other perforation and both edges of the picture still agree.
    auto gate = [&](int dx, bool damage, bool border, int extra = 0) {
      Gray g = scan(side, dx, 0);
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
          const int u = side == fgs::kLeft ? x - dx : w - 1 - x + dx;
          float& v = g.v[size_t(y)*w + x];
          if (damage && y < 95 && u >= 77 && u < 85) v = 0.26f;
          if (u >= 93 && u < 586 + extra)
            v = std::abs(y - 40) <= 4 || std::abs(y - 426) <= 4 ? 0.12f : 0.53f;
          if (border && u >= 607 + extra) v = 0.69f;
        }
      return g;
    };
    frames.clear();
    views.clear();
    for (int dx : {0, -2, 5, -4, 3}) frames.push_back(gate(dx, false, true));
    for (const auto& f : frames) views.push_back(&f);
    const auto setup = [&](const bool enabled[4]) {
      return fgs::setupAutomatic(views, views, fgs::kTrackAutomatic, 2, enabled, 16);
    };
    const auto paired = setup(use);
    expect(paired.strip.cropped && paired.lines.found, "gate beside cropped holes", paired.lines.found, 1);
    const int sign = side == fgs::kLeft ? 1 : -1;
    const auto chipped = gate(3, true, true);
    const auto position = [&](const Gray& g, const fgs::Setup& s) {
      return fgs::readStrip(g, s.strip, 16)[0].value;
    };
    const double held = position(chipped, paired);
    expect(std::abs(held + 3) < 0.01, "aperture confirms intact wall", held, -3);
    bool one[4] = {true, true, true, true};
    one[1-side] = false;
    const double single = position(chipped, setup(one)), holeOnly = -3 + 4*sign;
    expect(std::abs(single - holeOnly) < 0.01, "disabled opposite edge", single, holeOnly);
    for (const Gray& missing : {gate(3, true, false), gate(3, true, true, -18)}) {
      const double x = position(missing, paired);
      expect(std::abs(x - holeOnly) < 0.01, "missing or unrelated opposite edge", x, holeOnly);
    }
    frames.back() = gate(3, false, false);
    const double unconfirmed = position(chipped, setup(use));
    expect(std::abs(unconfirmed - holeOnly) < 0.01, "border required on all sample frames", unconfirmed, holeOnly);
  }
}

static void fadedOppositeEdge() {
  Gray g;
  g.width = 720;
  g.height = 480;
  g.v.resize(size_t(g.width) * g.height, 0.15f);
  for (int y = 0; y < g.height; ++y)
    for (int x = 0; x < g.width; ++x)
      g.v[size_t(y)*g.width + x] += float(0.12 * box(22, 696.5, x));
  fgs::Geometry geo;
  geo.width = g.width;
  geo.height = g.height;
  geo.found[0] = geo.found[1] = true;
  geo.center[0] = 20;
  geo.center[1] = 695;
  const bool both[4] = {true, true, false, false}, one[4] = {true, false, false, false};
  fgs::EdgeSet ref, here;
  ref.edge[0] = {20, 0.12, 1., 1.};
  ref.edge[1] = {695, 0.12, 1., 0.7};
  here.edge[0] = {22, 0.12, 1., 1.};
  fgs::recoverOppositeEdge(g, geo, ref, one, 18, 0, here);
  expect(!here.edge[1].ok(), "respect disabled edge", 0, 0);
  fgs::recoverOppositeEdge(g, geo, ref, both, 18, 0, here);
  expect(std::abs(here.edge[1].position - 696.5) < 0.01, "confirmed opposite edge", here.edge[1].position, 696.5);
  here.edge[1] = {};
  here.edge[0].position = 28.;
  fgs::recoverOppositeEdge(g, geo, ref, both, 18, 0, here);
  expect(!here.edge[1].ok(), "exclude conflicting fallback transition", 0, 0);
}

static void broadAperture() {
  constexpr int w = 1024, h = 768;
  auto ramp = [](double d) { return std::clamp(0.5 + d/10., 0., 1.); };
  auto scan = [=](double shift) {
    Gray g;
    g.width = w; g.height = h;
    g.v.resize(size_t(w)*h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const double v = ramp(x + .5 - 102. - shift) * ramp(y + .5 - 69. + shift) * ramp(689. - shift - y - .5);
        g.v[size_t(y)*w+x] = float(0.25 + 0.32*v);
      }
    return g;
  };
  std::vector<Gray> scans;
  for (double shift : {0., 2.25, -3.5, 4.75, 0.5}) scans.push_back(scan(shift));
  std::vector<const Gray*> views;
  for (const auto& f : scans) views.push_back(&f);
  bool use[4] = {true,true,true,true};
  fgs::Setup setup;
  fgs::considerBroadAperture(setup, views, use, 26);
  expect(setup.geometry.broad[0] && setup.geometry.broad[2] && setup.geometry.broad[3],
         "soft surround confirmed on three sides", 0, 0);
  const auto d = fgs::readFrame(scans[1], scans[1], setup, use, 26);
  expect(std::abs(d[0].value + 2.25) < 0.15, "wide border X", d[0].value, -2.25);
  expect(std::abs(d[1].value - 2.25) < 0.15, "wide border Y", d[1].value, 2.25);
  for (double shift : {-24., 24.}) {
    const auto far = fgs::readEdges(scan(shift), setup.geometry, setup.reference, use, 26);
    expect(std::abs(far[0].value + shift) < 0.15, "soft edge near X search limit", far[0].value, -shift);
    expect(std::abs(far[1].value - shift) < 0.15, "soft edge near Y search limit", far[1].value, shift);
  }
  fgs::Setup flat;
  for (int side : {0, 2, 3}) flat.geometry.padPos[side] = setup.geometry.center[side];
  fgs::Setup still = flat;
  fgs::considerBroadAperture(flat, views, use, 26);
  expect(flat.geometry.broad[0], "moving flat surround", 0, 0);
  std::vector<const Gray*> same(views.size(), views.front());
  fgs::considerBroadAperture(still, same, use, 26);
  expect(!still.geometry.broad[0], "stationary soft padding", 0, 0);
  fgs::Setup two;
  two.trusted[0] = two.trusted[1] = false;
  use[0] = false;
  fgs::considerBroadAperture(two, views, use, 26);
  expect(!two.trusted[0] && !two.trusted[1], "disabled side cannot confirm an aperture", 0, 0);
  use[0] = true;
  for (Gray& g : scans) {
    for (int y = 0; y < h; ++y)
      std::fill_n(g.v.data() + size_t(y)*w, 95, (y & 32) ? 0.75f : 0.25f);
  }
  fgs::considerBroadAperture(two, views, use, 26);
  expect(!two.trusted[0] && !two.trusted[1], "content outside a soft transition", 0, 0);
}

// A soft aperture that only moves vertically on the samples: the soft side edges must not
// switch on a horizontal axis the normal search left untrusted (on one reel,
// faint side edges in a dark scene added up to 0.5 px of horizontal noise).
static void softApertureStillAxis() {
  constexpr int w = 1024, h = 768;
  auto ramp = [](double d) { return std::clamp(0.5 + d/10., 0., 1.); };
  auto scan = [=](double dx, double dy) {
    Gray g;
    g.width = w; g.height = h;
    g.v.resize(size_t(w)*h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const double v = ramp(x + .5 - 102. - dx) * ramp(y + .5 - 69. + dy) * ramp(689. - dy - y - .5);
        g.v[size_t(y)*w+x] = float(0.25 + 0.32*v);
      }
    return g;
  };
  std::vector<Gray> scans;
  const double xs[] = {0., 0.3, -0.2, 0.4, -0.1}, ys[] = {0., 2.25, -3.5, 4.75, 0.5};
  for (int i = 0; i < 5; ++i) scans.push_back(scan(xs[i], ys[i]));
  std::vector<const Gray*> views;
  for (const auto& f : scans) views.push_back(&f);
  bool use[4] = {true,true,true,true};
  fgs::Setup vertical;
  vertical.trusted[0] = false;
  vertical.trusted[1] = true;
  fgs::considerBroadAperture(vertical, views, use, 26);
  expect(vertical.geometry.broad[0] && vertical.trusted[1], "soft aperture moving vertically", vertical.trusted[1], 1);
  expect(!vertical.trusted[0], "still horizontal axis left untrusted", vertical.trusted[0], 0);
  fgs::Setup both;
  both.trusted[0] = both.trusted[1] = true;
  fgs::considerBroadAperture(both, views, use, 26);
  expect(both.trusted[0] && both.trusted[1], "trusted axis kept without motion", both.trusted[0], 1);
}

static void croppedMargin() {
  constexpr int w = 960, h = 720, radius = 24;
  auto base = [=] {
    fgs::Setup st;
    auto& geo = st.geometry;
    geo.width = w; geo.height = h;
    geo.found[2] = geo.found[3] = true;
    geo.center[2] = 20; geo.center[3] = h-20;
    st.trusted[0] = false;
    st.trusted[1] = true;
    return st;
  };
  std::vector<Gray> scans;
  for (double depth : {7., 9.25, 11.5, 4.75, 5.5}) {
    Gray g;
    g.width = w; g.height = h;
    g.v.resize(size_t(w)*h, 0.5f);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < 20; ++x)
        g.v[size_t(y)*w + x] -= float(0.2 * box(0, depth, x));
    scans.push_back(std::move(g));
  }
  std::vector<const Gray*> frames;
  for (auto& scan : scans) frames.push_back(&scan);
  const bool use[4] = {true,true,true,true};
  auto st = base();
  fgs::considerMargins(st, frames, use, radius);
  expect(st.geometry.margin[0] && st.trusted[0], "narrow margin seen across the samples", 0, 0);
  const auto r = fgs::readFrame(scans[1], scans[1], st, use, radius);
  expect(std::abs(r[0].value + 2.25) < 0.01, "narrow moving border", r[0].value, -2.25);
  for (Gray& g : scans)
    for (int y = 0; y < h; ++y)
      std::reverse(g.v.begin() + size_t(y)*w, g.v.begin() + size_t(y+1)*w);
  st = base();
  st.geometry.found[1] = true;
  st.geometry.center[1] = w-7;
  fgs::considerMargins(st, frames, use, radius);
  expect(st.geometry.margin[1] && st.trusted[0], "recover incomplete right line", 0, 0);
  const auto right = fgs::readFrame(scans[1], scans[1], st, use, radius);
  expect(std::abs(right[0].value - 2.25) < 0.01, "right margin movement", right[0].value, 2.25);
  st = base();
  st.geometry.found[1] = true;
  st.geometry.center[1] = w-24;
  fgs::considerMargins(st, frames, use, radius);
  expect(!st.trusted[0], "unrelated right margin", 0, 0);
  st = base();
  std::fill(frames.begin(), frames.end(), &scans.front());
  fgs::considerMargins(st, frames, use, radius);
  expect(!st.trusted[0], "stationary raster boundary", 0, 0);
}

// A scan can end inside the search area. In each corner test positive,
// negative and zero displacement for a patch and both single-axis modes.
static void borderRegions() {
  constexpr int w = 320, h = 240;
  auto view = [=](int sx, int sy) {
    Gray g;
    g.width = w; g.height = h;
    g.v.resize(size_t(w)*h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        bool inside = x >= 9+sx && x < w-9+sx && y >= 9+sy && y < h-9+sy;
        g.v[size_t(y)*w+x] = inside ? 0.8f : 0.18f;
      }
    return g;
  };
  const Gray ref = view(0, 0);
  for (double x : {0.03, 0.97})
    for (double y : {0.04, 0.96})
      for (int mode : {1, 2, 3}) {
        const auto reg = fgs::detectCustomRegion(ref, {true, x, y, 12., mode});
        expect(reg.found, "region at edge of raster", reg.found, 1.);
        for (int dx : {-3, 0, 3})
          for (int dy : {-3, 0, 3}) {
            const auto r = fgs::measureCustomRegion(view(dx, dy), reg, 10);
            if (mode != 2) expect(std::abs(r.dx + dx) < 0.05, "partially visible region X", r.dx, -dx);
            if (mode != 3) expect(std::abs(r.dy + dy) < 0.05, "partially visible region Y", r.dy, -dy);
          }
      }
}

static void customRotationPivot() {
  fgs::Setup st;
  st.track = fgs::kTrackCustom;
  st.geometry.width = 1000;
  st.geometry.height = 600;
  for (auto& reg : st.regions) {
    reg.found = true;
    reg.mode = 1;
    reg.cx = 100;
  }
  st.regions[0].cy = 50;
  st.regions[1].cy = 350;
  auto check = [&](int axis, double value, double strength, double angle, double target) {
    const double shift = fgs::appliedShift(st, axis, value, strength, angle);
    expect(std::abs(shift - target) < 1e-9, "custom rotation pivot", shift, target);
  };
  // Pure rotation around (500, 300) moves the midpoint (100, 200).
  // Undo that motion, leaving only the chosen translation at the centre.
  for (double a : {-0.02, 0.0, 0.02}) {
    const double x = 400 * (std::cos(a) - 1) + 100 * std::sin(a);
    const double y = 100 * (std::cos(a) - 1) - 400 * std::sin(a);
    check(0, x + 4, 1, a, 4);
    check(1, y - 3, 1, a, -3);
    check(0, 2 * x + 4, 0.5, a, 2);
    check(1, fgs::kNaN, 1, a, 0);
  }
  st.regions[1].mode = 2;
  check(0, 2, 1, .01, 2 + 400 * (1 - std::cos(.01)) - 250 * std::sin(.01));
  st.regions[0].mode = 2;
  check(0, 2, 1, .01, 2);  // Horizontal follows the automatic frame edges.
  st.regions[1].cx = 900;
  st.regions[1].cy = 550;
  check(1, 5, 0.5, .01, 2.5);
  st.regions[1].found = false;
  check(1, 5, 0.5, .01, 2.5);
}

static void sideBands() {
  constexpr int w = 1440, h = 780, radius = 36;
  const bool use[4] = {true, true, true, true};
  auto frame = [=](int shift, int pinch, bool broken = false) {
    Gray g;
    g.width = w; g.height = h;
    g.v.resize(size_t(w)*h);
    const int l = 80 + shift + pinch, r = w - 75 + shift - pinch;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const bool outer = (x < l-25 && (!broken || (y > h*2/5 && y < h*3/5))) || x >= r+18;
        g.v[size_t(y)*w+x] = outer ? .75f : x < l || x >= r ? .2f : .5f;
      }
    return g;
  };
  auto setup = [=] {
    fgs::Setup st;
    auto& g = st.geometry;
    g.width = w; g.height = h;
    g.center[0] = 80.; g.center[1] = w - 75.;
    g.center[2] = 30.; g.center[3] = h - 30.;
    for (auto& side : g.found) side = true;
    st.trusted[0] = st.trusted[1] = true;
    return st;
  };
  const auto ref = frame(0, 0), a = frame(2, 4), b = frame(-3, 5), damaged = frame(0, 0, true);
  const std::vector<const Gray*> frames{&ref, &a, &b};
  auto st = setup();
  st.reference = fgs::measureEdges(ref, st.geometry, use, radius);
  fgs::considerSideBands(st, frames, use, radius);
  expect(!fgs::sideBand(ref, st.geometry, fgs::kTop, radius).outer.ok(), "no side band on frame lines", 0, 0);
  expect(st.geometry.band[0].inner.ok() && st.geometry.band[1].inner.ok(), "two dark side bands", 0, 0);
  for (int dx : {-8, 0, 7})
    for (int pinch : {-19, 0, 20}) {
      const auto r = fgs::readEdges(frame(dx, pinch), st.geometry, st.reference, use, radius);
      expect(r[0].supported() && std::abs(r[0].value + dx) < .01, "changing aperture width", r[0].value, -dx);
    }
  for (const auto& bad : {std::vector<const Gray*>{&ref, &a, &damaged}, std::vector<const Gray*>{&ref, &ref, &ref}}) {
    auto other = setup();
    fgs::considerSideBands(other, bad, use, radius);
    expect(!other.geometry.band[0].outer.ok(), "partial or stationary border rejected", 0, 0);
  }
  auto disabled = setup();
  const bool one[4] = {false, true, true, true};
  fgs::considerSideBands(disabled, frames, one, radius);
  expect(!disabled.geometry.band[1].outer.ok(), "disabled side ignored", 0, 0);
}

static Gray qualificationFrame(int width, int height, double dx, double dy, int time, bool sparse, bool cropped) {
  Gray g{0, 0, width, height, std::vector<float>(size_t(width) * height)};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const double content = 0.4 + 0.12 * std::sin((x + 2 * y + 9 * time) / 34.0)
                                 + 0.07 * std::sin((x - 2 * y - 4 * time) / 73.0);
      const double picture = box(116 + dx, width - 112 + dx, x) * box(64 + dy, height - 65 + dy, y);
      double value = cropped ? content : 0.045 * (1 - picture) + picture * content;
      if (sparse) {
        const double hole = box(36 + dx, 86 + dx, x) *
          (box(64 + dy, 117 + dy, y) + box(height - 118 + dy, height - 65 + dy, y));
        value = value * (1 - hole) + 0.88 * hole;
      }
      g.v[size_t(y) * width + x] = float(value);
    }
  }
  return g;
}

static void qualifyAutomatic(bool sparse, bool cropped, bool badFirst) {
  const int w = 640, h = 440, n = 18, radius = 16;
  const bool sides[] = {true, true, true, true};
  std::vector<Gray> frames;
  std::vector<std::array<double, 2>> motion;
  for (int i = 0; i < n; ++i) {
    motion.push_back({double(i * 7 % 17 - 8), double(i * 13 % 39 - 19)});
    if (sparse) motion.back()[1] *= .6;
    if (i == 0) motion.back() = {0, 0};
    frames.push_back(qualificationFrame(w, h, motion.back()[0], motion.back()[1], i, sparse, cropped));
  }
  if (badFirst) std::fill(frames.front().v.begin(), frames.front().v.end(), 0.02f);
  std::vector<Gray> edges = frames;
  for (auto& edge : edges) for (auto& v : edge.v) v = fgs::perceptual(v);
  const auto times = fgs::automaticSampleTimes(0, n - 1);
  std::vector<const Gray*> raw, views;
  for (const long t : times) {
    raw.push_back(&frames[size_t(t)]);
    views.push_back(&edges[size_t(t)]);
  }
  const auto track = fgs::setupAutomatic(raw, views, fgs::kTrackAutomatic, 2, sides, radius);
  if (cropped) {
    expect(!track.strip.found, "picture-only footage has no perforations", track.strip.found, 0);
    expect(!track.trusted[0] && !track.trusted[1], "picture motion without film margins is preserved", 0, 0);
    return;
  }
  const auto anchor = size_t(times.at(size_t(track.profileSample)));
  expect(!badFirst || anchor != 0, "an unreadable first frame is skipped", double(anchor), 0);
  expect(track.trusted[0] && track.trusted[1], "both axes can be measured", 0, 0);
  double maximum = 0;
  for (int i = badFirst ? 1 : 0; i < n; ++i) {
    const auto corrections = fgs::readFrame(frames[i], edges[i], track, sides, radius);
    for (int a = 0; a < 2; ++a) {
      const double desired = motion[anchor][a] - motion[i][a];
      expect(std::isfinite(corrections[a].value), "known motion has a correction", corrections[a].value, desired);
      maximum = std::max(maximum, std::abs(desired - corrections[a].value));
    }
  }
  std::printf("  automatic %s%s: maximum error %.3f px\n", sparse ? "sparse perforations" : "wide edge search",
              badFirst ? " after unreadable first frame" : "", maximum);
  expect(maximum < 0.6, "Automatic fits measured motion", maximum, 0.6);
}

// A sideways gate slip on perforated film: the holes jump 17 px and the picture lands 1.2 px
// further. followSlip adds that change at the slip and hands it back over K frames; without a
// slip, or without agreeing sides, it adds nothing.
static void sidewaysGateSlip() {
  const int K = 6, slip = 20;
  std::vector<fgs::Reading> clip(40);
  for (int i = 0; i < 40; ++i) {
    const double holes = i < slip ? -16.5 + 0.2 * (i % 3) : 0.3 - 0.2 * (i % 2);
    const double offset = i < slip ? -0.8 : 0.4;
    clip[size_t(i)].value = holes;
    clip[size_t(i)].sides = holes + offset + 0.05 * ((i * 7) % 3 - 1);
  }
  auto at = [&](int t, const std::vector<fgs::Reading>& c) {
    std::vector<fgs::Reading> win;
    for (int j = -2 * K + 1; j <= K - 1; ++j) win.push_back(t + j >= 0 && t + j < int(c.size()) ? c[size_t(t + j)] : fgs::outsideClip());
    return fgs::followSlip(win, K, fgs::slipThreshold(2048));
  };
  expect(std::abs(at(slip - 1, clip)) < 1e-9, "no change before the slip", at(slip - 1, clip), 0);
  expect(std::abs(at(slip, clip) - 1.2) < 0.1, "picture followed at the slip", at(slip, clip), 1.2);
  expect(std::abs(at(slip + 3, clip) - 0.6) < 0.1, "handed back after the slip", at(slip + 3, clip), 0.6);
  expect(std::abs(at(slip + K, clip)) < 1e-9, "holes alone again K frames on", at(slip + K, clip), 0);
  auto noSides = clip;
  for (auto& r : noSides) r.sides = fgs::kNaN;
  expect(std::abs(at(slip, noSides)) < 1e-9, "no agreeing sides: holes alone", at(slip, noSides), 0);
  auto noSlip = clip;
  for (int i = slip; i < 40; ++i) noSlip[size_t(i)].value -= 16.0, noSlip[size_t(i)].sides -= 16.0;
  expect(std::abs(at(slip, noSlip)) < 1e-9, "no slip: holes alone", at(slip, noSlip), 0);
}

// Fast weave at the start of a clip, measured on one edge (steam-whistle): frame 1 is blurred
// and reads a little fainter than a lone edge may be; frame 0 is far from the frames after it.
static void fastWeaveAtClipStart() {
  const int K = 6;
  const double truth[14] = {7.6, 17.6, 24.3, 24.3, 27.8, 24.2, 11.6, 11.6, -0.9, -10.6, -10.6, -18.2, -24.3, -24.3};
  std::vector<fgs::Reading> clip(14);
  for (int i = 0; i < 14; ++i) clip[size_t(i)].value = truth[i], clip[size_t(i)].quality = 0.67;
  clip[1].value = fgs::kNaN; clip[1].weak = truth[1]; clip[1].quality = 0.47;
  auto at = [&](int t, const std::vector<fgs::Reading>& c) {
    std::vector<fgs::Reading> win;
    for (int j = -K; j <= K; ++j) win.push_back(t + j >= 0 && t + j < int(c.size()) ? c[size_t(t + j)] : fgs::outsideClip());
    return fgs::resolveReading(win, K, fgs::spikeThreshold(1440));
  };
  expect(at(1, clip) == truth[1], "faint edge kept when a clear neighbour confirms it", at(1, clip), truth[1]);
  expect(at(0, clip) == truth[0], "first frame kept when it continues the next frames' movement", at(0, clip), truth[0]);
  auto stray = clip;
  stray[1].weak = -10.0;
  expect(std::isnan(at(1, stray)), "faint edge far from the frames around dropped", at(1, stray), 0);
  auto cut = clip;
  cut[0].value = -9.0;
  expect(std::isnan(at(0, cut)), "first frame off the movement dropped", at(0, cut), 0);
  auto noWeak = clip;
  noWeak[1].weak = fgs::kNaN;
  expect(std::isnan(at(0, noWeak)), "first frame unconfirmed without the next frame", at(0, noWeak), 0);
}

// Edge print beside a perforation: a mark touching one hole pulls that hole's match
// sideways. The other holes on the frame match their reference far better; the marked one is
// left out.
static void markBesideHole() {
  constexpr int w = 420, h = 300, radius = 16;
  auto scan = [=](double dx, bool mark) {
    Gray image = frame(w, h, dx, 0, 101, 1., false);
    for (int y = 0; y < h; ++y) {
      double holes = 0;
      for (int k = -1; k <= h / 60; ++k) holes += box(k * 60 + 12, k * 60 + 32, y);
      for (int x = 0; x < 55; ++x) {
        double v = 0.55 + 0.4 * box(20 + dx, 44 + dx, x) * holes;
        // A light mark touching one hole's outer wall makes that hole look wider.
        if (mark && y >= 128 && y < 156 && x >= 15 + dx && x < 20 + dx) v = 0.95;
        image.v[size_t(y) * w + x] = float(v);
      }
    }
    return image;
  };
  const Gray ref = scan(0, false), cur = scan(3, true);
  fgs::Geometry geo;
  fgs::Strip s;
  s.found = true; s.side = fgs::kLeft; s.pitch = 60; s.brightHoles = true;
  s.x0 = 0; s.x1 = 55; s.hole0 = 20; s.hole1 = 44;
  s.y0 = radius; s.y1 = h - radius; s.radius = radius;
  s.rows = fgs::rowProfile(ref, s.hole0, s.hole1, 0, h);
  fgs::buildHolePatches(s, ref, geo, fgs::kLeft, radius);
  const auto m = fgs::measureHolePatchesX(cur, s, 0.);
  double worst = 0;
  for (auto [dx, y] : m) worst = std::max(worst, std::abs(dx - 3));
  expect(m.size() >= 2 && worst < 0.3, "hole with a mark beside it left out", worst, 0);
}

int main() {
  qualifyAutomatic(false, false, false);
  qualifyAutomatic(true, false, false);
  qualifyAutomatic(false, false, true);
  qualifyAutomatic(true, false, true);
  qualifyAutomatic(false, true, false);
  sideBands();
  borderRegions();
  customRotationPivot();
  correlationOffsets();
  softEdges();
  largePerforations();
  croppedPerforations();
  broadAperture();
  softApertureStillAxis();
  croppedMargin();
  fadedOppositeEdge();
  verifyBoundary();
  scannerBorder();
  frameLinesAreNotHoles();
  automaticReference();
  blackBarWarning();
  clippedPerforationFallback();
  thinFrameLineNearCrop();
  neighbourFrameLines();
  brightNeighbourBelow();
  pairedApertureMidpoint();
  lineSpacing();
  preferVerifiedPictureEdge();
  pairedHoleAlignment();
  pairedWallSearch();
  missingWallChecks();
  pairedPerforationWallLoss();
  sidewaysGateSlip();
  fastWeaveAtClipStart();
  markBesideHole();
  run("dark surround", false, false);
  run("bright surround", true, false);
  run("dark scene in the middle", false, true);
  std::vector<double> v{1, fgs::kNaN, fgs::kNaN, 4};
  expect(std::abs(fgs::bridge(v, 1) - 2) < 1e-9, "bridge", fgs::bridge(v, 1), 2);
  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
