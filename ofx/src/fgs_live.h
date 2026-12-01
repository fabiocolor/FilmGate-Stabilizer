// FilmGate Stabilizer live tracking: measures gate weave inside the plugin, with no analysis file.
// Host independent, so the tests drive exactly this code.
//
// Frame edges: the edges of the exposed frame are found automatically on a few frames of the
// clip (picture content averages out, the physical edge stays), then each frame's edge
// positions are compared with the reference frame's.
// Perforations: the strip of film outside the picture on one side is compared with the same
// strip of the reference frame, using its row profile (the holes) for vertical movement and
// the hole edges for horizontal movement.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>
#ifdef FGS_DEBUG
#include <cstdio>
#define FGS_LOG(...) std::fprintf(stderr, __VA_ARGS__)
#else
#define FGS_LOG(...)
#endif

namespace fgs {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Luma, top-down rows. A crop of a larger picture keeps its origin so callers can use
// full-picture coordinates.
struct Gray {
  int x0 = 0, y0 = 0, width = 0, height = 0;
  std::vector<float> v;
  float at(int x, int y) const { return v[size_t(y - y0) * width + (x - x0)]; }
  bool contains(int x, int y) const { return x >= x0 && y >= y0 && x < x0 + width && y < y0 + height; }
};

enum Side { kLeft = 0, kRight = 1, kTop = 2, kBottom = 3 };
inline bool vertical(int side) { return side < 2; }  // a left or right edge is a vertical line

// A measured edge: position across the edge, and the strength of the transition.
struct Edge {
  double position = kNaN, strength = 0;
  double fit = 0;  // share of the clear sections that lie on the fitted line
  bool ok() const { return std::isfinite(position); }
};

// Average luma across an edge, along the band [lo, hi) of the other coordinate.
// Returns values for positions first..first+n-1 across the edge.
template <class G>
std::vector<double> crossProfile(const G& g, int side, int first, int n, int lo, int hi) {
  std::vector<double> p(n, 0.0);
  const int step = std::max(1, (hi - lo) / 240);
  int lines = 0;
  for (int q = lo; q < hi; q += step) {
    for (int k = 0; k < n; ++k) p[size_t(k)] += vertical(side) ? g.at(first + k, q) : g.at(q, first + k);
    ++lines;
  }
  if (lines) for (auto& v : p) v /= lines;
  return p;
}

// Frame edges are measured on the square root of luma. Hosts send either the scan's own
// encoding or linear light; in linear light a dim edge almost vanishes next to bright picture.
// The square root keeps both cases close to an encoded image. Perforations are compared as
// sent: their holes are bright, and compressing the highlights blurs the hole pattern.
inline float perceptual(float v) { return v > 0.f ? std::sqrt(v) : 0.f; }

// Signed slope pointing into the picture: positive where luma rises towards the picture
// (dark surround). `bright` flips it for a bright surround.
inline double inward(int side) { return side == kLeft || side == kTop ? 1.0 : -1.0; }

// Edge in one averaged profile `p` (positions first..first+n-1): strongest slope of the
// given polarity, subpixel by parabola. Positions are continuous (pixel x covers [x, x+1)).
inline Edge edgeInProfile(const std::vector<double>& p, int first, int side, bool bright) {
  Edge e;
  const int n = int(p.size());
  if (n < 7) return e;
  const double sign = inward(side) * (bright ? -1.0 : 1.0);
  std::vector<double> d(size_t(n - 4));
  for (int k = 0; k < n - 4; ++k) d[size_t(k)] = sign * (p[size_t(k + 4)] - p[size_t(k)]);
  int best = 1;
  for (int k = 2; k < int(d.size()) - 1; ++k)
    if (d[size_t(k)] > d[size_t(best)]) best = k;
  if (d[size_t(best)] <= 0) return e;
  // The 4-pixel slope only locates the edge. Its position is the centre of mass of the
  // 1-pixel slope around it, exact for a sharp edge and the half-way point of a soft one.
  // The step between pixels k and k+1 lies at first + k + 1.
  double sum = 0, moment = 0;
  for (int k = std::max(0, best - 2); k <= std::min(n - 2, best + 5); ++k) {
    const double s1 = sign * (p[size_t(k + 1)] - p[size_t(k)]);
    if (s1 <= 0) continue;
    sum += s1;
    moment += s1 * (first + k + 1);
  }
  if (sum <= 0) return e;
  e.position = moment / sum;
  e.strength = d[size_t(best)];
  return e;
}

inline double median(std::vector<double> v) {
  if (v.empty()) return kNaN;
  const size_t m = v.size() / 2;
  std::nth_element(v.begin(), v.begin() + long(m), v.end());
  return v[m];
}

// Edge of the given polarity within center +- radius. The band along the edge is split into
// short sections; each section gives a position and the median is kept, so picture content
// touching the edge in a few places does not pull it.
template <class G>
Edge findEdge(const G& g, int side, double center, int radius, bool bright, int lo, int hi) {
  Edge e;
  const int c = int(std::lround(center));
  const int limit = vertical(side) ? g.width : g.height;
  const int origin = vertical(side) ? g.x0 : g.y0;
  // The search window is cropped at the picture border: an edge can sit close to it.
  const int first = std::max(origin, c - radius - 2);
  const int n = std::min(origin + limit, c + radius + 3) - first;
  if (n < 9 || c < origin || c >= origin + limit || hi - lo < 8) return e;
  const int sections = std::max(1, std::min(24, (hi - lo) / 8));
  std::vector<double> pos, str, at;
  for (int s = 0; s < sections; ++s) {
    const int a = lo + (hi - lo) * s / sections, b = lo + (hi - lo) * (s + 1) / sections;
    const Edge part = edgeInProfile(crossProfile(g, side, first, n, a, b), first, side, bright);
    if (part.ok()) { pos.push_back(part.position); str.push_back(part.strength); at.push_back(0.5 * (a + b)); }
  }
  if (pos.empty()) return e;
  // Only sections with a clear transition count: an edge may be visible along part of its
  // length only (above a dark roof, beside a dark subject).
  std::vector<double> sorted = str;
  std::sort(sorted.begin(), sorted.end());
  const double clear = 0.35 * sorted[size_t(0.9 * (sorted.size() - 1))];
  std::vector<double> kept, keptStr, keptAt;
  for (size_t k = 0; k < pos.size(); ++k)
    if (str[k] >= clear) { kept.push_back(pos[k]); keptStr.push_back(str[k]); keptAt.push_back(at[k]); }
  if (int(kept.size()) < std::max(2, sections / 4)) return e;
  // A frame edge is a straight line, though not always exactly upright (the film can sit at a
  // slight angle). Fit a line to the sections, drop sections far from it and fit again. A
  // picture detail inside the search area lies off the line in most sections, so it cannot
  // take over the measurement.
  const double centre = 0.5 * (lo + hi);
  auto fit = [&](const std::vector<char>& use, double& a0, double& a1) {
    double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t k = 0; k < kept.size(); ++k) if (use[k]) {
      const double x = keptAt[k] - centre;
      sw += 1; sx += x; sy += kept[k]; sxx += x * x; sxy += x * kept[k];
    }
    const double det = sw * sxx - sx * sx;
    a1 = det > 1e-9 ? (sw * sxy - sx * sy) / det : 0.0;
    a0 = sw > 0 ? (sy - a1 * sx) / sw : kNaN;
  };
  std::vector<char> use(kept.size(), 1);
  double a0, a1;
  const double mid = median(kept);
  for (size_t k = 0; k < kept.size(); ++k) use[k] = std::abs(kept[k] - mid) <= 4.0 + 0.02 * std::abs(keptAt[k] - centre);
  fit(use, a0, a1);
  int agree = 0;
  for (size_t k = 0; k < kept.size(); ++k) { use[k] = std::abs(kept[k] - (a0 + a1 * (keptAt[k] - centre))) <= 1.5; agree += use[k]; }
  if (agree * 10 < int(kept.size()) * 6 || agree < 2) return e;
  fit(use, a0, a1);
  if (std::abs(a1) > 0.05) return e;  // steeper than about 3 degrees: not a frame edge
  const double typical = median(keptStr);
  e.position = a0;
  e.fit = double(agree) / double(kept.size());
  e.strength = typical;
  return e;
}

// Where the frame edges are, and what they look like on the reference frame.
struct Geometry {
  bool found[4] = {false, false, false, false};
  bool bright[4] = {false, false, false, false};
  double center[4] = {kNaN, kNaN, kNaN, kNaN};  // left, right, top, bottom
  int width = 0, height = 0;
  // The band along each edge that is measured (the middle of the edge, away from corners).
  int lo(int side) const { const int n = vertical(side) ? height : width; return n / 5; }
  int hi(int side) const { const int n = vertical(side) ? height : width; return n - n / 5; }
};

// Finds each frame edge from a few frames of the clip. On each side, the outer 35% of the
// reference frame is searched for transitions. A transition counts only if every other sample
// frame shows one of the same polarity within the search distance (picture content changes,
// the physical edge stays). Of those, the one nearest the middle is the edge of the picture;
// outer ones are the film edge, perforations or the scanner mask.
template <class G>
Geometry detectGeometry(const std::vector<const G*>& frames, int radius) {
  Geometry geo;
  if (frames.empty()) return geo;
  const G& ref = *frames.front();
  geo.width = ref.width;
  geo.height = ref.height;
  for (int side = 0; side < 4; ++side) {
    const int dim = vertical(side) ? geo.width : geo.height;
    const int band = int(dim * 0.35);
    const int lo = geo.lo(side), hi = geo.hi(side);
    const int start = side == kLeft || side == kTop ? 0 : dim - band;
    const auto p = crossProfile(ref, side, start, band, lo, hi);
    const int w = 2;
    std::vector<double> slope(size_t(band), 0.0);
    double strongest = 0;
    for (int k = w; k < band - w; ++k) {
      slope[size_t(k)] = p[size_t(k + w)] - p[size_t(k - w)];
      strongest = std::max(strongest, std::abs(slope[size_t(k)]));
    }
    if (strongest < 0.01) continue;
    const bool innerHigh = side == kLeft || side == kTop;  // the picture lies towards higher k
    int chosen = -1;
    for (int k = w + 1; k < band - w - 1; ++k) {
      const double a = std::abs(slope[size_t(k)]);
      if (a < strongest / 4 || a < std::abs(slope[size_t(k - 1)]) || a < std::abs(slope[size_t(k + 1)])) continue;
      if (chosen >= 0 && (innerHigh ? k <= chosen : k >= chosen)) continue;
      // The border of the digital picture (padding, a transfer's letterbox) never moves with
      // the film; nothing within a few pixels of the image border is a frame edge.
      if (start + k < 8 || start + k > dim - 9) continue;
      const bool bright = slope[size_t(k)] * inward(side) < 0;
      const Edge here = findEdge(ref, side, start + k, std::max(3, radius / 4), bright, lo, hi);
      if (!here.ok()) { FGS_LOG("side %d peak %d slope %.4f: no straight edge\n", side, start + k, slope[size_t(k)]); continue; }
      int seen = 0;
      for (size_t f = 1; f < frames.size(); ++f) {
        const Edge e = findEdge(*frames[f], side, here.position, radius, bright, lo, hi);
        if (e.ok() && e.strength >= 0.4 * here.strength && std::abs(e.position - here.position) < radius - 1.5) ++seen;
      }
      FGS_LOG("side %d candidate %d (%.1f) strength %.4f seen %d/%zu\n", side, start + k, here.position, here.strength, seen, frames.size() - 1);
      if (frames.size() > 1 && seen < int(std::ceil(0.5 * (frames.size() - 1)))) continue;
      if (here.position < 8 || here.position > dim - 9) continue;
      chosen = k;
      geo.bright[side] = bright;
      geo.center[side] = here.position;
      geo.found[side] = true;
    }
  }
  return geo;
}

// Measured edges of one frame.
struct EdgeSet {
  Edge edge[4];
};

template <class G>
EdgeSet measureEdges(const G& g, const Geometry& geo, const bool use[4], int radius) {
  EdgeSet m;
  for (int side = 0; side < 4; ++side)
    if (use[side] && geo.found[side])
      m.edge[side] = findEdge(g, side, geo.center[side], radius, geo.bright[side], geo.lo(side), geo.hi(side));
  return m;
}

// Correction (right and down, pixels) for one axis from two opposite edges, or NaN when the
// edges cannot be trusted. `a` and `b` are the frame's edges, `ra` and `rb` the reference's.
struct AxisResult {
  double shift = kNaN;
  int used = 0;
  bool disagree = false;
};
inline AxisResult solveAxis(const Edge& a, const Edge& b, const Edge& ra, const Edge& rb, int radius, int dim) {
  AxisResult r;
  double d[2];
  int n = 0;
  auto take = [&](const Edge& e, const Edge& ref) {
    if (!e.ok() || !ref.ok()) return;
    if (e.strength < 0.35 * ref.strength) return;            // the edge has faded: dark scene, splice
    const double delta = e.position - ref.position;
    if (std::abs(delta) > radius - 1.5) return;              // at the end of the search: lost
    d[n++] = delta;
  };
  take(a, ra);
  take(b, rb);
  if (n == 2) {
    const double tolerance = std::max(1.5, 0.004 * dim);
    if (std::abs(d[0] - d[1]) > tolerance) { r.disagree = true; return r; }
    r.shift = -(d[0] + d[1]) / 2;
  } else if (n == 1) {
    r.shift = -d[0];
  }
  r.used = n;
  return r;
}

// Perforation strip: rows of the margin on one side, compared by 1-D profiles.
struct Strip {
  bool found = false;
  int x0 = 0, x1 = 0;        // columns of the strip
  int hole0 = 0, hole1 = 0;  // columns where the holes are (rows vary most there)
  int y0 = 0, y1 = 0;        // rows compared
  std::vector<double> rows;  // reference row profile (over the hole columns), with margin
  std::vector<double> cols;  // reference column variation profile, with margin
  std::vector<double> colsHalf[2];  // the same for the upper and lower half of the rows
};

template <class G>
std::vector<double> rowProfile(const G& g, int x0, int x1, int y0, int y1) {
  std::vector<double> p(size_t(y1 - y0), 0.0);
  for (int y = y0; y < y1; ++y) {
    double s = 0;
    for (int x = x0; x < x1; ++x) s += g.at(x, y);
    p[size_t(y - y0)] = s / std::max(1, x1 - x0);
  }
  return p;
}
// How much each column varies down the strip. Holes make their columns vary; a fixed
// vertical edge (scanner border) does not vary, so it cannot anchor the measurement.
template <class G>
std::vector<double> colProfile(const G& g, int x0, int x1, int y0, int y1) {
  std::vector<double> m(size_t(x1 - x0), 0.0), q(size_t(x1 - x0), 0.0);
  const int step = std::max(1, (y1 - y0) / 600);
  int n = 0;
  for (int y = y0; y < y1; y += step, ++n)
    for (int x = x0; x < x1; ++x) { const double v = g.at(x, y); m[size_t(x - x0)] += v; q[size_t(x - x0)] += v * v; }
  for (size_t k = 0; k < m.size(); ++k) { m[k] /= std::max(1, n); m[k] = std::sqrt(std::max(0.0, q[k] / std::max(1, n) - m[k] * m[k])); }
  return m;
}

// Where `cur` (length ref.size() - 2*radius, taken at offset `radius`) best matches `ref`.
// Returns the displacement of the current frame relative to the reference, or NaN.
inline double bestShift(const std::vector<double>& ref, const std::vector<double>& cur, int radius, double* quality = nullptr) {
  const int n = int(cur.size());
  if (n < 8 || int(ref.size()) != n + 2 * radius) return kNaN;
  double cm = 0;
  for (double v : cur) cm += v;
  cm /= n;
  double cv = 0;
  for (double v : cur) cv += (v - cm) * (v - cm);
  if (cv <= 1e-12) return kNaN;
  std::vector<double> score(size_t(2 * radius + 1), -2.0);
  for (int s = 0; s <= 2 * radius; ++s) {
    double rm = 0;
    for (int k = 0; k < n; ++k) rm += ref[size_t(s + k)];
    rm /= n;
    double rv = 0, cov = 0;
    for (int k = 0; k < n; ++k) {
      const double a = ref[size_t(s + k)] - rm;
      rv += a * a;
      cov += a * (cur[size_t(k)] - cm);
    }
    if (rv > 1e-12) score[size_t(s)] = cov / std::sqrt(rv * cv);
  }
  int best = 0;
  for (int s = 1; s <= 2 * radius; ++s)
    if (score[size_t(s)] > score[size_t(best)]) best = s;
  if (quality) *quality = score[size_t(best)];
  if (best == 0 || best == 2 * radius || score[size_t(best)] < 0.5) return kNaN;
  const double a = score[size_t(best - 1)], b = score[size_t(best)], c = score[size_t(best + 1)];
  const double curve = a - 2 * b + c;
  const double frac = curve < 0 ? (a - c) / (2 * curve) : 0.0;
  // Reference sample s+k matches current sample k: the current frame moved by radius - s.
  return double(radius) - (best + frac);
}

// Finds the perforation strip on the chosen side (0 left, 1 right) of the reference frame, in
// the margin between the image border and the picture edge. Perforations repeat the same
// pattern on every frame; a soundtrack or dirt changes, and a plain margin does not vary at
// all. So each group of columns is scored by how much it varies down the frame times how
// well its pattern reappears (within the search distance) on the other sample frames.
template <class G>
Strip detectStrip(const std::vector<const G*>& frames, const Geometry& geo, int side, int radius) {
  Strip s;
  if (frames.empty()) return s;
  const G& ref = *frames.front();
  const int w = ref.width, h = ref.height;
  const double edge = geo.found[side] ? geo.center[side] : (side == kLeft ? 0.2 * w : 0.8 * w);
  const int x0 = side == kLeft ? 0 : int(edge) + radius + 4;
  const int x1 = side == kLeft ? int(edge) - radius - 4 : w;
  if (x1 - x0 < 12) return s;
  s.y0 = radius + 4;
  s.y1 = h - radius - 4;
  if (s.y1 - s.y0 < 64) return s;
  const int bin = std::max(2, (x1 - x0) / 60);
  const int bins = (x1 - x0) / bin;
  std::vector<double> score(size_t(bins), 0.0);
  for (int b = 0; b < bins; ++b) {
    const int c0 = x0 + b * bin, c1 = c0 + bin;
    const auto cur = rowProfile(ref, c0, c1, s.y0, s.y1);
    double m = 0, q = 0;
    for (double v : cur) { m += v; q += v * v; }
    m /= cur.size();
    const double sd = std::sqrt(std::max(0.0, q / cur.size() - m * m));
    if (sd < 0.004) continue;
    double worst = 1;
    int compared = 0;
    for (size_t f = 1; f < frames.size(); ++f) {
      const auto other = rowProfile(*frames[f], c0, c1, s.y0 - radius, s.y1 + radius);
      double quality = 0;
      fgs::bestShift(other, cur, radius, &quality);
      worst = std::min(worst, quality);
      ++compared;
    }
    score[size_t(b)] = sd * (compared ? std::max(0.0, worst) : 1.0);
  }
  const double best = *std::max_element(score.begin(), score.end());
  if (best <= 0) return s;
  // The holes form the widest band of consistent columns; a ragged film edge or a scratch is narrow.
  int a = -1, z = -1;
  double bestSum = 0;
  for (int k = 0; k < bins;) {
    if (score[size_t(k)] <= 0.25 * best) { ++k; continue; }
    int e = k;
    double sum = 0;
    while (e < bins && score[size_t(e)] > 0.25 * best) sum += score[size_t(e++)];
    if (sum > bestSum) { bestSum = sum; a = k; z = e - 1; }
    k = e;
  }
  if (a < 0) return s;
  s.hole0 = x0 + a * bin;
  s.hole1 = x0 + (z + 1) * bin;
  s.x0 = std::max(0, s.hole0 - radius - 8);
  s.x1 = std::min(w, s.hole1 + radius + 8);
  s.rows = rowProfile(ref, s.hole0, s.hole1, s.y0 - radius, s.y1 + radius);
  s.cols = colProfile(ref, s.x0, s.x1, s.y0, s.y1);
  const int ym = (s.y0 + s.y1) / 2;
  s.colsHalf[0] = colProfile(ref, s.x0, s.x1, s.y0, ym);
  s.colsHalf[1] = colProfile(ref, s.x0, s.x1, ym, s.y1);
  s.found = true;
  return s;
}

// Movement of the perforation strip (right and down) relative to the reference.
template <class G>
std::array<double, 2> measureStrip(const G& g, const Strip& s, int radius, double quality[2] = nullptr) {
  std::array<double, 2> out{kNaN, kNaN};
  if (!s.found) return out;
  const auto rows = rowProfile(g, s.hole0, s.hole1, s.y0, s.y1);
  out[1] = bestShift(s.rows, rows, radius, quality ? &quality[1] : nullptr);
  const int cx0 = s.x0 + radius, cx1 = s.x1 - radius;
  if (cx1 - cx0 >= 8) {
    const auto cols = colProfile(g, cx0, cx1, s.y0, s.y1);
    out[0] = bestShift(s.cols, cols, radius, quality ? &quality[0] : nullptr);
  }
  return out;
}

// One axis of one frame: the correction (right or down, px) and two independent estimates of it
// (opposite edges, or the upper and lower half of the perforation strip). Their disagreement
// shows how noisy the measurement is.
struct Reading {
  double value = kNaN, a = kNaN, b = kNaN;
  bool disagree = false;  // two estimates that do not agree: value is NaN, a and b are kept
  double quality = 0;     // one-edge readings: how clearly the edge matches the reference one (0-1)
};

template <class G>
std::array<Reading, 2> readStrip(const G& g, const Strip& s, int radius) {
  std::array<Reading, 2> r;
  if (!s.found) return r;
  const auto m = measureStrip(g, s, radius);
  r[0].value = -m[0];
  r[1].value = -m[1];
  const int ym = (s.y0 + s.y1) / 2;
  const auto upper = rowProfile(g, s.hole0, s.hole1, s.y0, ym), lower = rowProfile(g, s.hole0, s.hole1, ym, s.y1);
  const std::vector<double> refUpper(s.rows.begin(), s.rows.begin() + (ym - s.y0) + 2 * radius);
  const std::vector<double> refLower(s.rows.begin() + (ym - s.y0), s.rows.end());
  r[1].a = -bestShift(refUpper, upper, radius);
  r[1].b = -bestShift(refLower, lower, radius);
  return r;
}

template <class G>
std::array<Reading, 2> readEdges(const G& g, const Geometry& geo, const EdgeSet& ref, const bool use[4], int radius) {
  std::array<Reading, 2> r;
  const auto m = measureEdges(g, geo, use, radius);
  for (int axis = 0; axis < 2; ++axis) {
    const int s0 = axis * 2, s1 = s0 + 1;
    const AxisResult res = solveAxis(m.edge[s0], m.edge[s1], ref.edge[s0], ref.edge[s1], radius, axis ? g.height : g.width);
    r[size_t(axis)].value = res.shift;
    if (res.used == 1) {
      const int s = m.edge[s0].ok() && std::isfinite(r[size_t(axis)].value) && std::abs(-(m.edge[s0].position - ref.edge[s0].position) - res.shift) < 1e-9 ? s0 : s1;
      r[size_t(axis)].quality = ref.edge[s].strength > 0 ? std::min(1.0, m.edge[s].strength / ref.edge[s].strength) * m.edge[s].fit : 0;
    }
    if (res.used == 2 || res.disagree) {
      r[size_t(axis)].a = -(m.edge[s0].position - ref.edge[s0].position);
      r[size_t(axis)].b = -(m.edge[s1].position - ref.edge[s1].position);
      r[size_t(axis)].disagree = res.disagree;
    }
  }
  return r;
}

// Whether an axis moves clearly more than its measurement noise, over consecutive frames.
// Movement is the typical frame-to-frame change of the correction; noise is the typical
// frame-to-frame change of the disagreement between its two estimates. Without two estimates
// the axis is corrected when it moves at all.
// `width` is the frame width in pixels: movement below 0.05% of it per frame (about 1 px on a
// 2K scan) is too small to be worth correcting.
inline bool axisWorthCorrecting(const std::vector<Reading>& series, int width, double* motionOut = nullptr, double* noiseOut = nullptr) {
  std::vector<double> motion, noise;
  for (size_t k = 1; k < series.size(); ++k) {
    const Reading &p = series[k - 1], &c = series[k];
    if (std::isfinite(p.value) && std::isfinite(c.value)) motion.push_back(std::abs(c.value - p.value));
    if (std::isfinite(p.a) && std::isfinite(p.b) && std::isfinite(c.a) && std::isfinite(c.b))
      noise.push_back(std::abs((c.a - c.b) - (p.a - p.b)) / 2);
  }
  if (motion.size() < 4) return true;  // too little to judge: trust the measurement
  // Weave often comes in jumps, so use the larger frame-to-frame changes, not the typical one.
  std::sort(motion.begin(), motion.end());
  const double mv = motion[std::min(motion.size() - 1, size_t(0.9 * motion.size()))];
  const double nz = noise.size() >= 4 ? median(noise) : 0.0;
  if (motionOut) *motionOut = mv;
  if (noiseOut) *noiseOut = nz;
  return mv >= std::max(0.0005 * width, 2.0 * nz);
}

inline double spikeThreshold(int dim) { return std::max(3.0, 0.006 * dim); }

// Decides one axis of the centre frame of a window of readings (frames t-K..t+K) using the
// frames around it.
// - Two opposite edges that moved together: the film moved. Kept as measured.
// - Two edges that disagree: the one that agrees with the frames around is kept, if it does.
// - One edge only, far from the frames around while most of them agree, and not as clear as
//   on the reference frame: a misread, dropped. A real slip keeps a clear edge, so it stays.
inline double resolveReading(const std::vector<Reading>& win, int centre, double threshold) {
  const Reading& r = win[size_t(centre)];
  std::vector<double> around;
  for (int j = 0; j < int(win.size()); ++j)
    if (j != centre && std::isfinite(win[size_t(j)].value)) around.push_back(win[size_t(j)].value);
  const bool context = around.size() >= 3;
  const double mid = context ? median(around) : kNaN;
  // On strongly weaving film the frames around differ a lot from each other; a reading is only
  // a misread if it is far off compared with that.
  std::vector<double> steps;
  for (int j = 1; j < int(win.size()); ++j)
    if (j != centre && j - 1 != centre && std::isfinite(win[size_t(j)].value) && std::isfinite(win[size_t(j - 1)].value))
      steps.push_back(std::abs(win[size_t(j)].value - win[size_t(j - 1)].value));
  if (!steps.empty()) threshold = std::max(threshold, 4.0 * median(steps) + 2.0);
  if (r.disagree) {
    if (!context || !std::isfinite(r.a) || !std::isfinite(r.b)) return kNaN;
    const double pick = std::abs(r.a - mid) <= std::abs(r.b - mid) ? r.a : r.b;
    return std::abs(pick - mid) <= threshold ? pick : kNaN;
  }
  if (!std::isfinite(r.value)) return kNaN;
  if (std::isfinite(r.a) && std::isfinite(r.b)) return r.value;
  // Judge only with frames on both sides: at the start or end of a clip, or next to a gap,
  // fast weave on one side alone would make a correct reading look wrong.
  bool before = false, after = false;
  for (int j = 0; j < int(win.size()); ++j)
    if (std::isfinite(win[size_t(j)].value)) { before |= j < centre; after |= j > centre; }
  if (!context || !before || !after || std::abs(r.value - mid) <= threshold) return r.value;
  // A clear, straight edge as strong as on the reference frame is the film edge itself: the
  // film really jumped (a short slip at a splice). A picture detail is weaker or ragged.
  if (r.quality >= 0.7) return r.value;
  int close = 0;
  for (double v : around) close += std::abs(v - mid) <= threshold / 2;
  return close * 10 >= int(around.size()) * 6 ? kNaN : r.value;
}

// Fills NaN entries by linear interpolation between the nearest finite neighbours, holding
// at the ends. `values[centre]` is the frame being rendered.
inline double bridge(const std::vector<double>& values, int centre) {
  if (std::isfinite(values[size_t(centre)])) return values[size_t(centre)];
  int a = centre - 1, b = centre + 1;
  while (a >= 0 && !std::isfinite(values[size_t(a)])) --a;
  while (b < int(values.size()) && !std::isfinite(values[size_t(b)])) ++b;
  const bool ha = a >= 0, hb = b < int(values.size());
  if (ha && hb) return values[size_t(a)] + (values[size_t(b)] - values[size_t(a)]) * double(centre - a) / double(b - a);
  if (ha) return values[size_t(a)];
  if (hb) return values[size_t(b)];
  return kNaN;
}

}  // namespace fgs
