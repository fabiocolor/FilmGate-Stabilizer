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
#include <future>
#include <map>
#include <mutex>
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
  double fit = 0;    // share of the clear sections that lie on the fitted line
  double cover = 0;  // share of all sections along the edge that lie on the fitted line
  double width = 0;  // frame lines: measured thickness between the two edges
  double slope = 0;  // fitted line slope (dx/dy for vertical edges, dy/dx for horizontal edges)
  bool sectionsMatched = false;
  bool ok() const { return std::isfinite(position); }
};

// Average luma across an edge, along the band [lo, hi) of the other coordinate.
// Returns values for positions first..first+n-1 across the edge.
template <class G>
std::vector<double> crossProfile(const G& g, int side, int first, int n, int lo, int hi) {
  std::vector<double> p(n, 0.0);
  const int step = std::max(1, (hi - lo) / 240);
  if (hi <= lo) return p;
  // Visit each source row in order. Walking down columns of a 4K
  // image repeatedly evicts the next sample from the cache.
  const int lines = (hi - lo + step - 1) / step;
  if (vertical(side)) {
    for (int y = lo; y < hi; y += step)
      for (int k = 0; k < n; ++k) p[size_t(k)] += g.at(first + k, y);
    for (auto& v : p) v /= lines;
  } else {
    for (int k = 0; k < n; ++k) {
      double sum = 0;
      for (int x = lo; x < hi; x += step) sum += g.at(x, first + k);
      p[size_t(k)] = sum / lines;
    }
  }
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

// Measure a defocused edge at several fractions of its local contrast.
// A fixed-width centroid cuts off a different part of a wide slope as the
// gate moves. Estimate the support in image space, then interpolate each
// crossing in linear light. Leave sharp, clipped and compound edges alone.
inline void refineSoftEdge(const std::vector<double>& p, int first, int side, bool bright, Edge& e) {
  if (!e.ok()) return;
  const int n = int(p.size()), centre = int(std::lround(e.position)) - first;
  if (centre < 9 || centre > n - 9) return;
  const double sign = inward(side) * (bright ? -1.0 : 1.0);
  auto value = [&](int i) { return sign * p[size_t(i)] * p[size_t(i)]; };
  int peak = centre;
  double slope = 0;
  for (int i = centre - 5; i <= centre + 5; ++i) {
    const double d = value(i + 2) - value(i - 2);
    if (d > slope) { slope = d; peak = i; }
  }
  if (slope <= 0) return;
  // A sharp edge followed by changing picture content can also have distant
  // shoulders. It still puts most of the contrast into one or two pixels.
  for (int i = peak - 2; i < peak + 2; ++i)
    if (value(i + 1) - value(i) > 0.42 * slope) return;
  const int available = std::min(peak, n - peak - 1);
  const int probe = std::min(12, available);
  if (probe < 6) return;
  const double width = 4 * (value(peak + probe) - value(peak - probe)) / slope;
  if (width < 4.2 || width > 15) return;
  const int radius = std::max(6, int(std::lround(width * 1.2)));
  if (radius >= available) return;
  auto shoulder = [&](int k) { return (value(k - 1) + value(k) + value(k + 1)) / 3; };
  const double low = shoulder(peak - radius), high = shoulder(peak + radius);
  const double contrast = high - low;
  if (contrast < 1.04 * slope) return;
  double reverse = 0;
  for (int i = peak - radius; i < peak + radius; ++i)
    reverse += std::max(0.0, value(i) - value(i + 1));
  if (reverse > 0.15 * contrast) return;
  double position = 0;
  int j = peak - radius;
  for (double level : {0.25, 0.5, 0.75}) {
    const double threshold = low + contrast * level;
    while (j < peak + radius && value(j + 1) < threshold) ++j;
    if (j >= peak + radius || value(j) > threshold || value(j + 1) <= value(j)) return;
    position += j + 0.5 + (threshold - value(j)) / (value(j + 1) - value(j));
  }
  position /= 3;
  if (std::abs(position - peak) <= 3.0) e.position = first + position;
}

// Edge of the given polarity within center +- radius. The band along the edge is split into
// short sections; each section gives a position and the median is kept, so picture content
// touching the edge in a few places does not pull it.
template <class G>
Edge findEdge(const G& g, int side, double center, int radius, bool bright, int lo, int hi, int pictureSize = 0) {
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
    auto profile = crossProfile(g, side, first, n, a, b);
    // Ignore scanner padding before ranking slopes. Keep the filter support for edges
    // close to the crop. Coordinates refer to the whole image, never a patch boundary.
    // Frame-line lips can legitimately reach the crop and use the unmodified profile.
    if (pictureSize > 0 && !bright) {
      const int left = std::clamp(7 - first, 0, n - 1);
      const int right = std::clamp(pictureSize - 8 - first, left, n - 1);
      // A soft film edge can extend to the raster too. Only mask a near-black
      // shoulder (below 1% input level on the square-root scale).
      if (left && profile.front() < 0.1 && profile[left] > 0.1)
        std::fill(profile.begin(), profile.begin() + left, profile[left]);
      if (right < n - 1 && profile.back() < 0.1 && profile[right] > 0.1)
        std::fill(profile.begin() + right + 1, profile.end(), profile[right]);
    }
    Edge part = edgeInProfile(profile, first, side, bright);
    if (pictureSize > 0) refineSoftEdge(profile, first, side, bright, part);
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
  e.cover = double(agree) / double(sections);
  e.strength = typical;
  e.slope = a1;
  return e;
}

// A frame line: the thin band between two frames, darker (or lighter) than the film on both
// sides of it. Located by its two opposite edges (falling into the band and rising out of it)
// separately, so a brightness difference between the two adjacent frames never pulls the centre
// towards the darker side. When `expectedWidth` > 0, the pair is constrained to that thickness.
inline Edge lineInProfile(const std::vector<double>& p, int first, bool dark, int halfMax, double expectedWidth = 0) {
  Edge e;
  const int n = int(p.size());
  if (n < 9) return e;
  const double sign = dark ? 1.0 : -1.0;
  std::vector<double> fall(size_t(n), 0.0), rise(size_t(n), 0.0);
  for (int k = 2; k < n - 2; ++k) {
    fall[size_t(k)] = sign * (p[size_t(k - 2)] - p[size_t(k + 2)]);
    rise[size_t(k)] = sign * (p[size_t(k + 2)] - p[size_t(k - 2)]);
  }
  const int tolW = expectedWidth > 0 ? std::max(5, std::min(8, int(std::lround(0.2 * expectedWidth)))) : 0;
  const int wLo = expectedWidth > 0 ? std::max(3, int(std::lround(expectedWidth)) - tolW) : 3;
  const int wHi = expectedWidth > 0 ? std::min(std::max(2 * halfMax + 4, int(std::lround(expectedWidth)) + tolW), n - 5)
                                    : std::min(2 * halfMax, n - 5);
  int bi = -1, bj = -1;
  double bestSc = 0;
  for (int i = 2; i + wLo < n - 2; ++i) {
    if (fall[size_t(i)] <= 0) continue;
    const int jEnd = std::min(n - 3, i + wHi);
    for (int j = i + wLo; j <= jEnd; ++j) {
      if (rise[size_t(j)] <= 0) continue;
      const int mid = (i + j) / 2;
      const double shoulder = std::min(sign * p[size_t(i - 2)], sign * p[size_t(j + 2)]);
      if (shoulder - sign * p[size_t(mid)] <= 0) continue;
      const double sc = std::sqrt(fall[size_t(i)] * rise[size_t(j)]);
      if (sc > bestSc) { bestSc = sc; bi = i; bj = j; }
    }
  }
  if (bi < 0) return e;
  auto subpix = [&](const std::vector<double>& a, int idx) {
    const double v0 = idx > 2 ? a[size_t(idx - 1)] : a[size_t(idx)];
    const double v1 = a[size_t(idx)];
    const double v2 = idx + 1 < n - 2 ? a[size_t(idx + 1)] : a[size_t(idx)];
    const double denom = v0 - 2 * v1 + v2;
    const double frac = denom < -1e-9 ? std::clamp(0.5 * (v0 - v2) / denom, -0.5, 0.5) : 0.0;
    return first + idx + frac + 0.5;
  };
  // A sharp step produces a plateau in the four-pixel slope. Texture
  // can move its maximum by several pixels. When both lips have nearly
  // all their contrast in one or two pixels, use those transitions.
  auto sharp = [&](int i, double polarity, double strength) {
    auto step = [&](int j) { return polarity * (p[j-1] - p[j]); };
    int k = i - 1;
    for (int j = i; j <= i+1; ++j)
      if (step(j) + step(j+1) > step(k) + step(k+1)) k = j;
    if (step(k) + step(k+1) < 0.9*strength || k < 2 || k+2 >= n ||
        std::max(std::abs(step(k-1)), std::abs(step(k+2))) > 0.1*strength) return kNaN;
    const double a = std::max(0., step(k)), b = std::max(0., step(k+1));
    return first + k + b/(a+b);
  };
  double et = sharp(bi, sign, fall[bi]), eb = sharp(bj, -sign, rise[bj]);
  if (!std::isfinite(et) || !std::isfinite(eb) || eb - et < wLo - 0.5 || eb - et > wHi + 0.5) {
    et = subpix(fall, bi);
    eb = subpix(rise, bj);
  }
  e.position = 0.5 * (et + eb);
  e.width = eb - et;
  e.strength = bestSc;
  return e;
}

// A straight horizontal frame line near row `center` (+- radius), measured over columns lo..hi
// in short sections, as findEdge does for an edge: the median section and a straight-line fit, so
// picture detail touching the line in a few places does not pull it.
template <class G>
Edge findLine(const G& g, double center, int radius, bool dark, int halfMax, int lo, int hi, double expectedWidth = 0) {
  Edge e;
  const int c = int(std::lround(center));
  const int first = std::max(g.y0, c - radius - halfMax - 2);
  const int n = std::min(g.y0 + g.height, c + radius + halfMax + 3) - first;
  if (n < 11 || hi - lo < 8) return e;
  // First across the whole width: picture detail (diagonal stripes, objects) averages out there
  // while a frame line stays. Then section by section close to it, for the straightness check
  // and the position.
  const Edge whole = lineInProfile(crossProfile(g, kTop, first, n, lo, hi), first, dark, halfMax, expectedWidth);
  if (!whole.ok() || std::abs(whole.position - center) > radius + 0.5) return e;
  const double wUse = expectedWidth > 0 ? expectedWidth : whole.width;
  const int halfSpan = std::max(halfMax, int(std::ceil(0.6 * wUse)) + 4);
  const int bow = std::max(4, int(0.004 * g.width));
  const int f2 = std::max(first, int(whole.position) - bow - halfSpan - 2);
  const int n2 = std::min(first + n, int(whole.position) + bow + halfSpan + 3) - f2;
  if (n2 < 11) return e;
  const int sections = std::max(1, std::min(24, (hi - lo) / 8));
  std::vector<double> pos, str, at, wid;
  for (int s = 0; s < sections; ++s) {
    const int a = lo + (hi - lo) * s / sections, b = lo + (hi - lo) * (s + 1) / sections;
    const Edge part = lineInProfile(crossProfile(g, kTop, f2, n2, a, b), f2, dark, halfMax, wUse);
    if (part.ok() && std::abs(part.position - whole.position) <= bow + 0.5) {
      pos.push_back(part.position); str.push_back(part.strength); at.push_back(0.5 * (a + b)); wid.push_back(part.width);
    }
  }
  if (int(pos.size()) < std::max(3, sections / 3)) return e;
  std::vector<double> sorted = str;
  std::sort(sorted.begin(), sorted.end());
  const double clear = 0.35 * sorted[size_t(0.9 * (sorted.size() - 1))];
  std::vector<double> kept, keptStr, keptAt, keptWid;
  for (size_t k = 0; k < pos.size(); ++k)
    if (str[k] >= clear) { kept.push_back(pos[k]); keptStr.push_back(str[k]); keptAt.push_back(at[k]); keptWid.push_back(wid[k]); }
  // Most of the width must show the line: a frame line crosses the whole picture.
  if (int(kept.size()) * 2 < sections) return e;
  const double mid = 0.5 * (lo + hi);
  auto fit = [&](const std::vector<char>& use, double& a0, double& a1) {
    double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t k = 0; k < kept.size(); ++k) if (use[k]) {
      const double x = keptAt[k] - mid;
      sw += 1; sx += x; sy += kept[k]; sxx += x * x; sxy += x * kept[k];
    }
    const double det = sw * sxx - sx * sx;
    a1 = det > 1e-9 ? (sw * sxy - sx * sy) / det : 0.0;
    a0 = sw > 0 ? (sy - a1 * sx) / sw : kNaN;
  };
  std::vector<char> use(kept.size(), 1);
  double a0, a1;
  const double med = median(kept);
  for (size_t k = 0; k < kept.size(); ++k) use[k] = std::abs(kept[k] - med) <= 4.0 + 0.02 * std::abs(keptAt[k] - mid);
  fit(use, a0, a1);
  // A printed frame line can bow slightly across the frame: sections within 0.2% of the width
  // count, and the final position is the median of the tilt-adjusted inliers so a few picture-
  // affected sections cannot pull it.
  const double inlier = std::max(1.5, 0.002 * g.width);
  int agree = 0;
  for (size_t k = 0; k < kept.size(); ++k) { use[k] = std::abs(kept[k] - (a0 + a1 * (keptAt[k] - mid))) <= inlier; agree += use[k]; }
  if (agree * 10 < int(kept.size()) * 6 || agree < 3 || agree * 2 < sections) return e;
  fit(use, a0, a1);
  if (std::abs(a1) > 0.05) return e;
  std::vector<double> inPos, inWid;
  for (size_t k = 0; k < kept.size(); ++k) if (use[k]) {
    inPos.push_back(kept[k] - a1 * (keptAt[k] - mid));
    inWid.push_back(keptWid[k]);
  }
  e.position = inPos.empty() ? a0 : median(inPos);
  e.fit = double(agree) / double(sections);
  e.strength = median(keptStr);
  e.width = inWid.empty() ? wUse : median(inWid);
  return e;
}

// Whether the band just outside an edge candidate is digital padding: nearly flat, with no
// grain (at most codec noise). A transfer's pillarbox or letterbox is drawn, not scanned, so its
// border never moves with the film. Film base, a scanner mask and a black surround all carry
// grain or sensor noise. Compare the standard deviation on the perceptual scale.
template <class G>
bool flatOutside(const G& g, int side, double position, int lo, int hi) {
  const int dim = vertical(side) ? g.width : g.height;
  const int origin = vertical(side) ? g.x0 : g.y0;
  const int p = int(std::lround(position));
  const int outward = side == kLeft || side == kTop ? -1 : 1;
  const int a = outward < 0 ? std::max(origin, p - 52) : p + 5;
  const int b = outward < 0 ? p - 4 : std::min(origin + dim, p + 53);
  if (b - a < 8) return false;
  double sum = 0, sq = 0;
  long count = 0;
  const int step = std::max(1, (hi - lo) / 120);
  for (int q = lo; q < hi; q += step)
    for (int k = a; k < b; k += 2) {
      const double v = vertical(side) ? g.at(k, q) : g.at(q, k);
      sum += v; sq += v * v; ++count;
    }
  if (count < 32) return false;
  const double mean = sum / count;
  return std::sqrt(std::max(0.0, sq / count - mean * mean)) < 0.0033;
}

// Black bars added to the image: 1 = pillarbox, 2 = letterbox, 3 = both. `frames` are as sent.
// Only used to warn the user; it never changes the tracking. Bars come in opposite pairs, are
// flat and dark, and keep their size. A film border carries grain and moves with the weave.
template <class G>
int blackBars(const std::vector<const G*>& frames) {
  std::vector<double> depth[4];  // one value per sample frame, share of the picture
  for (const G* f : frames) {
    double found[4];
    bool dark = false;  // a black frame or a fade says nothing about bars
    for (int side = 0; side < 4; ++side) {
      const bool v = vertical(side);
      const int dim = v ? f->width : f->height, across = v ? f->height : f->width;
      const int step = std::max(1, across / 240);
      const auto at = [&](int k, int q) {
        if (side == kRight || side == kBottom) k = dim - 1 - k;
        return double(v ? f->at(k, q) : f->at(q, k));
      };
      std::vector<double> outer;
      for (int q = 0; q < across; q += step) outer.push_back(at(0, q));
      const double black = median(outer);
      int lines = 0;
      for (; lines < dim * 9 / 20 && black < 0.15; ++lines) {
        // At most codec noise: about 1.5 steps of an 8-bit scan, less in deep shadow so that a
        // dark film border in linear light still shows its grain. Full black is always flat.
        int total = 0, flat = 0;
        for (int q = 0; q < across; q += step) {
          const double x = at(lines, q);
          ++total;
          flat += std::abs(x - black) < 0.006 && (x < 0.0045 || std::abs(std::sqrt(x) - std::sqrt(std::max(0.0, black))) < 0.0125);
        }
        if (flat < 0.98 * total) break;
      }
      dark |= lines >= dim * 9 / 20;
      found[side] = double(lines) / dim;
    }
    if (dark) continue;
    for (int side = 0; side < 4; ++side) depth[side].push_back(found[side]);
  }
  bool bar[4];
  for (int side = 0; side < 4; ++side) {
    if (depth[side].empty()) return 0;
    // Dark picture next to a bar can make it look deeper on a frame, never shallower.
    const double least = *std::min_element(depth[side].begin(), depth[side].end());
    size_t same = 0;
    for (double d : depth[side]) same += d - least < 0.003;
    bar[side] = least >= 0.02 && same * 2 > depth[side].size();
  }
  return (bar[kLeft] && bar[kRight] ? 1 : 0) | (bar[kTop] && bar[kBottom] ? 2 : 0);
}

struct EdgeSection {
  int lo, hi;  // columns of the reference patch on a horizontal edge
  Edge reference;
};

inline int edgeSectionRadius(int width) { return 2 * std::max(1, int(std::lround(width / 480.0))); }

// A strip of dark emulsion between clear film and the picture. Both
// coordinates are measured inward from the nearest side of the scan.
struct SideBand {
  Edge outer, inner;
  double width() const { return inner.position - outer.position; }
};

// Where the frame edges are, and what they look like on the reference frame.
struct Geometry {
  bool found[4] = {false, false, false, false};
  bool bright[4] = {false, false, false, false};
  double center[4] = {kNaN, kNaN, kNaN, kNaN};  // left, right, top, bottom
  double padPos[4] = {kNaN, kNaN, kNaN, kNaN};  // stationary digital pillarbox/letterbox border, if seen
  double frameLineWidth[4] = {};  // positive for a confirmed line between adjacent exposures
  std::vector<EdgeSection> sections[4];
  double sectionAnchor[4] = {};
  bool margin[4] = {};
  bool broad[4] = {};
  SideBand band[2];
  bool pairedAperture = false;
  bool useFrameLineCenters = false;
  int width = 0, height = 0;
  // The band along each edge that is measured (the middle of the edge, away from corners).
  int lo(int side) const { const int n = vertical(side) ? height : width; return n / 5; }
  int hi(int side) const { const int n = vertical(side) ? height : width; return n - n / 5; }
};

// Finds each frame edge from a few frames of the clip. On each side, the outer 27% of the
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
    // A frame edge lies in the outer quarter or so, even for a narrow frame pillarboxed in a
    // wide transfer. Further in, a straight line can be a static part of the scene.
    const int band = int(dim * 0.27);
    if (band < 7) continue;  // No interior peak with a two-pixel slope and both neighbours.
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
    // Scan outside-to-inside on all four sides so stationary digital padding near the outer
    // border is detected before any interior picture lines are considered.
    const int kFirst = innerHigh ? (w + 1) : (band - w - 2);
    const int kEnd = innerHigh ? (band - w - 1) : w;
    const int kStep = innerHigh ? 1 : -1;
    for (int k = kFirst; k != kEnd; k += kStep) {
      const double a = std::abs(slope[size_t(k)]);
      if (a < strongest / 4 || a < std::abs(slope[size_t(k - 1)]) || a < std::abs(slope[size_t(k + 1)])) continue;
      if (chosen >= 0 && (innerHigh ? k <= chosen : k >= chosen)) continue;
      // The border of the digital picture (padding, a transfer's letterbox) never moves with
      // the film; nothing within a few pixels of the image border is a frame edge.
      if (start + k < 8 || start + k > dim - 9) continue;
      const bool bright = slope[size_t(k)] * inward(side) < 0;
      const Edge here = findEdge(ref, side, start + k, std::max(3, radius / 4), bright, lo, hi);
      // A real frame border runs across a substantial fraction of the side; a short line in the
      // picture (a railing, a post) covers only a few sections.
      if (!here.ok() || here.cover < 0.35) { FGS_LOG("side %d peak %d slope %.4f: no straight edge (cover %.2f)\n", side, start + k, slope[size_t(k)], here.cover); continue; }
      // Padding is also fixed in place. An edge with a flat surround that sits clearly somewhere
      // else on at least half the other sample frames (and not at its old spot) is film: a frame
      // edge against a clean, dark border. Its contrast is no guide, as the picture next to
      // padding changes it; one frame alone can be a picture line nearby.
      if (flatOutside(ref, side, here.position, lo, hi)) {
        int moved = 0;
        for (size_t f = 1; f < frames.size(); ++f) {
          // A small search can still return the moving edge or a faint
          // noise peak. Require a comparable edge at the original position.
          const Edge still = findEdge(*frames[f], side, here.position, 3, bright, lo, hi);
          if (still.ok() && still.strength >= 0.4 * here.strength && std::abs(still.position - here.position) <= 1.5) continue;
          const Edge e = findEdge(*frames[f], side, here.position, radius, bright, lo, hi);
          moved += e.ok() && e.strength >= 0.4 * here.strength && std::abs(e.position - here.position) > 1.5;
        }
        if (frames.size() < 2 || moved * 2 < int(frames.size() - 1)) {
          const double padDepth = innerHigh ? here.position : (dim - here.position);
          if (padDepth >= 0.03 * dim) geo.padPos[side] = here.position;
          FGS_LOG("side %d candidate %.1f: digital padding outside\n", side, here.position);
          continue;
        }
        FGS_LOG("side %d candidate %.1f: flat outside but moves on %d sample frames, kept\n", side, here.position, moved);
      }
      // Once stationary digital pillarbox/letterbox padding (>= 3% deep) was seen on this side,
      // only a real bright film margin (1.5%–6% wide) inside it can be a physical aperture edge;
      // dark-to-bright interior steps, ringing fringes hugging the matte, or deeper lines are content.
      if (std::isfinite(geo.padPos[side])) {
        const double padDist = std::abs(here.position - geo.padPos[side]);
        if (!bright || padDist < 0.015 * dim || padDist > 0.06 * dim) {
          FGS_LOG("side %d candidate %.1f: interior content past digital padding %.1f\n", side, here.position, geo.padPos[side]);
          continue;
        }
      }
      // A real frame edge separates a surround from the picture, not a thin bar, railing,
      // shadow crease, or vertical scratch inside scene content.
      {
        const int c = int(std::lround(here.position));
        const int depthPx = innerHigh ? c : (dim - c);
        const int inw = innerHigh ? 1 : -1;
        const double pol = bright ? -1.0 : 1.0;
        const int oa = innerHigh ? std::max(0, c - 20) : std::min(dim, c + 4);
        const int ob = innerHigh ? std::max(0, c - 4) : std::min(dim, c + 20);
        const int ia = innerHigh ? std::min(dim, c + 4) : std::max(0, c - 20);
        const int ib = innerHigh ? std::min(dim, c + 20) : std::max(0, c - 4);
        const int i2a = innerHigh ? std::min(dim, c + 24) : std::max(0, c - 56);
        const int i2b = innerHigh ? std::min(dim, c + 56) : std::max(0, c - 24);
        if (ob - oa >= 4 && ib - ia >= 4) {
          // Far enough outwards to see past a frame line; the inward limit is unchanged.
          const int past = int(std::max(5.0, 0.018 * dim)) + 10;
          const int yMin = std::max(0, std::min({oa, ia, i2a, c - 4, innerHigh ? c - past : c}));
          const int yMax = std::min(dim, std::max({ob, ib, i2b, c + 5, innerHigh ? c : c + past}));
          const auto prof = crossProfile(ref, side, yMin, yMax - yMin, lo, hi);
          auto bandMean = [&](int a0, int b0) {
            double s = 0; int n = 0;
            for (int y = std::max(yMin, a0); y < std::min(yMax, b0); ++y) { s += prof[size_t(y - yMin)]; ++n; }
            return n ? s / n : 0.0;
          };
          const auto atP = [&](int y) { return prof[size_t(std::clamp(y, yMin, yMax - 1) - yMin)]; };
          double om = bandMean(oa, ob);
          const double im = bandMean(ia, ib);
          // A thin frame line with the next exposure right behind it: the outer band then mixes
          // the line with the neighbouring picture. When the edge already accepted further out
          // is the far lip of that line (opposite tone, at most a line's width away), judge this
          // edge against the line alone. It is the picture's own edge; the far lip belongs to
          // the adjacent frame and moves with that exposure.
          if (!vertical(side) && !bright && chosen >= 0 && geo.bright[side]) {
            const double gap = std::abs(geo.center[side] - here.position);
            if (gap >= 3 && gap <= std::max(5.0, 0.018 * dim)) {
              const int lip = int(std::lround(geo.center[side]));  // the line's far lip
              const double line = innerHigh ? bandMean(lip + 1, c - 1) : bandMean(c + 2, lip);
              const double beyond = innerHigh ? bandMean(std::max(0, lip - 8), lip - 1) : bandMean(lip + 2, std::min(dim, lip + 9));
              if (line < im && line < beyond) om = line;
            }
          }
          const double step = pol * (im - om);
          const double s4 = pol * (atP(c + 2 * inw) - atP(c - 2 * inw));
          if ((!vertical(side) || depthPx > int(0.08 * dim)) && step <= 0) {
            FGS_LOG("side %d candidate %.1f: outer band contradicts polarity (%.3f vs %.3f)\n", side, here.position, om, im);
            continue;
          }
          // A narrow vertical scratch deep (> 8%) inside picture content spikes locally at `c`
          // while both sides 4–20 px away remain at the exact same brightness (zero real step).
          if (vertical(side) && depthPx > int(0.08 * dim) && s4 > 0.02 && std::abs(im - om) < 0.15 * s4) {
            FGS_LOG("side %d candidate %.1f: thin vertical scratch inside picture (om %.3f im %.3f s4 %.3f)\n", side, here.position, om, im, s4);
            continue;
          }
          // A real border transitions into the picture and stays there; a thin bar, crease, or
          // scratch inside the scene immediately rebounds back to the surround brightness with a
          // matching opposite-polarity edge right behind it.
          if (i2b - i2a >= 8 && step > 0.01) {
            const double i2m = bandMean(i2a, i2b);
            const double rebound = pol * (im - i2m) / step;
            double revMax = 0;
            for (int off = 6; off < 55; ++off) {
              const int y = c + inw * off;
              if (y - 2 >= yMin && y + 2 < yMax)
                revMax = std::max(revMax, -pol * (atP(y + 2 * inw) - atP(y - 2 * inw)));
            }
            if (rebound >= 0.65 && s4 > 0.005 && revMax >= 0.65 * s4) {
              FGS_LOG("side %d candidate %.1f: thin bar inside picture (rebound %.2f rev/s4 %.2f)\n", side, here.position, rebound, revMax / s4);
              continue;
            }
          }
        }
        // Deep (>5%) dark top/bottom border: the entire region outside it is uniform mask/base,
        // not textured scene content (bright film bases can include uneven illumination or an adjacent frame).
        if (!vertical(side) && !bright && depthPx > int(0.05 * dim)) {
          const int ya = side == kTop ? 0 : std::min(dim, c + 4);
          const int yb = side == kTop ? std::max(0, c - 4) : dim;
          double sum = 0, sq = 0, cSum = 0, cSq = 0;
          long cnt = 0, cCnt = 0;
          const int step = std::max(1, (hi - lo) / 120);
          for (int q = lo; q < hi; q += step) {
            double qSum = 0; int qCnt = 0;
            for (int y = ya; y < yb; y += 2) { const double v = ref.at(q, y); sum += v; sq += v * v; ++cnt; qSum += v; ++qCnt; }
            if (qCnt > 0) { const double qm = qSum / qCnt; cSum += qm; cSq += qm * qm; ++cCnt; }
          }
          if (cnt >= 32 && cCnt >= 8) {
            const double mean = sum / cnt;
            const double sd = std::sqrt(std::max(0.0, sq / cnt - mean * mean));
            const double cMean = cSum / cCnt;
            const double colSd = std::sqrt(std::max(0.0, cSq / cCnt - cMean * cMean));
            if (sd > 0.075 || colSd > 0.015) {
              FGS_LOG("side %d candidate %.1f: textured scene outside dark edge (sd %.4f colSd %.4f)\n", side, here.position, sd, colSd);
              continue;
            }
          }
        }
      }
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
  // The film above and below the picture looks the same, so a top and a bottom edge of opposite
  // tones aren't both frame edges. One much further in is a line in the picture, such as a railing.
  if (geo.found[kTop] && geo.found[kBottom] && geo.bright[kTop] != geo.bright[kBottom]) {
    const double depth[2] = {geo.center[kTop], geo.height - geo.center[kBottom]};
    const int deep = depth[0] > depth[1] ? 0 : 1;
    if (depth[deep] > 0.1 * geo.height && depth[deep] > 3 * depth[1 - deep]) {
      geo.found[kTop + deep] = false;
      geo.center[kTop + deep] = kNaN;
    }
  }
  return geo;
}

inline int frameLineHalfWidth(double width) { return std::max(3, int(std::ceil(0.65 * width))); }

// Follow the frame line's lip facing the picture. The other lip can be softened by
// the adjacent exposure or cut off by the scan.
template <class G>
Edge frameLineEdge(const G& g, int side, double center, double width, int radius, bool dark, int lo, int hi) {
  const int halfMax = frameLineHalfWidth(width);
  const int reach = std::min(radius, std::max(8, g.height / 52));
  Edge line = findLine(g, center, reach, dark, halfMax, lo, hi, width);
  if (!line.ok() && reach < radius) line = findLine(g, center, radius, dark, halfMax, lo, hi, width);
  // A soft line measures thicker or thinner from frame to frame (and the gap between exposures
  // changes with the frame spacing), while its inner lip, which is followed, stays sharp.
  if (!line.ok() || std::abs(line.width - width) > std::max(3.0, 0.75 * width)) {
    const double depth = side == kTop ? center : g.height - center;
    if (depth - 0.5 * width > 4) return {};
    // At the border one lip may be all that remains. Require it across most of the scan.
    const double lip = center + 0.5 * inward(side) * width;
    const Edge clipped = findEdge(g, side, lip, reach, !dark, lo, hi);
    const double lipDepth = side == kTop ? clipped.position : g.height - clipped.position;
    if (lipDepth > width + 3 || clipped.cover < 0.65) return {};
    return clipped;
  }
  line.position += 0.5 * inward(side) * line.width;
  line.cover = line.fit;
  const int lipRadius = std::max(3, g.height / 350);
  const Edge lip = findEdge(g, side, line.position, lipRadius, !dark, lo, hi);
  if (lip.ok() && lip.cover >= 0.5 && std::abs(lip.position - line.position) <= 0.75 * lipRadius) {
    line.position = lip.position;
    const double depth = side == kTop ? lip.position : g.height - lip.position;
    // A clipped outer shoulder can give a weak line score even when the inner edge is clear.
    if (depth <= width + 3 && lip.cover >= 0.65) return lip;
  }
  return line;
}

// A line between exposures can have picture on both sides, so the ordinary edge
// detector's checks for a uniform surround do not apply. Only accept a thin line
// next to the raster boundary, or two opposite lines that move together.
template <class G>
bool detectThinFrameEdges(Geometry& geo, const std::vector<const G*>& frames, const bool use[4], int radius) {
  if (frames.size() < 3 || (!use[kTop] && !use[kBottom])) return false;
  const G& ref = *frames.front();
  const int h = geo.height;
  const int lo = geo.lo(kTop), hi = geo.hi(kTop);
  const int halfMax = std::max(4, h / 45);
  const double motion = std::max(0.5, 0.0005 * h);
  const double agreement = std::max(1.75, 0.0035 * h);
  struct Candidate {
    Edge line;
    std::vector<double> shifts;
    int held = 0;
    double spread = 0;
  };
  for (bool dark : {true, false}) {
    Candidate candidates[2];
    for (int k = 0; k < 2; ++k) {
      const int side = kTop + k;
      if (!use[side]) continue;
      Candidate& c = candidates[k];
      c.line = findLine(ref, (k == 0 ? 0.053 : 0.927) * h, int(0.066 * h), dark, halfMax, lo, hi);
      const double depth = k == 0 ? c.line.position : h - c.line.position;
      if (!c.line.ok() || c.line.fit < 0.67 || c.line.strength < 0.025 || depth > 0.13 * h) continue;
      const Edge anchor = frameLineEdge(ref, side, c.line.position, c.line.width, radius, dark, lo, hi);
      if (!anchor.ok()) continue;
      double low = 0, high = 0;
      c.shifts.assign(frames.size(), kNaN);
      c.shifts[0] = 0;
      c.held = 1;
      for (size_t f = 1; f < frames.size(); ++f) {
        const Edge e = frameLineEdge(*frames[f], side, c.line.position, c.line.width, radius, dark, lo, hi);
        if (!e.ok() || e.strength < 0.4 * anchor.strength) continue;
        const double shift = e.position - anchor.position;
        c.shifts[f] = shift;
        ++c.held;
        low = std::min(low, shift);
        high = std::max(high, shift);
      }
      c.spread = high - low;
      FGS_LOG("frame line side %d: %.2f width %.2f, seen on %d/%zu sample frames\n",
              side, c.line.position, c.line.width, c.held, frames.size());
    }
    const Candidate& top = candidates[0];
    const Candidate& bottom = candidates[1];
    int together = 0;
    if (!top.shifts.empty() && !bottom.shifts.empty() &&
        bottom.line.position - top.line.position >= 0.73 * h &&
        std::abs(top.line.width - bottom.line.width) <= std::max(3.0, 0.4 * top.line.width)) {
      for (size_t f = 0; f < frames.size(); ++f)
        together += std::abs(top.shifts[f] - bottom.shifts[f]) <= agreement;
    }
    const bool pair = together >= int(frames.size()) - 1 && std::min(top.spread, bottom.spread) >= motion;
    for (int k = 0; k < 2; ++k) {
      const Candidate& c = candidates[k];
      const Edge& line = c.line;
      const double depth = k == 0 ? line.position : h - line.position;
      const bool single = c.held == int(frames.size()) && c.spread >= motion &&
                          depth <= 0.045 * h && line.width <= std::max(5.0, 0.018 * h);
      if (!pair && !single) continue;
      const int side = kTop + k;
      geo.found[side] = true;
      geo.bright[side] = !dark;
      geo.center[side] = line.position;
      geo.frameLineWidth[side] = line.width;
    }
    if (geo.frameLineWidth[kTop] > 0 || geo.frameLineWidth[kBottom] > 0) return true;
  }
  return false;
}

// With an already identified frame edge, measure the displacement of each reference
// section at its own position. Sections of the printed edge can bow or go dark; the
// changing subset should not move the result.
template <class G>
Edge measureEdgeSection(const G& g, int side, double center, int reach, bool bright, int lo, int hi) {
  const int first = std::max(g.y0, int(std::lround(center)) - reach - 3);
  const int last = std::min(g.y0 + g.height, int(std::lround(center)) + reach + 4);
  if (last - first < 7) return {};
  const auto profile = crossProfile(g, side, first, last - first, lo, hi);
  const double sign = inward(side) * (bright ? -1.0 : 1.0);
  std::vector<double> gradient(profile.size(), 0);
  for (size_t k = 2; k + 2 < profile.size(); ++k)
    gradient[k] = sign * (profile[k + 2] - profile[k - 2]);
  const auto peak = std::max_element(gradient.begin() + 3, gradient.end() - 3);
  if (*peak < 0.025) return {};
  const size_t k = size_t(peak - gradient.begin());
  const double a = gradient[k - 1], b = gradient[k + 1];
  const double curvature = a - 2 * *peak + b;
  const double fraction = curvature < -1e-9 ? std::clamp((a - b) / (2 * curvature), -0.5, 0.5) : 0;
  Edge edge;
  edge.position = first + k + fraction;
  edge.strength = *peak;
  return edge;
}

template <class G>
void addEdgeSections(const G& ref, Geometry& geo, int side, double at, bool wideBand) {
  const int lo = wideBand ? geo.width / 10 : geo.lo(side);
  const int hi = wideBand ? geo.width - geo.width / 10 : geo.hi(side);
  auto& sections = geo.sections[side];
  constexpr int count = 24;
  const int reach = edgeSectionRadius(geo.width);
  std::vector<EdgeSection> candidates;
  std::vector<double> strengths;
  for (int n = 0; n < count; ++n) {
    const int a = lo + (hi - lo) * n / count, b = lo + (hi - lo) * (n + 1) / count;
    // On a line nearly cut off by the raster, use both sides of the image. The centre
    // often has too little separation from the subject to read the lip consistently.
    if (wideBand && a >= 2 * geo.width / 5 && b <= 3 * geo.width / 5) continue;
    const Edge e = measureEdgeSection(ref, side, at, reach, geo.bright[side], a, b);
    if (!e.ok()) continue;
    strengths.push_back(e.strength);
    candidates.push_back({a, b, e});
  }
  if (candidates.size() < count / 2) return;
  std::sort(strengths.begin(), strengths.end());
  const double minimum = 0.3 * strengths[size_t(0.9 * (strengths.size() - 1))];
  for (const auto& c : candidates)
    if (c.reference.strength >= minimum) sections.push_back(c);
  if (sections.size() < count / 2) sections.clear();
}

template <class G>
void refineEdgeSections(const G& g, const Geometry& geo, int side, Edge& edge) {
  const auto& sections = geo.sections[side];
  if (sections.empty() || !edge.ok()) return;
  const int reach = edgeSectionRadius(geo.width);
  std::vector<double> shifts;
  std::vector<int> columns;
  for (const auto& s : sections) {
    const double center = s.reference.position + edge.position - geo.sectionAnchor[side];
    const Edge m = measureEdgeSection(g, side, center, reach, geo.bright[side], s.lo, s.hi);
    if (!m.ok() || m.strength < 0.35 * s.reference.strength) continue;
    shifts.push_back(m.position - s.reference.position);
    columns.push_back((s.lo + s.hi) / 2);
  }
  if (shifts.size() < 8) return;
  const double mid = median(shifts);
  const double tol = std::max(1.0, geo.width / 1300.0);
  std::vector<double> agree;
  int left = 0, right = 0;
  for (size_t i = 0; i < shifts.size(); ++i) {
    if (std::abs(shifts[i] - mid) > tol) continue;
    agree.push_back(shifts[i]);
    if (columns[i] < geo.width / 2) ++left;
    else ++right;
  }
  if (agree.size() >= 8 && left >= 2 && right >= 2) {
    edge.position = geo.sectionAnchor[side] + median(agree);
    edge.sectionsMatched = true;
  }
}

// The refined slope looks eight pixels either side of the peak and uses
// up to 15 pixels of context plus the preceding sample for its derivative.
constexpr int kBroadEdgeMargin = 8 + 15 + 1;

// Defocus can spread an aperture transition across ten pixels or more.
// Average along the film before locating the strongest slope. Measuring
// on this scale avoids following grain inside a wide, low-contrast ramp.
template <class G>
Edge broadEdge(const G& g, const Geometry& geo, int side, int radius, double* surround = nullptr) {
  const int dim = vertical(side) ? g.width : g.height;
  const int lo = geo.lo(side), hi = geo.hi(side);
  const bool reverse = inward(side) < 0;
  const int c = surround ? 0 : int(std::lround(geo.center[side]));
  const int center = reverse ? dim - c : c;
  const int first = surround ? 0 : std::max(0, center - radius - kBroadEdgeMargin);
  const int last = std::min(dim, surround ? int(0.22*dim) + 18 : center + radius + kBroadEdgeMargin + 1);
  const int n = last - first;
  if (n < 38) return {};
  const int origin = reverse ? dim - last : first;
  auto p = crossProfile(g, side, origin, n, lo, hi);
  if (reverse) std::reverse(p.begin(), p.end());
  const int begin = surround ? std::max(40, int(0.045*dim)) : std::max(16, center - radius - first);
  const int end = surround ? n - 16 : std::min(n - 16, center + radius - first + 1);
  int at = -1;
  double step = 0;
  for (int i = begin; i < end; ++i) {
    const double s = p[size_t(i+9)] - p[size_t(i-9)];
    if (s > step) { step = s; at = i; }
  }
  if (at < 0 || step < (surround ? 0.025 : 0.010)) return {};
  if (surround) {
    double sharp = 0.;
    for (int i = at - 13; i < at + 10; ++i)
      sharp = std::max(sharp, p[size_t(i+4)] - p[size_t(i)]);
    const double span = p[size_t(at+13)] - p[size_t(at-13)];
    if (span < 1.5*sharp || span > 4.5*sharp) return {};
  }
  // Verify the transition along the edge and estimate the tilt for rotation.
  int seen = 0;
  double sum = 0, sq = 0, x = 0, y = 0, xx = 0, xy = 0;
  constexpr int parts = 12;
  for (int j = 0; j < parts; ++j) {
    const int a = lo + j*(hi-lo)/parts, b = lo + (j+1)*(hi-lo)/parts;
    const int left = at - (surround ? 40 : 14);
    const int right = at + 15;
    auto band = crossProfile(g, side, origin + (reverse ? n - right : left), right - left, a, b);
    if (reverse) std::reverse(band.begin(), band.end());
    const int mid = at - left;
    if (surround) {
      double base = 0;
      for (int k = 0; k < 26; ++k) base += band[size_t(k)] / 26.;
      sum += base; sq += base * base;
    }
    const double contrast = band[size_t(mid+9)] - band[size_t(mid-9)];
    if (contrast < 0.012 || contrast < 0.12*step) continue;
    double weight = 0, moment = 0;
    for (int k = -9; k < 9; ++k) {
      const double v = std::max(0., band[size_t(mid+k+1)] - band[size_t(mid+k)]);
      weight += v; moment += v * (k + 1);
    }
    if (weight <= 0) continue;
    const double u = (a + b - lo - hi) * 0.5, v = moment/weight;
    x += u; y += v; xx += u*u; xy += u*v; ++seen;
  }
  if (seen < (surround ? 5 : 3)) return {};
  if (surround) {
    *surround = sum / parts;
    if (sq / parts - (*surround)*(*surround) > 0.016*0.016) return {};
  }
  const double sigma = std::clamp(0.004 * std::min(g.width, g.height), 3., 6.);
  const int reach = int(std::ceil(2.5 * sigma));
  std::vector<double> slope(17, 0.);
  for (int i = 0; i < int(slope.size()); ++i) {
    const int pos = at + i - 8;
    if (pos <= reach || pos + reach >= n) continue;
    for (int k = -reach; k <= reach; ++k) {
      const double a = p[size_t(pos+k-1)], b = p[size_t(pos+k)];
      slope[size_t(i)] += std::exp(-0.5*k*k/(sigma*sigma)) * (b*b - a*a);
    }
  }
  const int j = int(std::max_element(slope.begin(), slope.end()) - slope.begin());
  if (j == 0 || j + 1 == int(slope.size()) || slope[size_t(j)] <= 0) return {};
  const double a = slope[size_t(j-1)], b = slope[size_t(j)], d = slope[size_t(j+1)];
  const double offset = (a - d) * 0.5 / (a - 2*b + d);
  const double pos = first + at + j - 8 + offset;
  Edge result;
  result.position = reverse ? dim - pos : pos;
  result.strength = step;
  result.fit = 1;
  result.cover = double(seen) / parts;
  const double det = seen*xx - x*x;
  if (det > 0) result.slope = inward(side) * (seen*xy - x*y) / det;
  return result;
}

// The edge of a tightly cropped scan may be just a few pixels from the
// raster. With little room for a line fit, measure the whole margin and
// require independent support along it. Reject black scanner padding.
template <class G>
Edge marginEdge(const G& g, const Geometry& geo, int side, int radius) {
  const int n = std::min(radius, int(std::lround(0.02 * g.width)));
  if (n < 12) return {};
  const int start = side == kLeft ? 0 : g.width - n;
  const int lo = geo.lo(side), hi = geo.hi(side);
  const auto p = crossProfile(g, side, start, n, lo, hi);
  if ((side == kLeft ? p.front() : p.back()) < 0.10) return {};
  Edge e = edgeInProfile(p, start, side, false);
  if (!e.ok() || e.strength < 0.021) return {};
  const double depth = side == kLeft ? e.position : g.width - e.position;
  if (depth < 3.25 || depth > n - 4) return {};
  const int c = int(std::lround(e.position));
  int support = 0, opposite = 0;
  constexpr int parts = 24;
  for (int i = 0; i < parts; ++i) {
    const auto s = crossProfile(g, side, c - 2, 5, lo + i*(hi-lo)/parts, lo + (i+1)*(hi-lo)/parts);
    const double d = inward(side)*(s[4] - s[0]);
    support += d > 0.017;
    opposite += d < -0.03;
  }
  if (support < 6 || opposite > 4) return {};
  e.cover = double(support) / parts;
  e.fit = 1.;
  return e;
}

// Measured edges of one frame.
struct EdgeSet {
  Edge edge[4];
};

template <class G>
EdgeSet measureEdges(const G& g, const Geometry& geo, const bool use[4], int radius) {
  EdgeSet m;
  for (int side = 0; side < 4; ++side) {
    if (!use[side] || !geo.found[side]) continue;
    if (geo.margin[side]) {
      m.edge[side] = marginEdge(g, geo, side, radius);
      continue;
    }
    if (geo.broad[side]) {
      m.edge[side] = broadEdge(g, geo, side, radius);
      continue;
    }
    m.edge[side] = geo.frameLineWidth[side] > 0
      ? frameLineEdge(g, side, geo.center[side], geo.frameLineWidth[side], radius, !geo.bright[side], geo.lo(side), geo.hi(side))
      : findEdge(g, side, geo.center[side], radius, geo.bright[side], geo.lo(side), geo.hi(side),
                 vertical(side) ? geo.width : geo.height);
    if (geo.useFrameLineCenters && geo.frameLineWidth[side] > 0 && m.edge[side].width > 0)
      m.edge[side].position -= 0.5 * inward(side) * m.edge[side].width;
    refineEdgeSections(g, geo, side, m.edge[side]);
  }
  return m;
}

// Correction (right and down, pixels) for one axis from two opposite edges, or NaN when the
// edges cannot be trusted. `a` and `b` are the frame's edges, `ra` and `rb` the reference's.
struct AxisResult {
  double shift = kNaN;
  int used = 0;
  bool disagree = false;
};
inline AxisResult solveAxis(const Edge& a, const Edge& b, const Edge& ra, const Edge& rb, int radius, int dim, bool pairedAperture = false) {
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
    const double tolerance = std::max(1.5, (pairedAperture ? 0.012 : 0.004) * dim);
    if (std::abs(d[0] - d[1]) > tolerance) { r.disagree = true; return r; }
    r.shift = -(d[0] + d[1]) / 2;
  } else if (n == 1) {
    r.shift = -d[0];
  }
  r.used = n;
  return r;
}

// One 2-D template around a perforation hole's vertical wall(s) on the reference frame.
// Compared after shifting the current frame vertically by the measured vertical weave, so
// vertical movement, curved Bell & Howell walls and torn hole corners do not bias sideways tracking.
struct HolePatch {
  int y0 = 0, y1 = 0, ystep = 1;  // trimmed hole rows on the reference frame
  int tx0 = 0, tx1 = 0;           // template columns around the hole wall(s)
  std::vector<float> patch;       // zero-mean reference pixels
  double norm2 = 0;               // sum of squared values in `patch`
  double sum = 0;                 // residual after rounding to float
};

// A severely shrunken print can show only two large holes on each side.
// Their separation changes enough to defeat a single rigid strip match.
// Locate the two bright interiors separately and use their midpoint.
struct LargeHole {
  double x = 0, y = 0, width = 0, height = 0;
};
using HolePair = std::array<LargeHole, 2>;

template <class G>
HolePair largeHoles(const G& g, int side) {
  const int w = g.width, h = g.height, depth = w / 4;
  const int left = side == kLeft ? 0 : w - depth, right = left + depth;
  HolePair pair{};
  if (w < 160 || h < 160) return {};
  for (int half = 0; half < 2; ++half) {
    std::vector<double> centres, widths, rows;
    for (int y = half * h / 2; y < (half + 1) * h / 2; ++y) {
      for (int x = left; x < right;) {
        if (g.at(x, y) < 0.91f) { ++x; continue; }
        const int start = x++;
        while (x < right && g.at(x, y) >= 0.91f) ++x;
        const int span = x - start;
        if (start == left || x == right || span < 0.06*w || span > 0.16*w) continue;
        centres.push_back(0.5 * (start + x));
        widths.push_back(span);
        rows.push_back(y);
      }
    }
    if (rows.size() < 0.05*h || rows.size() > 0.20*h) return {};
    const double mx = median(centres), my = median(rows), width = median(widths);
    double xsum = 0, ysum = 0;
    int count = 0;
    for (size_t j = 0; j < rows.size(); ++j) {
      if (std::abs(centres[j] - mx) > 0.05*width || std::abs(widths[j] - width) > 0.1*width ||
          std::abs(rows[j] - my) > 0.55*rows.size()) continue;
      xsum += centres[j];
      ysum += rows[j];
      ++count;
    }
    if (count < 0.75*rows.size() || width < rows.size() || width > 2.1*rows.size()) return {};
    pair[half] = {xsum/count, ysum/count, width, double(rows.size())};
  }
  const auto& a = pair[0];
  const auto& b = pair[1];
  if (std::abs(a.x - b.x) > 0.07 * (b.y - a.y) || std::abs(a.width - b.width) > 0.12*a.width ||
      std::abs(a.height - b.height) > 0.15*a.height || b.y-a.y < 0.5*h || b.y-a.y > 0.85*h) return {};
  return pair;
}

// A tight scan may show just the inside walls of two large perforations.
// Both can extend past the same side of the scan, and the top and bottom
// of the scan can cut their outer ends. Read only the four surviving walls.
template <class G>
HolePair croppedHoles(const G& g, int side) {
  const int w = g.width, h = g.height, depth = w / 4;
  if (w < 240 || h < 240) return {};
  const auto column = [&](int x) { return side == kLeft ? x : w - 1 - x; };
  std::vector<double> rows(size_t(h), 0.);
  for (int y = 0; y < h; ++y) {
    for (int i = 1; i <= 16; ++i) rows[size_t(y)] += g.at(column(w * i / 256), y);
    rows[size_t(y)] /= 16.;
  }
  auto levels = rows;
  const auto percentile = [&](size_t n) {
    std::nth_element(levels.begin(), levels.begin() + long(n), levels.end());
    return levels[n];
  };
  const double dark = percentile(rows.size() / 4), light = percentile(rows.size() * 9 / 10);
  const double contrast = light - dark;
  if (contrast < 0.22 || !(light > 0)) return {};
  HolePair pair{};
  for (int half : {0, 1}) {
    const int start = half * h / 2, end = (half + 1) * h / 2;
    int a = start, b = start;
    for (int y = start; y < end;) {
      if (!(rows[size_t(y)] > light - 0.12 * contrast)) { ++y; continue; }
      const int first = y++;
      while (y < end && rows[size_t(y)] > light - 0.12 * contrast) ++y;
      if (y - first > b - a) { a = first; b = y; }
    }
    const int span = b - a;
    if (span < h / 8 || span > h / 3 || (half == 0 ? a : h - b) > h / 12) return {};
    const int along = half == 0 ? b : a;
    const int reach = std::max(7, h / 64);
    const auto it = rows.begin() + along;
    const Edge lip = edgeInProfile({it - reach, it + reach}, along - reach, half == 0 ? kBottom : kTop, false);
    if (!lip.ok() || lip.strength < 0.07 * contrast) return {};
    std::vector<double> cols(size_t(depth), 0.), row(size_t(depth), 0.), positions;
    for (int i = 0; i < 32; ++i) {
      const int y = a + span * (16 + 3*i) / 128;
      for (int x = 0; x < depth; ++x) {
        row[size_t(x)] = g.at(column(x), y);
        cols[size_t(x)] += row[size_t(x)] / 32.;
      }
      if (i < 4 || i >= 28) continue;
      const Edge e = edgeInProfile(row, 0, kRight, false);
      if (e.ok() && e.strength >= 0.055*contrast && e.position >= 0.07*w && e.position <= 0.20*w)
        positions.push_back(e.position);
    }
    const Edge wall = edgeInProfile(cols, 0, kRight, false);
    if (!wall.ok() || wall.strength < 0.055 * contrast || wall.position < 0.07*w || wall.position > 0.20*w) return {};
    // A sharp tear can dominate the average even when most of the wall
    // is intact. Keep the averaged edge unless a majority of the central
    // rows put the wall clearly to the same side of it.
    double x = wall.position;
    const double tolerance = std::max(1.5, 0.004*w);
    int left = 0, right = 0;
    for (double p : positions) {
      if (std::abs(p - x) > 0.025*w) continue;
      left += p < x - tolerance;
      right += p > x + tolerance;
    }
    if (left > 12 || right > 12) x = median(positions);
    if (cols[size_t(x) + w / 40] > light - 0.25*contrast) return {};
    pair[size_t(half)] = {side == kLeft ? x : w - x, lip.position, x, double(span)};
  }
  const auto& a = pair[0];
  const auto& b = pair[1];
  if (std::abs(a.x - b.x) > 0.025*w || b.y - a.y < 0.40*h || b.y - a.y > 0.68*h) return {};
  return pair;
}

// A tear can move an entire perforation wall. On a tight scan with a
// visible aperture, check the two picture edges too. Coordinates run from
// the perforated side towards the opposite margin on either orientation.
struct CroppedGate {
  double first = kNaN, last = kNaN, margin = kNaN;
  bool found() const { return std::isfinite(first) && std::isfinite(last) && std::isfinite(margin); }
};

template <class G>
CroppedGate croppedGate(const G& g, int side, const HolePair& pair) {
  const int w = g.width, h = g.height, r = std::max(2, w/320);
  const int wall = int(std::lround(0.5*(pair[0].width + pair[1].width)));
  const int start = std::max(0, wall - w/40), end = std::min(w/4, wall + w/30);
  const int opposite = w - w/8;
  // A dark band with a bright outer edge distinguishes the opposite
  // margin from a vertical feature in a moving picture.
  std::vector<double> first, last, outside;
  std::vector<double> sum(size_t(w/8) + 1);
  for (int i = 0; i < 16; ++i) {
    auto profile = [&](int x0, int x1) {
      for (int x = x0; x < x1; ++x) {
        double value = 0;
        for (int j = 0; j < 6; ++j)
          value += g.at(side == kLeft ? x : w-1-x, h/4 + (12*i + 2*j + 1)*h/384);
        sum[size_t(x-x0+1)] = sum[size_t(x-x0)] + value / 6;
      }
    };
    // Difference of adjacent means. A wider support on large scans
    // keeps grain and fine scratches from displacing a soft edge.
    auto locate = [&](int lo, int hi, double sign) {
      const auto slope = [&](int x) { return sign * (sum[x+r] - 2*sum[x] + sum[x-r]) / r; };
      int peak = -1;
      double best = 0.015;
      for (int x = std::max(lo, r+1); x < hi; ++x) {
        const double v = slope(x);
        if (v > best) { best = v; peak = x; }
      }
      if (peak < 0) return kNaN;
      const double a = slope(peak-1), b = slope(peak+1), d = 2*best - a - b;
      return peak + (d > 1e-9 ? std::clamp(0.5*(b-a)/d, -0.5, 0.5) : 0.);
    };
    profile(start, end);
    const double a = locate(0, end-start-r, 1);
    if (std::isfinite(a)) first.push_back(start + a);
    profile(opposite, w);
    const double b = locate(0, w-opposite-r, 1);
    if (!std::isfinite(b)) continue;
    outside.push_back(opposite + b);
    const double c = locate(int(b) - w/20, int(b) - std::max(3, w/200), -1);
    if (std::isfinite(c)) last.push_back(opposite + c);
  }
  auto supported = [&](const std::vector<double>& x, size_t required) {
    if (x.size() < required) return kNaN;
    const double centre = median(x);
    std::vector<double> close;
    for (double p : x) if (std::abs(p - centre) < 0.008*w) close.push_back(p);
    return close.size() >= required ? median(close) : kNaN;
  };
  const double a = supported(first, 8), b = supported(last, 9), c = supported(outside, 12);
  if (!(c - b >= 0.005*w && c - b <= 0.05*w)) return {};
  return {a, b, c - b};
}

// Perforation strip: rows of the margin on one side, compared by 1-D profiles and 2-D hole patches.
struct Strip {
  bool found = false;
  int side = kLeft;          // kLeft or kRight
  int x0 = 0, x1 = 0;        // columns of the strip
  int hole0 = 0, hole1 = 0;  // columns where the holes are (rows vary most there)
  int y0 = 0, y1 = 0;        // rows compared
  std::vector<double> rows;  // reference row profile (over the hole columns), with margin
  std::vector<double> cols;  // reference column variation profile, with margin
  std::vector<double> colsHalf[2];  // the same for the upper and lower half of the rows
  // Sideways, preferred: the mean of the rows inside the holes, whose sides are the sharpest
  // vertical edges of the strip (all rows, upper half, lower half). Empty when the reference
  // frame shows too few hole rows.
  std::vector<double> holeCols, holeColsHalf[2];
  int hx0 = 0, hx1 = 0;     // columns of that reading: both sides of the holes, with search margin
  int side0 = 0, side1 = 0; // the sides of the holes on the reference frame
  // 2-D per-hole sideways templates (used after vertical alignment; works on both full holes
  // and holes clipped by the scan border).
  std::vector<HolePatch> holePatches;
  int patchRx = 0;          // horizontal search margin for holePatches
  int wallX0 = 0, wallX1 = 0;  // horizontal pixel extent needed for holePatches
  bool brightHoles = true;  // holes brighter than the film around them (prints, most scans)
  bool singleHole = false;  // verified single perforation per frame (e.g. Super 8)
  int radius = 0;   // search distance the profiles were built with (vertical)
  int radiusX = 0;  // horizontal search distance
  bool cropped = false;
  CroppedGate gate;
  HolePair pair{};  // separately measured large holes when a rigid strip fails
  int pitch = 0;    // distance between holes in rows, 0 when it cannot be measured
};

// Pixel rectangle needed from a frame to read this strip (for hosts that fetch parts of the image).
inline void stripBounds(const Strip& s, int radius, int& x0, int& x1, int& y0, int& y1) {
  const int rr = std::max(s.radius, radius);
  x0 = s.x0;
  x1 = s.x1;
  y0 = s.y0 - rr;
  y1 = s.y1 + rr;
  if (!s.holeCols.empty()) { x0 = std::min(x0, s.hx0); x1 = std::max(x1, s.hx1); }
  if (!s.holePatches.empty()) {
    x0 = std::min(x0, s.wallX0);
    x1 = std::max(x1, s.wallX1);
    for (const HolePatch& hp : s.holePatches) {
      y0 = std::min(y0, hp.y0 - rr);
      y1 = std::max(y1, hp.y1 + rr);
    }
  }
}

// Distance between perforations in a row profile: the first strong repeat of the pattern.
inline int profilePitch(const std::vector<double>& p) {
  const int n = int(p.size());
  if (n < 48) return 0;
  double m = 0;
  for (double v : p) m += v;
  m /= n;
  // Lags up to 90% of the strip: 16 mm and Regular 8 mm have one hole per frame, so a full-overscan
  // scan can show two holes separated by 76-88% of the strip height. Require a slightly stricter
  // peak above 75% where the overlap is shorter.
  const int baseLag = n - std::max(24, n / 4);
  const int maxLag = n - std::max(24, n / 10);
  std::vector<double> c(size_t(maxLag + 1), 0.0);
  double c0 = 0;
  for (int k = 0; k < n; ++k) c0 += (p[size_t(k)] - m) * (p[size_t(k)] - m);
  if (c0 <= 1e-12) return 0;
  for (int lag = 1; lag <= maxLag; ++lag) {
    double s = 0;
    for (int k = 0; k + lag < n; ++k) s += (p[size_t(k)] - m) * (p[size_t(k + lag)] - m);
    c[size_t(lag)] = s / c0 * double(n) / double(n - lag);
  }
  // Skip the central peak, then take the first local maximum that clearly repeats.
  int lag = 1;
  while (lag < maxLag && c[size_t(lag)] > 0) ++lag;
  for (; lag < maxLag; ++lag) {
    const double minCorr = lag > baseLag ? 0.55 : 0.50;
    if (c[size_t(lag)] >= minCorr && c[size_t(lag)] >= c[size_t(lag - 1)] && c[size_t(lag)] >= c[size_t(lag + 1)]) return lag;
  }
  return 0;
}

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

// Mean of each column x0..x1 over the rows y0..y1 that lie inside a hole: rows whose mean over
// the hole columns is past halfway from the typical row to the most extreme one (brightest, or
// darkest for dark holes). Each run of such rows is trimmed by a sixth at both ends, where the
// rounded corners of the hole are. Empty when fewer than 8 rows remain.
// The sides of a hole are the strongest vertical edges in the strip. The variation of whole
// columns (colProfile) also carries the frame line, dirt and the picture between the holes, and
// on some scans locks to the scanner's pixel pattern instead.
template <class G>
std::vector<double> holeColProfile(const G& g, const Strip& s, int x0, int x1, int y0, int y1, int* longestRun = nullptr) {
  if (y1 - y0 < 16 || x1 <= x0) return {};
  const auto rows = rowProfile(g, s.hole0, s.hole1, y0, y1);
  const double med = median(rows);
  double ext = med;
  for (double v : rows) ext = s.brightHoles ? std::max(ext, v) : std::min(ext, v);
  if (std::abs(ext - med) < 0.02) return {};
  const double thr = med + 0.5 * (ext - med);
  std::vector<int> use;
  const int n = int(rows.size());
  for (int k = 0; k < n;) {
    if ((rows[size_t(k)] - thr) * (ext - med) <= 0) { ++k; continue; }
    int e = k;
    while (e < n && (rows[size_t(e)] - thr) * (ext - med) > 0) ++e;
    if (longestRun) *longestRun = std::max(*longestRun, e - k);
    const int cut = (e - k) / 6;
    for (int y = k + cut; y < e - cut; ++y) use.push_back(y0 + y);
    k = e;
  }
  if (use.size() < 8) return {};
  std::vector<double> p(size_t(x1 - x0), 0.0);
  for (int y : use)
    for (int x = x0; x < x1; ++x) p[size_t(x - x0)] += g.at(x, y);
  for (double& v : p) v /= double(use.size());
  return p;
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
  // Accumulate neighbouring offsets together so a vector instruction
  // processes several correlations without reordering any of the sums.
  constexpr int lanes = 8;
  int s = 0;
  for (; s + lanes <= 2 * radius + 1; s += lanes) {
    double mean[lanes]{}, variance[lanes]{}, covariance[lanes]{};
    for (int k = 0; k < n; ++k)
      for (int j = 0; j < lanes; ++j) mean[j] += ref[size_t(s + k + j)];
    for (double& m : mean) m /= n;
    for (int k = 0; k < n; ++k) {
      const double b = cur[size_t(k)] - cm;
      for (int j = 0; j < lanes; ++j) {
        const double a = ref[size_t(s + k + j)] - mean[j];
        variance[j] += a * a;
        covariance[j] += a * b;
      }
    }
    for (int j = 0; j < lanes; ++j)
      if (variance[j] > 1e-12) score[size_t(s + j)] = covariance[j] / std::sqrt(variance[j] * cv);
  }
  for (; s <= 2 * radius; ++s) {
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
  for (s = 1; s <= 2 * radius; ++s)
    if (score[size_t(s)] > score[size_t(best)]) best = s;
  if (quality) *quality = score[size_t(best)];
  if (best == 0 || best == 2 * radius || score[size_t(best)] < 0.5) return kNaN;
  // At an exact match an asymmetric neighbour (such as the end of a
  // clipped hole) can only bias the subpixel fit away from the peak.
  if (score[size_t(best)] >= 1.0 - 1e-12) return double(radius - best);
  const double a = score[size_t(best - 1)], b = score[size_t(best)], c = score[size_t(best + 1)];
  const double curve = a - 2 * b + c;
  const double frac = curve < 0 ? (a - c) / (2 * curve) : 0.0;
  // Reference sample s+k matches current sample k: the current frame moved by radius - s.
  return double(radius) - (best + frac);
}

// Sets up the sideways reading by the sides of the holes (side0..side1 on the reference frame),
// with search distance `radius`.
template <class G>
void readHoleSides(Strip& s, const G& ref, int side0, int side1, int radius) {
  const int pad = std::max(8, (side1 - side0) / 10);
  s.side0 = side0;
  s.side1 = side1;
  s.hx0 = std::max(0, side0 - radius - pad);
  s.hx1 = std::min(ref.width, side1 + radius + pad);
  const int ym = (s.y0 + s.y1) / 2;
  s.holeCols = holeColProfile(ref, s, s.hx0, s.hx1, s.y0, s.y1);
  s.holeColsHalf[0] = holeColProfile(ref, s, s.hx0, s.hx1, s.y0, ym);
  s.holeColsHalf[1] = holeColProfile(ref, s, s.hx0, s.hx1, ym, s.y1);
}

// Builds 2-D templates around each visible perforation hole's vertical wall(s) on the reference
// frame. Isolates the hole from nearby static edges (such as the picture aperture edge) by
// subtracting the non-hole rows from the hole rows: only the sprocket holes differ between them.
// Works both when both sides of a hole are inside the scan and when one side is clipped at the
// image border (e.g. 35 mm Bell & Howell prints).
template <class G>
void buildHolePatches(Strip& s, const G& ref, const Geometry& geo, int side, int radius) {
  s.holePatches.clear();
  s.patchRx = 0;
  s.wallX0 = s.x0;
  s.wallX1 = s.x1;
  s.side = side;
  if ((s.pitch <= 0 && !s.singleHole) || s.y1 - s.y0 < 16 || s.hole1 <= s.hole0) return;
  const int w = ref.width;
  const auto rp = rowProfile(ref, s.hole0, s.hole1, s.y0, s.y1);
  auto sortedRp = rp;
  std::sort(sortedRp.begin(), sortedRp.end());
  const double med = sortedRp[sortedRp.size() / 2];
  const double ext = s.brightHoles ? sortedRp[size_t(0.95 * (sortedRp.size() - 1))] : sortedRp[size_t(0.05 * (sortedRp.size() - 1))];
  if (std::abs(ext - med) < 0.02) return;
  const double thr = med + 0.5 * (ext - med);
  const double pol = s.brightHoles ? 1.0 : -1.0;
  const int n = int(rp.size());
  const int spanRef = s.pitch > 0 ? s.pitch : n;
  const int minRun = std::max(10, spanRef / 16);
  const int maxRun = int(0.65 * spanRef);
  std::vector<std::pair<int, int>> holes;
  std::vector<char> isHole(size_t(n), 0);
  for (int k = 0; k < n;) {
    if ((rp[size_t(k)] - thr) * pol <= 0) { ++k; continue; }
    int e = k;
    while (e < n && (rp[size_t(e)] - thr) * pol > 0) ++e;
    for (int y = std::max(0, k - 4); y < std::min(n, e + 4); ++y) isHole[size_t(y)] = 1;
    if (e - k >= minRun && e - k < maxRun) {
      const int cut = std::max(2, (e - k) / 5);
      if (e - k - 2 * cut >= 6) holes.push_back({s.y0 + k + cut, s.y0 + e - cut});
    }
    k = e;
  }
  if (holes.empty()) return;
  if (s.singleHole && holes.size() == 1 && holes[0].second - holes[0].first >= 24) {
    const int ya = holes[0].first, yb = holes[0].second, ym = (ya + yb) / 2;
    holes = {{ya, ym}, {ym, yb}};
  }
  std::vector<int> hRows, nRows;
  for (auto [ya, yb] : holes)
    for (int y = ya; y < yb; ++y) hRows.push_back(y);
  for (int k = 0; k < n; ++k)
    if (!isHole[size_t(k)] && (rp[size_t(k)] - thr) * pol < 0) nRows.push_back(s.y0 + k);
  if (hRows.size() < 8 || nRows.size() < 8) return;
  const int span = std::max(radius + 16, int(0.08 * w));
  const int bx0 = std::max(0, s.hole0 - span), bx1 = std::min(w, s.hole1 + span);
  const int bw = bx1 - bx0;
  if (bw < 12) return;
  std::vector<double> diff(size_t(bw), 0.0);
  for (int y : hRows)
    for (int x = bx0; x < bx1; ++x) diff[size_t(x - bx0)] += ref.at(x, y) / double(hRows.size());
  for (int y : nRows)
    for (int x = bx0; x < bx1; ++x) diff[size_t(x - bx0)] -= ref.at(x, y) / double(nRows.size());
  for (double& v : diff) v *= pol;
  int c = std::clamp((s.hole0 + s.hole1) / 2 - bx0, 0, bw - 1);
  for (int k = std::max(0, s.hole0 - bx0); k < std::min(bw, s.hole1 - bx0); ++k)
    if (diff[size_t(k)] > diff[size_t(c)]) c = k;
  const double peak = diff[size_t(c)];
  if (peak < 0.02) return;
  int lw = -1, rw = -1;
  for (int k = c; k >= 0; --k)
    if (diff[size_t(k)] <= 0.5 * peak) { lw = bx0 + k; break; }
  for (int k = c; k < bw; ++k)
    if (diff[size_t(k)] <= 0.5 * peak) { rw = bx0 + k; break; }
  const int reach = std::max(4, w / 150);
  auto sharp = [&](int x) {
    if (x < 0) return false;
    const int k = x - bx0;
    const int k0 = std::max(0, k - reach), k1 = std::min(bw - 1, k + reach);
    return std::abs(diff[size_t(k1)] - diff[size_t(k0)]) >= 0.45 * peak;
  };
  const int edgeMargin = std::max(12, int(0.008 * w));
  const bool hasL = lw > edgeMargin && sharp(lw);
  const bool hasR = rw >= 0 && rw < w - 1 - edgeMargin && sharp(rw);
  int tx0 = 0, tx1 = 0;
  if (hasL && hasR && rw - lw >= std::max(8, int(0.015 * w))) {
    const int pad = std::max(4, std::min(16, (rw - lw) / 8));
    tx0 = std::max(0, lw - pad);
    tx1 = std::min(w, rw + pad);
  } else if (!hasL && hasR && s.hole0 <= edgeMargin) {
    const int inSpan = std::max(12, std::min(32, std::max(12, (rw - s.hole0) / 2)));
    const int outSpan = std::max(6, std::min(14, w / 200));
    tx0 = std::max(0, rw - inSpan);
    tx1 = std::min(w, rw + outSpan);
  } else if (hasL && !hasR && s.hole1 >= w - 1 - edgeMargin) {
    const int inSpan = std::max(12, std::min(32, std::max(12, (s.hole1 - lw) / 2)));
    const int outSpan = std::max(6, std::min(14, w / 200));
    tx0 = std::max(0, lw - outSpan);
    tx1 = std::min(w, lw + inSpan);
  } else {
    return;
  }
  if (side == kLeft && geo.found[kLeft] && rw >= 0 && geo.center[kLeft] > rw + 4)
    tx1 = std::min(tx1, int(geo.center[kLeft]) - 2);
  if (side == kRight && geo.found[kRight] && lw >= 0 && geo.center[kRight] < lw - 4)
    tx0 = std::max(tx0, int(geo.center[kRight]) + 2);
  // Never let the horizontal search cross the nearby picture aperture edge (which has the same
  // bright-to-dark polarity as the hole wall and sits ~35-60 px away on 35 mm prints).
  int maxRx = std::min({radius, std::max(16, int(0.025 * w)), tx0, w - tx1});
  if (side == kLeft && geo.found[kLeft] && geo.center[kLeft] > tx1 + 8)
    maxRx = std::min(maxRx, int(geo.center[kLeft]) - tx1 - 6);
  if (side == kRight && geo.found[kRight] && geo.center[kRight] < tx0 - 8)
    maxRx = std::min(maxRx, tx0 - int(geo.center[kRight]) - 6);
  const int rxPatch = maxRx;
  if (tx1 - tx0 < 10 || rxPatch < 8) return;
  for (auto [ya, yb] : holes) {
    HolePatch hp;
    hp.y0 = ya; hp.y1 = yb;
    hp.ystep = std::max(1, (yb - ya) / 32);
    hp.tx0 = tx0; hp.tx1 = tx1;
    double mean = 0;
    int count = 0;
    for (int y = ya; y < yb; y += hp.ystep)
      for (int x = tx0; x < tx1; ++x) { mean += ref.at(x, y); ++count; }
    if (count < 16) continue;
    mean /= double(count);
    hp.patch.reserve(size_t(count));
    double n2 = 0;
    for (int y = ya; y < yb; y += hp.ystep)
      for (int x = tx0; x < tx1; ++x) {
        const float d = float(ref.at(x, y) - mean);
        hp.patch.push_back(d);
        hp.sum += d;
        n2 += double(d) * d;
      }
    if (n2 <= 1e-9) continue;
    // Verify the patch actually contains a vertical hole edge (not flat film base + grain).
    double colMin = 1e30, colMax = -1e30;
    const int pw = tx1 - tx0;
    const int nRowsP = int(hp.patch.size()) / pw;
    for (int cx = 0; cx < pw; ++cx) {
      double m = 0;
      for (int ry = 0; ry < nRowsP; ++ry) m += double(hp.patch[size_t(ry) * pw + cx]);
      m /= double(nRowsP);
      colMin = std::min(colMin, m);
      colMax = std::max(colMax, m);
    }
    if (colMax - colMin < 0.03) continue;
    hp.norm2 = n2;
    s.holePatches.push_back(std::move(hp));
  }
  if (!s.holePatches.empty()) {
    s.patchRx = rxPatch;
    s.wallX0 = tx0 - rxPatch;
    s.wallX1 = tx1 + rxPatch;
    FGS_LOG("2D hole patches (%s): %zu holes, cols %d-%d, rx %d\n", side == kLeft ? "left" : "right", s.holePatches.size(), tx0, tx1, rxPatch);
  }
}

// A nearby aperture limits the search on a single row. With matching rows
// on both sides we can look farther and check any inward match against
// the other row. Keep the smaller radius for single-row measurements.
inline void allowPairedWallSearch(Strip& a, Strip& b, int width) {
  if (a.holePatches.size() < 2 || b.holePatches.size() < 2) return;
  for (Strip* s : {&a, &b}) {
    const auto& p = s->holePatches.front();
    const int radius = std::min({s->radiusX, std::max(16, int(0.025 * width)), p.tx0, width - p.tx1});
    if (radius > s->patchRx) {
      s->wallX0 = p.tx0 - radius;
      s->wallX1 = p.tx1 + radius;
    }
  }
}

using WallMatches = std::vector<std::pair<double, double>>;

// Per-hole 2-D horizontal displacement (current relative to reference, +right) after shifting
// vertically by `dyShift`. Returns (dx, y_mid) for every hole that matches clearly.
template <class G>
WallMatches measureHolePatchesX(const G& g, const Strip& s, double dyShift, bool paired = false) {
  WallMatches out;
  if (!std::isfinite(dyShift) || s.holePatches.empty() || s.patchRx < 2) return out;
  const int iy = int(std::lround(dyShift));
  const int rx = paired ? s.holePatches.front().tx0 - s.wallX0 : s.patchRx;
  std::vector<double> score(size_t(2 * rx + 1), -2.0), scores;
  for (const HolePatch& hp : s.holePatches) {
    if (hp.y0 + iy < g.y0 || hp.y1 + iy > g.y0 + g.height || hp.tx0 - rx < g.x0 || hp.tx1 + rx > g.x0 + g.width) continue;
    const int nPix = int(hp.patch.size());
    std::fill(score.begin(), score.end(), -2.0);
    for (int sh = -rx; sh <= rx; ++sh) {
      // Accumulate the three terms of centred correlation in one pass.
      double sum = 0, squares = 0, product = 0;
      size_t idx = 0;
      for (int y = hp.y0; y < hp.y1; y += hp.ystep)
        for (int x = hp.tx0; x < hp.tx1; ++x, ++idx) {
          const double v = g.at(x + sh, y + iy);
          sum += v;
          squares += v * v;
          product += v * hp.patch[idx];
        }
      const double mean = sum / nPix;
      const double cv = squares - mean * sum;
      const double cov = product - mean * hp.sum;
      if (cv > 1e-12) score[size_t(sh + rx)] = cov / std::sqrt(cv * hp.norm2);
    }
    int best = 0;
    for (int k = 1; k <= 2 * rx; ++k)
      if (score[size_t(k)] > score[size_t(best)]) best = k;
    if (best <= 0 || best >= 2 * rx || score[size_t(best)] < 0.65) continue;
    const double a = score[size_t(best - 1)], b = score[size_t(best)], c = score[size_t(best + 1)];
    const double curve = a - 2 * b + c;
    const double frac = curve < -1e-9 ? std::clamp(0.5 * (a - c) / curve, -0.5, 0.5) : 0.0;
    out.push_back({double(best - rx) + frac, 0.5 * (hp.y0 + hp.y1)});
    scores.push_back(b);
  }
  // An intact hole matches its reference almost exactly. A hole that matches clearly worse than
  // the best ones on the same frame and lands away from them has something beside it (edge
  // print, a scratch, dirt) pulling the match sideways: left out. Weaker matches that agree are
  // kept, so worn perforations still average out.
  if (out.size() > 1) {
    const double top = *std::max_element(scores.begin(), scores.end());
    std::vector<double> strong;
    for (size_t k = 0; k < out.size(); ++k)
      if (scores[k] >= top - 0.15) strong.push_back(out[k].first);
    const double centre = median(strong);
    WallMatches kept;
    for (size_t k = 0; k < out.size(); ++k)
      if (scores[k] >= top - 0.15 || std::abs(out[k].first - centre) <= 2.0) kept.push_back(out[k]);
    out.swap(kept);
  }
  return out;
}

// Automatic reference selection tries different orders and subsets of the
// same samples. A band of columns at a particular radius has the same pairwise
// correlations in every trial. Keep just those scores for this setup, then
// take the minimum over the frames in each trial (which may omit a splice).
template <class G>
struct StripScores {
  struct Band {
    std::once_flag once;
    std::vector<double> contrast;
    std::vector<std::vector<double>> quality;
  };
  const std::vector<const G*>& samples;
  std::mutex mutex;
  std::map<std::array<int, 5>, Band> bands;

  explicit StripScores(const std::vector<const G*>& frames) : samples(frames) {}

  std::vector<double> compare(const std::vector<const G*>& frames, int x0, int bin, int bins, int radius) {
    std::vector<size_t> index;
    for (const G* f : frames) {
      const auto it = std::find(samples.begin(), samples.end(), f);
      if (it == samples.end()) return StripScores(frames).compare(frames, x0, bin, bins, radius);
      index.push_back(size_t(it - samples.begin()));
    }
    const G& ref = *frames.front();
    const int y0 = radius + 4, y1 = ref.height - radius - 4;
    Band& band = [&]() -> Band& {
      std::lock_guard<std::mutex> lock(mutex);
      return bands[{int(index.front()), x0, bin, bins, radius}];
    }();
    std::call_once(band.once, [&] {
      band.contrast.assign(size_t(bins), 0.);
      band.quality.assign(samples.size(), std::vector<double>(size_t(bins), 1.));
      for (int b = 0; b < bins; ++b) {
        const int c0 = x0 + b * bin, c1 = c0 + bin;
        const auto cur = rowProfile(ref, c0, c1, y0, y1);
        double m = 0, q = 0;
        for (double v : cur) { m += v; q += v * v; }
        m /= cur.size();
        const double sd = std::sqrt(std::max(0.0, q / cur.size() - m * m));
        if (sd < 0.004) continue;
        band.contrast[size_t(b)] = sd;
        for (size_t f = 0; f < samples.size(); ++f) {
          if (samples[f] == &ref) continue;
          const auto other = rowProfile(*samples[f], c0, c1, y0 - radius, y1 + radius);
          double quality = 0;
          bestShift(other, cur, radius, &quality);
          band.quality[f][size_t(b)] = quality;
        }
      }
    });
    auto score = band.contrast;
    for (size_t b = 0; b < score.size(); ++b) {
      double worst = 1;
      for (size_t f = 1; f < index.size(); ++f) worst = std::min(worst, band.quality[index[f]][b]);
      score[b] *= std::max(0.0, worst);
    }
    return score;
  }
};

// Finds the perforation strip on the chosen side (0 left, 1 right) of the reference frame, in
// the margin between the image border and the picture edge. Perforations repeat the same
// pattern on every frame; a soundtrack or dirt changes, and a plain margin does not vary at
// all. So each group of columns is scored by how much it varies down the frame times how
// well its pattern reappears (within the search distance) on the other sample frames.
template <class G>
Strip detectStrip(const std::vector<const G*>& frames, const Geometry& geo, int side, int radius,
                  StripScores<G>* scores = nullptr) {
  Strip s;
  if (frames.empty()) return s;
  const G& ref = *frames.front();
  const int w = ref.width, h = ref.height;
  // If this side has stationary digital pillarbox padding with no physical film margin inside it,
  // anything further inward is cropped picture content — never search it for perforations.
  // The one exception: a sliver of holes cut off by the padding (a scan cropped close to the
  // film). It sits right inside the padding and repeats like holes; only that is looked for.
  const bool padded = std::isfinite(geo.padPos[side]) && !geo.found[side];
  // Search between the image border and the picture edge. An "edge" with no room outside it is
  // the film's own edge beyond the holes (or the scan border), so the usual margin is searched.
  double edge = geo.found[side] ? geo.center[side] : (side == kLeft ? 0.2 * w : 0.8 * w);
  if (padded) edge = side == kLeft ? geo.padPos[side] + 0.06 * w + radius + 4 : geo.padPos[side] - 0.06 * w - radius - 4;
  if (side == kLeft ? edge - radius - 4 < 12 : w - (edge + radius + 4) < 12) {
    // Only fall back to the outer 20% margin when the detected edge hugs the scan border (< 1.5%,
    // i.e., the film's outer physical edge beyond the perforations). When an aperture border sits
    // >= 1.5% inside the scan with no room outside it (edge-only overscan), never jump inward into
    // picture content to search for perforations.
    const double edgeDepth = side == kLeft ? edge : (w - edge);
    if (geo.found[side] && edgeDepth >= 0.015 * w) return s;
    edge = side == kLeft ? 0.2 * w : 0.8 * w;
  }
  int x0 = side == kLeft ? 0 : int(edge) + radius + 4;
  int x1 = side == kLeft ? int(edge) - radius - 4 : w;
  if (padded) { if (side == kLeft) x0 = std::max(0, int(geo.padPos[side]) - 2); else x1 = std::min(w, int(geo.padPos[side]) + 3); }
  if (x1 - x0 < 12) return s;
  s.y0 = radius + 4;
  s.y1 = h - radius - 4;
  if (s.y1 - s.y0 < 64) return s;
  const int bin = std::max(2, (x1 - x0) / 60);
  const int bins = (x1 - x0) / bin;
  const auto score = scores ? scores->compare(frames, x0, bin, bins, radius)
                            : StripScores<G>(frames).compare(frames, x0, bin, bins, radius);
  const double best = *std::max_element(score.begin(), score.end());
  if (best <= 0) return s;
  // The holes form a wide band of consistent columns that repeats periodically down the strip.
  // Reject very narrow bands (< 1.1% of frame width), which are optical soundtracks or scratches
  // rather than sprocket holes (35 mm / 16 mm / 8 mm holes are 1.4-18% wide even when clipped).
  // Try the standard 0.25*best threshold first; only if no periodic band appears there (e.g. a
  // brighter shaded margin beside the holes swamps `best`), lower to 0.15*best to find the holes.
  const int minBandW = std::max(8, int(0.011 * w));
  int a = -1, z = -1;
  double bestSum = 0;
  int pa = -1, pz = -1;
  double bestPerSum = 0;
  for (double thr : {0.25, 0.15}) {
    for (int k = 0; k < bins;) {
      if (score[size_t(k)] <= thr * best) { ++k; continue; }
      int e = k;
      double sum = 0;
      while (e < bins && score[size_t(e)] > thr * best) sum += score[size_t(e++)];
      const int p = profilePitch(rowProfile(ref, x0 + k * bin, x0 + e * bin, s.y0, s.y1));
      // A narrow band is kept only when it repeats like holes: a sliver of holes cut off by the
      // scan does, a soundtrack or a scratch does not.
      if ((e - k) * bin < minBandW && p <= 0) { k = e; continue; }
      // Beside digital padding, holes cut off by it touch it, and only a sliver of them shows,
      // narrower than a whole hole (2.5% of the width or more): a wide band that repeats next
      // to the padding is the picture (a window, a screen).
      if (padded && ((side == kLeft ? x0 + k * bin > geo.padPos[side] + 4 : x0 + e * bin < geo.padPos[side] - 4) || (e - k) * bin >= 0.025 * w)) { k = e; continue; }
      if (p > 0 && sum > bestPerSum) { bestPerSum = sum; pa = k; pz = e - 1; }
      k = e;
    }
    if (pa >= 0) break;
  }
  if (pa < 0 && padded) return s;
  if (pa >= 0) {
    a = pa; z = pz;
  } else {
    for (int k = 0; k < bins;) {
      if (score[size_t(k)] <= 0.25 * best) { ++k; continue; }
      int e = k;
      double sum = 0;
      while (e < bins && score[size_t(e)] > 0.25 * best) sum += score[size_t(e++)];
      if ((e - k) * bin < minBandW) { k = e; continue; }
      if (sum > bestSum) { bestSum = sum; a = k; z = e - 1; }
      k = e;
    }
  }
  if (a < 0) return s;
  s.hole0 = x0 + a * bin;
  s.hole1 = x0 + (z + 1) * bin;
  {
    const auto rawRp = rowProfile(ref, s.hole0, s.hole1, s.y0, s.y1);
    auto held = rawRp;
    std::sort(held.begin(), held.end());
    const double hi = held[size_t(0.95 * (held.size() - 1))];
    const double lo = held[size_t(0.05 * (held.size() - 1))];
    const double mid = 0.5 * (lo + hi);
    int nHi = 0;
    for (double v : rawRp) nHi += v > mid;
    const double fracHi = double(nHi) / double(rawRp.size());
    if (fracHi < 0.42) s.brightHoles = true;
    else if (fracHi > 0.58) s.brightHoles = false;
    else {
      // Near 50% duty cycle: the hole rows have a sharp horizontal step against the film base
      // beside them, while the solid film-base rows between holes are horizontally flat.
      const int cx0 = std::max(0, s.hole0 - std::max(12, s.hole1 - s.hole0));
      const int cx1 = std::min(w, s.hole1 + std::max(12, s.hole1 - s.hole0));
      auto horizSpread = [&](bool takeHi) {
        std::vector<double> col(size_t(cx1 - cx0), 0.0);
        int cnt = 0;
        for (int k = 0; k < int(rawRp.size()); ++k) {
          if ((rawRp[size_t(k)] > mid) != takeHi) continue;
          for (int x = cx0; x < cx1; ++x) col[size_t(x - cx0)] += ref.at(x, s.y0 + k);
          ++cnt;
        }
        if (!cnt) return 0.0;
        double mn = 1e30, mx = -1e30;
        for (double v : col) { v /= cnt; mn = std::min(mn, v); mx = std::max(mx, v); }
        return mx - mn;
      };
      s.brightHoles = horizSpread(true) >= horizSpread(false);
    }
  }
  // The columns found are where rows vary most, which on large holes is only their inside. The
  // sides of the holes, the sharpest sideways feature of the strip, must be in what is compared:
  // they are found on the rows inside the holes, where the profile falls halfway from the hole
  // to the film beside it.
  // Only holes with both sides inside the strip are read this way; anything else (a picture
  // band, a soundtrack, a strip without clear holes) is compared by column variation.
  s.rows = rowProfile(ref, s.hole0, s.hole1, s.y0 - radius, s.y1 + radius);
  // Only the rows compared, not the search margin above and below, which can reach the dark
  // border of the scan and swamp the pattern of the holes.
  const std::vector<double> innerRows(s.rows.begin() + radius, s.rows.end() - radius);
  s.pitch = profilePitch(innerRows);
  // Single-perforation-per-frame gauges (Super 8, tight 8 mm / 16 mm crops) have no repeat inside
  // one frame (pitch == 0), but show one wide, razor-sharp, flat-plateau rectangular hole inside
  // a quiet film margin outside a detected picture edge.
  const bool outerSingleHole = !geo.found[side] && (side == kLeft ? s.hole1 <= int(0.15 * w) : s.hole0 >= int(0.85 * w));
  if (s.pitch <= 0 && (geo.found[side] || outerSingleHole) && (s.hole1 - s.hole0) >= std::max(16, int(0.03 * w)) && innerRows.size() >= 64) {
    auto sortedR = innerRows;
    std::sort(sortedR.begin(), sortedR.end());
    const double lo = sortedR[size_t(0.05 * (sortedR.size() - 1))];
    const double hi = sortedR[size_t(0.95 * (sortedR.size() - 1))];
    const double pol = s.brightHoles ? 1.0 : -1.0;
    const double mid = 0.5 * (lo + hi);
    if (hi - lo >= (geo.found[side] ? 0.35 : 0.45)) {
      int nRuns = 0, runStart = -1, runEnd = -1, maxRun = 0;
      const int nR = int(innerRows.size());
      for (int k = 0; k < nR;) {
        if ((innerRows[size_t(k)] - mid) * pol <= 0) { ++k; continue; }
        int e = k;
        while (e < nR && (innerRows[size_t(e)] - mid) * pol > 0) ++e;
        if (e - k >= std::max(12, int(0.05 * nR))) {
          ++nRuns;
          if (e - k > maxRun) { maxRun = e - k; runStart = k; runEnd = e; }
        }
        k = e;
      }
      if (nRuns == 1 && maxRun >= int(0.08 * nR) && maxRun <= int(0.45 * nR) &&
          runStart >= int(0.15 * nR) && (nR - runEnd) >= int(0.15 * nR)) {
        const int cut = std::max(4, maxRun / 6);
        const int pad = std::max(8, nR / 30);
        auto segSd = [&](int a0, int a1) {
          if (a1 <= a0 + 4) return 1.0;
          double sm = 0, sq = 0;
          for (int k = a0; k < a1; ++k) { sm += innerRows[size_t(k)]; sq += innerRows[size_t(k)] * innerRows[size_t(k)]; }
          sm /= double(a1 - a0);
          return std::sqrt(std::max(0.0, sq / double(a1 - a0) - sm * sm));
        };
        const double inSd = segSd(runStart + cut, runEnd - cut);
        // Test the film base beside the hole. An overscan can show an
        // adjacent exposure near either end of the strip.
        const int quiet = std::max(2 * pad, maxRun / 3);
        const double topSd = segSd(std::max(0, runStart - pad - quiet), runStart - pad);
        const double botSd = segSd(runEnd + pad, std::min(nR, runEnd + pad + quiet));
        const int reach = std::max(6, nR / 35);
        const bool sharpT = std::abs(innerRows[size_t(std::min(nR - 1, runStart + reach))] - innerRows[size_t(std::max(0, runStart - reach))]) >= 0.55 * (hi - lo);
        const bool sharpB = std::abs(innerRows[size_t(std::min(nR - 1, runEnd + reach))] - innerRows[size_t(std::max(0, runEnd - reach))]) >= 0.55 * (hi - lo);
        if (inSd <= 0.045 && topSd <= 0.065 && botSd <= 0.065 && sharpT && sharpB)
          s.singleHole = true;
      }
    }
  }
  int side0 = s.hole0, side1 = s.hole1;
  bool holes = false;
  {
    const int wx0 = std::max(0, s.hole0 - 2 * radius - 16), wx1 = std::min(w, s.hole1 + 2 * radius + 16);
    int run = 0;
    const auto p = holeColProfile(ref, s, wx0, wx1, s.y0, s.y1, &run);
    // Holes are separate: each shorter than 60% of their spacing (17-42% on 35 mm, 16 mm and
    // Super 8). A band of sky or picture is one long run.
    const bool validRun = s.pitch > 0 && run < 0.6 * s.pitch;
    if (!p.empty() && validRun) {
      std::vector<double> inside(p.begin() + (s.hole0 - wx0), p.begin() + (s.hole1 - wx0));
      const double in = median(inside);
      // A side is sharp: half of the step from the hole to the film happens within about 0.8% of
      // the width. The edge of a band of sky or picture fades over far more.
      const int reach = std::max(3, w / 250);
      auto sideAt = [&](int from, int to, int step) {
        double out = in;
        for (int k = from; k != to; k += step) out = s.brightHoles ? std::min(out, p[size_t(k)]) : std::max(out, p[size_t(k)]);
        const double half = 0.5 * (in + out);
        if (std::abs(in - out) < 0.02) return -1;
        for (int k = from; k != to; k += step)
          if ((p[size_t(k)] - half) * (in - half) <= 0) {
            const int k0 = std::max(0, k - reach), k1 = std::min(int(p.size()) - 1, k + reach);
            return std::abs(p[size_t(k1)] - p[size_t(k0)]) >= 0.5 * std::abs(in - out) ? k : -1;
          }
        return -1;
      };
      const int c = (s.hole0 + s.hole1) / 2 - wx0;
      const int l = sideAt(c, -1, -1), r = sideAt(c, int(p.size()), 1);
      // A side on the border of the image is the end of the scan, not a hole; a narrow band is a
      // line or a scratch. Holes are 5-18% of the picture width on 35 mm, 16 mm and Super 8.
      if (l >= 0 && r >= 0) {
        const int a0 = std::min(side0, wx0 + l), a1 = std::max(side1, wx0 + r);
        if (a0 > 2 && a1 < w - 3 && a1 - a0 >= 0.025 * w) { side0 = a0; side1 = a1; holes = true; }
      }
    }
  }
  s.x0 = std::max(0, s.hole0 - radius - 8);
  s.x1 = std::min(w, s.hole1 + radius + 8);
  FGS_LOG("hole sides %s: %d-%d\n", holes ? "found" : "not found", side0, side1);
  s.cols = colProfile(ref, s.x0, s.x1, s.y0, s.y1);
  const int ym = (s.y0 + s.y1) / 2;
  s.colsHalf[0] = colProfile(ref, s.x0, s.x1, s.y0, ym);
  s.colsHalf[1] = colProfile(ref, s.x0, s.x1, ym, s.y1);
  if (holes) readHoleSides(s, ref, side0, side1, radius);
  s.radius = radius;
  s.radiusX = radius;
  if (!holes) buildHolePatches(s, ref, geo, side, radius);
  s.found = true;
  return s;
}

// The strip, with the vertical search kept under half the distance between holes: a wider
// search can match the neighbouring hole and move the picture by a whole perforation.
template <class G>
Strip detectStripSafe(const std::vector<const G*>& frames, const Geometry& geo, int side, int radius,
                      StripScores<G>* scores = nullptr) {
  Strip s = detectStrip(frames, geo, side, radius, scores);
  if (!s.found || s.pitch <= 0) return s;
  const int cap = std::max(4, int(0.45 * s.pitch));
  if (cap >= radius) return s;
  FGS_LOG("perforations every %d px: search %d -> %d px\n", s.pitch, radius, cap);
  Strip capped = detectStrip(frames, geo, side, cap, scores);
  if (capped.found) { capped.pitch = s.pitch; return capped; }
  return s;
}

// A column profile `ref` built with margin `built` on each side, trimmed to margin `wanted`.
inline std::vector<double> trimmed(const std::vector<double>& ref, int built, int wanted) {
  const int cut = built - wanted;
  if (cut <= 0) return ref;
  if (int(ref.size()) <= 2 * cut) return {};
  return std::vector<double>(ref.begin() + cut, ref.end() - cut);
}

// Sideways movement of the strip over the rows y0..y1, against the reference profiles `holes`
// (inside the holes) and `cols` (column variation), both built with margin s.radius. When the
// reference shows holes, only the holes are used: rows without a hole (on 16 mm, half the strip
// often has none) give no reading. The column variation is used only for a strip whose holes
// cannot be told apart from the film around them.
template <class G>
double stripShiftX(const G& g, const Strip& s, const std::vector<double>& holes, const std::vector<double>& cols, int y0, int y1, int rx, double* quality = nullptr) {
  if (!s.holeCols.empty()) {
    const int cx0 = s.hx0 + rx, cx1 = s.hx1 - rx;
    if (holes.empty() || cx1 - cx0 < 8) return kNaN;
    const auto cur = holeColProfile(g, s, cx0, cx1, y0, y1);
    return cur.empty() ? kNaN : bestShift(trimmed(holes, s.radius, rx), cur, rx, quality);
  }
  const int cx0 = s.x0 + rx, cx1 = s.x1 - rx;
  if (cx1 - cx0 < 8) return kNaN;
  return bestShift(trimmed(cols, s.radius, rx), colProfile(g, cx0, cx1, y0, y1), rx, quality);
}

// Movement of the perforation strip (right and down) relative to the reference.
template <class G>
std::array<double, 2> measureStrip(const G& g, const Strip& s, int radius, double quality[2] = nullptr) {
  std::array<double, 2> out{kNaN, kNaN};
  if (!s.found) return out;
  if (s.radius > 0) radius = s.radius;
  const int rx = s.radiusX > 0 ? s.radiusX : radius;
  const auto rows = rowProfile(g, s.hole0, s.hole1, s.y0, s.y1);
  out[1] = bestShift(s.rows, rows, radius, quality ? &quality[1] : nullptr);
  if (!s.holePatches.empty()) {
    if (std::isfinite(out[1])) {
      const auto hs = measureHolePatchesX(g, s, out[1]);
      if (!hs.empty()) {
        std::vector<double> dx;
        dx.reserve(hs.size());
        for (auto [v, ym] : hs) dx.push_back(v);
        out[0] = median(dx);
        if (quality) quality[0] = 0.9;
      }
    }
    return out;
  }
  out[0] = stripShiftX(g, s, s.holeCols, s.cols, s.y0, s.y1, rx, quality ? &quality[0] : nullptr);
  return out;
}

// One axis of one frame: the correction (right or down, px) and two independent estimates of it
// (opposite edges, or the upper and lower half of the perforation strip). Their disagreement
// shows how noisy the measurement is.
struct Reading {
  double value = kNaN, a = kNaN, b = kNaN;
  bool disagree = false;  // two estimates that do not agree: value is NaN, a and b are kept
  double quality = 0;     // one-edge readings: how clearly the edge matches the reference one (0-1)
  bool wide = false;      // read with the wider search (see takeWide)
  // Wider reading that replaced a normal one which had a candidate of its own: the normal
  // reading, used instead when no neighbouring frame confirms the wider one (resolveReading).
  bool hasNormal = false;
  double nValue = kNaN, nA = kNaN, nB = kNaN, nQuality = 0;
  bool nDisagree = false;
  // Perforations with frame lines (vertical): `holes` is the perforations' own reading of this
  // frame. fromLines: the value comes from the two frame lines. needsLines: the frame lines could
  // not be read on this frame, so the value is the holes' reading, to be moved by the offset
  // between frame lines and holes on the frames around (alignToFrame).
  double holes = kNaN;
  bool fromLines = false, needsLines = false;
  double angle = kNaN;  // optional rotation correction (radians, positive CCW around frame centre)
  // Perforations, horizontal, when both side edges of the picture are found (Setup::slipSides):
  // the picture's position from its two sides when they agree, else NaN (followSlip).
  double sides = kNaN;
  // A lone edge a little fainter than the plain limit allows (motion blur on fast weave): value
  // stays NaN for everything else, and resolveReading keeps it only when a clearly read
  // neighbouring frame confirms it.
  double weak = kNaN;
  bool pairedPerforations = false;  // opposite rows agree on this axis after vertical alignment
  bool inRange = true;  // false for window positions beyond the start or end of the clip
  // Whether both independent estimates exist and agree with the value.
  bool supported() const { return std::isfinite(value) && std::isfinite(a) && std::isfinite(b); }

  // A line pair within half the minimum outlier tolerance of the
  // reference spacing is already an independent check on both lines.
  // Keep temporal checks for changed spacing, lone lines and conflicts.
  bool stableLinePair() const {
    return fromLines && !needsLines && !disagree && supported() && std::abs(a - b) <= 4.;
  }
};

// A window position before the first or after the last frame of the clip.
inline Reading outsideClip() { Reading r; r.inRange = false; return r; }

// The two frame lines above and below the picture, on perforated film: what the viewer sees as
// the frame. Followed vertically instead of the holes when found, since the picture can drift
// against the perforations (a print made out of step, shrinkage) and the holes would then hold
// the film but not the picture.
struct FrameLines {
  bool found = false;
  bool dark = true;
  double center[2] = {kNaN, kNaN};  // upper and lower line on the reference frame
  double strength[2] = {0, 0};
  double width[2] = {0, 0};         // physical thickness of each line on the reference frame
  int halfMax = 0, lo = 0, hi = 0;  // widest half-thickness looked for; columns measured
  int choice = 0;                   // 0 both (automatic), 1 upper only, 2 lower only
  double separation() const { return center[1] - center[0]; }
};

// Finds the frame lines on the sample frames (perceptual scale, reference first). A pair counts
// only if both are straight lines across the middle of the picture on the reference, are found
// again on at least half the other sample frames, lie on either side of the middle, and are a
// whole number of perforations apart (1 on 16 mm, 4 on 35 mm, up to 8): the frame is laid out by
// the perforations, while a line in the picture is not. `pitch` is the hole spacing, 0 when
// unknown (then no frame lines are used).
template <class G> Reading readFrameLines(const G& g, const FrameLines& fl, int radius, double holes);
template <class G, class R>
FrameLines detectFrameLines(const std::vector<const G*>& frames, const std::vector<const R*>& raw, const Strip& strip, int radius, const Strip* wide = nullptr) {
  const int pitch = strip.pitch;
  FrameLines fl;
  if (frames.empty() || pitch <= 0) return fl;
  const G& ref = *frames.front();
  const int w = ref.width, h = ref.height;
  fl.lo = w / 4; fl.hi = w - w / 4;
  const auto p = crossProfile(ref, kTop, 0, h, fl.lo, fl.hi);
  struct Cand { double pos, str, fit, wid; bool dark; int hm; };
  std::vector<Cand> cands;
  // Where the holes put each sample frame: a candidate is looked for there, since the film can
  // jump in the gate by more than the search range between the sample frames (a jumpy title).
  // A frame the normal search loses is read with the wider one, as every frame is.
  std::vector<double> holesAt(frames.size(), kNaN);
  for (size_t f = 1; f < frames.size() && f < raw.size(); ++f) {
    holesAt[f] = readStrip(*raw[f], strip, strip.radius > 0 ? strip.radius : radius)[1].value;
    if (!std::isfinite(holesAt[f]) && wide && wide->found) holesAt[f] = readStrip(*raw[f], *wide, wide->radius)[1].value;
  }
  // Frame lines range from a hairline to a band about 4% of the frame height (16 mm prints show
  // thin lines, a 35 mm print about 55 px at 2K). Looked for at two scales; a pair uses one.
  for (int hm : {std::max(4, h / 80), std::max(4, h / 24)})
  for (int pol = 0; pol < 2; ++pol) {
    const bool dark = pol == 0;
    const double sign = dark ? 1.0 : -1.0;
    std::vector<double> r(size_t(h), 0.0);
    for (int k = hm; k < h - hm; ++k)
      for (int d = 2; d <= hm; ++d) r[size_t(k)] = std::max(r[size_t(k)], std::min(sign * p[size_t(k - d)], sign * p[size_t(k + d)]) - sign * p[size_t(k)]);
    std::vector<int> peaks;
    for (int k = hm + 1; k < h - hm - 1; ++k)
      if (r[size_t(k)] > 0 && r[size_t(k)] >= r[size_t(k - 1)] && r[size_t(k)] > r[size_t(k + 1)]) peaks.push_back(k);
    std::sort(peaks.begin(), peaks.end(), [&](int a, int b) { return r[size_t(a)] > r[size_t(b)]; });
    if (peaks.size() > 24) peaks.resize(24);
    for (int k : peaks) {
      if (strip.cropped && k > h / 4 && k < 3*h / 4) continue;
      const Edge here = findLine(ref, k, std::max(3, hm), dark, hm, fl.lo, fl.hi);
      FGS_LOG("line candidate %d (%s) r %.4f: %s\n", k, dark ? "dark" : "light", r[size_t(k)], here.ok() ? "straight" : "not straight");
      if (!here.ok()) continue;
      int seen = 0;
      for (size_t f = 1; f < frames.size(); ++f) {
        const double at = std::isfinite(holesAt[f]) ? here.position - holesAt[f] : here.position;
        const Edge e = findLine(*frames[f], at, radius, dark, hm, fl.lo, fl.hi, here.width);
        FGS_LOG("    sample %zu: %.1f strength %.4f fit %.2f\n", f, e.position, e.strength, e.fit);
        seen += e.ok() && e.strength >= 0.4 * here.strength && std::abs(e.position - at) < radius - 1.5;
      }
      FGS_LOG("  at %.1f seen %d/%zu\n", here.position, seen, frames.size() - 1);
      if (frames.size() > 1 && seen < int(std::ceil(0.5 * (frames.size() - 1)))) continue;
      bool dup = false;
      for (const Cand& c : cands) dup |= c.dark == dark && c.hm == hm && std::abs(c.pos - here.position) < 2 * hm;
      if (!dup) cands.push_back({here.position, here.strength, here.fit, here.width, dark, hm});
    }
  }
  // Frame heights in perforations: 1 (16 mm), 2, 3 or 4 (35 mm). The spacing of the holes and of
  // the frames come from the same film, so they match within about 1% (measured 0.1-1.0%).
  // On each other sample frame both lines must be read again where the holes put them.
  double best = 0;
  for (const Cand& a : cands)
    for (const Cand& b : cands) {
      if (a.dark != b.dark || a.hm != b.hm || !(a.pos < 0.5 * h && b.pos > 0.5 * h)) continue;
      const double sep = b.pos - a.pos;
      const int n = int(std::lround(sep / pitch));
      // On a pair truncated by the crop, the inferred hole height is
      // a lower bound. The line pair itself still has to register.
      const double tolerance = strip.cropped ? 0.10 : 0.012;
      if (n < 1 || n > 4 || std::abs(sep - n * pitch) > std::max(3.0, tolerance * n * pitch)) continue;
      const double score = std::min(a.str, b.str) * std::min(a.fit, b.fit);
      if (score <= best) continue;
      FrameLines t = fl;
      t.found = true; t.dark = a.dark; t.halfMax = a.hm;
      t.center[0] = a.pos; t.center[1] = b.pos;
      t.strength[0] = a.str; t.strength[1] = b.str;
      t.width[0] = a.wid; t.width[1] = b.wid;
      int held = 0, tried = 0;
      for (size_t f = 1; f < frames.size() && f < raw.size(); ++f) {
        if (!std::isfinite(holesAt[f])) continue;
        ++tried;
        held += readFrameLines(*frames[f], t, radius, holesAt[f]).supported();
      }
      FGS_LOG("frame line pair %.1f %.1f (half thickness up to %d, %d perforations, score %.5f): held on %d of %d sample frames\n", a.pos, b.pos, a.hm, n, score, held, tried);
      if (frames.size() > 1 && (tried < 1 || held * 2 < tried + 1)) continue;
      best = score;
      fl = t;
    }
  FGS_LOG("frame lines: %s %.1f %.1f (%s), %zu candidates, pitch %d\n", fl.found ? "found" : "not found", fl.center[0], fl.center[1], fl.dark ? "dark" : "light", cands.size(), pitch);
  return fl;
}

// Vertical correction from the two frame lines: the middle of the frame, so the frame growing or
// shrinking a little (film breathing in the gate, shrinkage) does not move the picture. Both lines
// are measured independently; if one is obscured or shifted by a splice, the two readings are
// kept apart (disagree) or a single clear, straight line is passed with its quality so
// resolveReading can decide against neighbouring frames.
template <class G>
Reading readFrameLines(const G& g, const FrameLines& fl, int radius, double holes) {
  Reading r;
  if (!fl.found) return r;
  Edge e[2];
  double d[2] = {kNaN, kNaN};
  bool ok[2] = {false, false};
  const bool guided = std::isfinite(holes);
  const int reach = guided ? std::max(6, int(0.03 * fl.separation())) : radius;
  for (int k = 0; k < 2; ++k) {
    const double c = guided ? fl.center[k] - holes : fl.center[k];
    e[k] = findLine(g, c, reach, fl.dark, fl.halfMax, fl.lo, fl.hi, fl.width[k]);
    FGS_LOG("  line %d: %.2f strength %.4f (ref %.4f) fit %.2f\n", k, e[k].position, e[k].strength, fl.strength[k], e[k].fit);
    if (e[k].ok() && e[k].strength >= 0.33 * fl.strength[k] && std::abs(e[k].position - c) <= reach - 1.5) {
      ok[k] = true;
      d[k] = -(e[k].position - fl.center[k]);
    }
  }
  if (fl.choice == 1 || fl.choice == 2) {
    const int k = fl.choice - 1;
    if (ok[k]) {
      const double q = fl.strength[k] > 0 ? std::min(1.0, e[k].strength / fl.strength[k]) * e[k].fit : 0;
      if (q >= 0.45 && e[k].fit >= 0.6) { r.value = d[k]; r.a = d[k]; r.b = d[k]; r.quality = q; }
    }
    return r;
  }
  if (ok[0] && ok[1]) {
    r.a = d[0]; r.b = d[1];
    if (std::abs(d[0] - d[1]) > std::max(2.0, 0.015 * fl.separation())) { r.disagree = true; return r; }
    r.value = 0.5 * (d[0] + d[1]);
  } else if (ok[0] || ok[1]) {
    const int k = ok[0] ? 0 : 1;
    const double q = fl.strength[k] > 0 ? std::min(1.0, e[k].strength / fl.strength[k]) * e[k].fit : 0;
    if (q >= 0.45 && e[k].fit >= 0.6) { r.value = d[k]; r.quality = q; }
  }
  return r;
}

// Frames whose frame lines could not be read keep the holes' reading moved by the offset between
// the frame lines and the holes on the nearest frames that read both (on each side, the median of
// up to three). Without such frames the holes' reading stands.
// Before that, the distance between the two lines is checked against the frames around: the
// camera and the printer fix the height of the frame, so it changes only slowly (breathing,
// shrinkage). A frame whose two lines are suddenly closer or further apart than on the frames
// around has one line misread (a splice, a scratch along the line): its two readings are kept
// apart, and the one that agrees with the frames around is used (resolveReading).
inline std::vector<Reading> alignToFrame(const std::vector<Reading>& in) {
  std::vector<Reading> win(in);
  std::vector<double> gap(win.size(), kNaN);
  for (size_t i = 0; i < win.size(); ++i)
    if (win[i].fromLines && std::isfinite(win[i].value) && std::isfinite(win[i].a) && std::isfinite(win[i].b)) gap[i] = win[i].a - win[i].b;
  for (size_t i = 0; i < win.size(); ++i) {
    if (!std::isfinite(gap[i]) || win[i].stableLinePair()) continue;
    std::vector<double> o;
    for (size_t j = 0; j < win.size(); ++j) if (j != i && std::isfinite(gap[j])) o.push_back(gap[j]);
    if (o.size() < 3) continue;
    const double m = median(o);
    std::vector<double> dev;
    for (double g : o) dev.push_back(std::abs(g - m));
    const double spread = 1.4826 * median(dev);
    if (std::abs(gap[i] - m) > std::max(8.0, 4.0 * spread)) { win[i].value = kNaN; win[i].disagree = true; }
  }
  std::vector<Reading> out(win);
  for (int i = 0; i < int(win.size()); ++i) {
    Reading& r = out[size_t(i)];
    if (!r.needsLines) continue;
    r.needsLines = false;
    std::vector<double> off;
    for (int step : {-1, 1}) {
      int got = 0;
      for (int j = i + step; j >= 0 && j < int(win.size()) && got < 3; j += step) {
        const Reading& o = win[size_t(j)];
        if (o.fromLines && std::isfinite(o.value) && std::isfinite(o.holes)) { off.push_back(o.value - o.holes); ++got; }
      }
    }
    if (off.empty()) continue;
    const double m = median(off);
    if (std::isfinite(r.value)) r.value += m;
    if (std::isfinite(r.a)) r.a += m;
    if (std::isfinite(r.b)) r.b += m;
    if (std::isfinite(r.nValue)) r.nValue += m;
    if (std::isfinite(r.nA)) r.nA += m;
    if (std::isfinite(r.nB)) r.nB += m;
  }
  return out;
}

inline double croppedShift(const Strip& s, const CroppedGate& gate, int width, double u, double v) {
  if (!gate.found() || std::abs(gate.margin - s.gate.margin) > 0.01*width) return kNaN;
  const double a = inward(s.side) * (s.gate.first - gate.first);
  const double b = inward(s.side) * (s.gate.last - gate.last);
  const double holes = (u + v) / 2, picture = (a + b) / 2;
  if (std::max(std::abs(a), std::abs(b)) > s.radius ||
      std::abs(a - holes) > 0.008*width || std::abs(b - holes) > 0.016*width) return kNaN;
  // If three walls agree to half a pixel, a tear in the fourth wall
  // should have no influence. Otherwise balance the two sides of the
  // picture with the pair of holes, allowing for skew and shrinkage.
  if (std::abs(a - b) < 0.5 && std::min(std::abs(picture-u), std::abs(picture-v)) < 0.5)
    return picture;
  return (a + b + holes) / 3;
}

template <class G>
std::array<Reading, 2> readStrip(const G& g, const Strip& s, int radius, WallMatches* walls = nullptr) {
  std::array<Reading, 2> r;
  if (!s.found) return r;
  if (s.pair[0].width) {
    const auto pair = s.cropped ? croppedHoles(g, s.side) : largeHoles(g, s.side);
    for (int i : {0,1}) {
      const auto& ref = s.pair[i];
      if (std::abs(pair[i].width - ref.width) > 0.15*ref.width ||
          (!s.cropped && std::abs(pair[i].height - ref.height) > 0.20*ref.height)) return {};
    }
    for (int a : {0,1}) {
      auto shift = [&](int i) { return a ? s.pair[i].y - pair[i].y : s.pair[i].x - pair[i].x; };
      const double u = shift(0), v = shift(1);
      // A skewed strip changes horizontal separation without changing
      // pitch. Permit up to four degrees of tilt, keeping the tighter
      // vertical limit so a change of hole spacing cannot mimic a slip.
      const double limit = (a == 0 ? 0.07 : 0.035) * s.pitch;
      if (std::max(std::abs(u), std::abs(v)) > s.radius || std::abs(u - v) > limit) continue;
      r[a].a = u; r[a].b = v; r[a].value = 0.5*(u+v);
      if (a == 0 && s.gate.found()) {
        const double dx = croppedShift(s, croppedGate(g, s.side, pair), g.width, u, v);
        if (std::isfinite(dx)) r[a].value = dx;
      }
    }
    return r;
  }
  if (s.radius > 0) radius = s.radius;
  const int rx = s.radiusX > 0 ? s.radiusX : radius;
  // Check both halves before looking for the individual walls.
  // The vertical shift can be invalidated by a splice in either half.
  const auto rows = rowProfile(g, s.hole0, s.hole1, s.y0, s.y1);
  r[1].value = -bestShift(s.rows, rows, radius);
  if (s.holePatches.empty())
    r[0].value = -stripShiftX(g, s, s.holeCols, s.cols, s.y0, s.y1, rx);
  const int ym = (s.y0 + s.y1) / 2;
  const auto mid = rows.begin() + (ym - s.y0);
  const std::vector<double> upper(rows.begin(), mid), lower(mid, rows.end());
  const std::vector<double> refUpper(s.rows.begin(), s.rows.begin() + (ym - s.y0) + 2 * radius);
  const std::vector<double> refLower(s.rows.begin() + (ym - s.y0), s.rows.end());
  r[1].a = -bestShift(refUpper, upper, radius);
  r[1].b = -bestShift(refLower, lower, radius);
  auto checkHalfAgreement = [&](int axis) {
    Reading& x = r[size_t(axis)];
    const double tol = std::max(1.5, 0.004 * (axis ? g.height : g.width));
    const bool ha = std::isfinite(x.a), hb = std::isfinite(x.b);
    if (ha && hb && std::abs(x.a - x.b) > tol) {
      x.disagree = true;
      x.value = kNaN;
    } else if (ha != hb && std::isfinite(x.value)) {
      const double half = ha ? x.a : x.b;
      if (std::abs(x.value - half) > tol) { x.a = x.value; x.b = half; x.disagree = true; x.value = kNaN; }
    }
  };
  // Validate vertical halves first: 2-D hole patches must not vertically align onto a misread slip.
  checkHalfAgreement(1);
  // Sideways: 2-D vertically-aligned hole patches when available, else upper/lower 1-D profiles.
  // When 2-D hole patches exist (clipped holes), never fall back to 1-D colProfile (which sees
  // the picture aperture edge instead of the hole wall).
  if (!s.holePatches.empty()) {
    r[0].value = kNaN;
    if (std::isfinite(r[1].value) && !r[1].disagree) {
      auto hs = measureHolePatchesX(g, s, -r[1].value, walls && r[1].supported());
      if (!hs.empty()) {
        std::vector<double> all, up, lo;
        for (auto [dx, ymid] : hs) {
          all.push_back(-dx);
          if (ymid < ym) up.push_back(-dx);
          else lo.push_back(-dx);
        }
        r[0].value = median(all);
        if (!up.empty()) r[0].a = median(up);
        if (!lo.empty()) r[0].b = median(lo);
        if (walls) *walls = std::move(hs);
      }
    }
  } else {
    r[0].a = -stripShiftX(g, s, s.holeColsHalf[0], s.colsHalf[0], s.y0, ym, rx);
    r[0].b = -stripShiftX(g, s, s.holeColsHalf[1], s.colsHalf[1], ym, s.y1, rx);
  }
  // Optional gate-rock rotation from upper vs lower sideways shift (single-side perforations).
  if (std::isfinite(r[0].a) && std::isfinite(r[0].b)) {
    const double dySep = 0.5 * double(s.y1 - s.y0);
    if (dySep >= 0.2 * g.height) {
      const double ang = -(r[0].b - r[0].a) / dySep;
      if (std::abs(ang) <= 0.05) r[0].angle = ang;
    }
  }
  checkHalfAgreement(0);
  return r;
}

// Combines primary and secondary perforation strips when both sides of the film carry matching
// perforations (35 mm, double-perf 16 mm): pools all 2-D holes across both sides for sideways
// tracking (robust against tears on one side) and falls back to the other side vertically on splices.
template <class G>
std::array<Reading, 2> readStrips(const G& g, const Strip& primary, const Strip& other, int radius) {
  if (!other.found) return readStrip(g, primary, radius);
  WallMatches h1, h2;
  auto r = readStrip(g, primary, radius, &h1);
  const auto r2 = readStrip(g, other, radius, &h2);
  const bool y1 = r[1].supported(), y2 = r2[1].supported();
  // Vertical: combine both sides when both are supported; use the clean side when one hits a splice.
  const double tolY = std::max(1.5, 0.004 * g.height);
  if (y1 && y2) {
    const double v1 = r[1].value, v2 = r2[1].value;
    // Double-perforation film tilt from left vs right vertical displacement.
    const double x1 = 0.5 * (primary.hole0 + primary.hole1);
    const double x2 = 0.5 * (other.hole0 + other.hole1);
    if (std::abs(x2 - x1) >= 0.25 * g.width) {
      const double ang = (v2 - v1) / (x2 - x1);
      if (std::abs(ang) <= 0.05) r[0].angle = ang;
    }
    r[1].a = v1; r[1].b = v2;
    if (std::abs(v1 - v2) > tolY) { r[1].value = kNaN; r[1].disagree = true; }
    else {
      r[1].value = 0.5 * (v1 + v2);
      r[1].pairedPerforations = true;
    }
  } else if (!y1 && y2) {
    r[1] = r2[1];
  }
  // Horizontal: pool all 2-D vertically-aligned hole estimates from both left and right sides.
  if (!primary.holePatches.empty() || !other.holePatches.empty()) {
    // The primary strip can win on vertical coverage even if it has no identifiable hole walls.
    // Use the other strip's hole reading in that case. If its wall is lost, leave a gap rather
    // than letting the primary's whole-margin column profile introduce a sideways jump.
    if (primary.holePatches.empty() && primary.holeCols.empty()) {
      const double angle = r[0].angle;
      r[0] = r2[0];
      r[0].angle = angle;
    }
    // On skewed film, the two rows cross the scan at different heights.
    // Keep each side aligned to its own holes when both halves agree.
    // A splice can hide one side, in which case the other sets the height.
    if (y1 || y2) {
      if (!y1) h1 = measureHolePatchesX(g, primary, -r2[1].value, true);
      if (!y2) h2 = measureHolePatchesX(g, other, -r[1].value, true);
      const double tolX = std::max(1.5, 0.004 * g.width);
      // Only the opposite row can distinguish a large inward shift from
      // the picture edge. Outward movement has no such ambiguity.
      auto rejectAperture = [&](WallMatches& row, const Strip& s, const WallMatches& opposite) {
        row.erase(std::remove_if(row.begin(), row.end(), [&](const auto& p) {
          if (inward(s.side) * p.first <= s.patchRx) return false;
          return std::none_of(opposite.begin(), opposite.end(), [&](const auto& q) {
            return std::abs(p.first - q.first) <= tolX;
          });
        }), row.end());
      };
      const bool hadWalls = !h1.empty() || !h2.empty();
      rejectAperture(h1, primary, h2);
      rejectAperture(h2, other, h1);
      std::vector<double> all, v1, v2;
      for (auto [dx, ym] : h1) { v1.push_back(-dx); all.push_back(-dx); }
      for (auto [dx, ym] : h2) { v2.push_back(-dx); all.push_back(-dx); }
      if (hadWalls) {
        const double savedAngle = r[0].angle;
        r[0] = Reading{};
        r[0].angle = savedAngle;
        if (all.empty()) return r;
        r[0].value = median(all);
        if (!v1.empty() && !v2.empty()) {
          r[0].a = median(v1);
          r[0].b = median(v2);
          if (std::abs(r[0].a - r[0].b) > tolX) { r[0].value = kNaN; r[0].disagree = true; }
          else r[0].pairedPerforations = true;
        } else {
          const int ym = (primary.y0 + primary.y1) / 2;
          std::vector<double> up, lo;
          for (auto [dx, y] : h1) (y < ym ? up : lo).push_back(-dx);
          for (auto [dx, y] : h2) (y < ym ? up : lo).push_back(-dx);
          if (!up.empty()) r[0].a = median(up);
          if (!lo.empty()) r[0].b = median(lo);
          if (!up.empty() && !lo.empty() && std::abs(r[0].a - r[0].b) > tolX) { r[0].value = kNaN; r[0].disagree = true; }
        }
      }
    }
  } else if (r[0].supported() && r2[0].supported()) {
    const double v1 = r[0].value, v2 = r2[0].value;
    const double tolX = std::max(2.0, 0.005 * g.width);
    r[0].a = v1; r[0].b = v2;
    if (std::abs(v1 - v2) > tolX) { r[0].value = kNaN; r[0].disagree = true; }
    else r[0].value = 0.5 * (v1 + v2);
  } else if (!r[0].supported() && r2[0].supported()) {
    r[0] = r2[0];
  }
  return r;
}

// Look for the outer wall first. Its polarity and distance to the
// picture distinguish an aperture edge from a line in the picture.
// On a changing aperture the two sides can move in opposite directions.
template <class G>
SideBand sideBand(const G& g, const Geometry& geo, int side, int radius) {
  if (side != kLeft && side != kRight) return {};
  const int w = g.width, lo = geo.lo(side), hi = geo.hi(side);
  const auto& ref = geo.band[side];
  const bool initial = !ref.outer.ok();
  const double centre = side == kLeft ? geo.center[side] : w - geo.center[side];
  auto locate = [&](double start, double end, bool falling) {
    const int first = std::max(0, int(std::lround(start)));
    const int last = std::min(w, int(std::lround(end)));
    if (last - first < 7) return Edge{};
    auto v = crossProfile(g, side, side == kLeft ? first : w - last, last - first, lo, hi);
    if (side == kRight) std::reverse(v.begin(), v.end());
    return edgeInProfile(v, first, kLeft, falling);
  };
  const Edge outer = initial ? locate(centre - .04*w, centre - .003*w, true)
                             : locate(ref.outer.position - radius, ref.outer.position + radius, true);
  if (!outer.ok() || outer.strength < (initial ? .06 : std::max(.035, .3 * ref.outer.strength))) return {};
  const double x = outer.position;
  const Edge inner = initial ? locate(std::max(centre - .012*w, x + .002*w), centre + .012*w, false)
                             : locate(x + std::max(3., .45 * ref.width()), x + 1.65 * ref.width() + 2, false);
  if (!inner.ok() || inner.strength < (initial ? .03 : std::max(.015, .2 * ref.inner.strength))) return {};
  const SideBand b{outer, inner};
  if (initial && (b.width() < std::max(8., .005*w) || b.width() > .036*w ||
                  std::abs(inner.position - centre) > 2 + .004*w)) return {};
  // A short scratch or a bright object near the border is not a film edge.
  const int c = int(std::lround(side == kLeft ? x : w - x));
  const int r = std::max(4, int(std::lround(.003*w)));
  if (c < r || c + r > w) return {};
  int support = 0;
  for (int i = 0; i < 8; ++i) {
    const auto v = crossProfile(g, side, c - r, 2*r, lo + i*(hi-lo)/8, lo + (i+1)*(hi-lo)/8);
    const Edge part = edgeInProfile(v, c - r, side, true);
    support += part.strength >= .25 * outer.strength;
  }
  return support >= 5 ? b : SideBand{};
}

// Texture can hide a border in individual sections even when the
// transition is clear over the whole side. Only recover a missing
// observation beside an independently tracked opposite edge. Keep this
// local search inside the region already requested from the host.
template <class G>
void recoverOppositeEdge(const G& g, const Geometry& geo, const EdgeSet& ref,
                         const bool use[4], int radius, int axis, EdgeSet& m) {
  const int left = axis * 2, right = left + 1;
  if (!use[left] || !use[right] || !geo.found[left] || !geo.found[right] ||
      geo.bright[left] != geo.bright[right] || geo.frameLineWidth[left] || geo.frameLineWidth[right]) return;
  const int anchor = m.edge[left].ok() ? left : right, side = (anchor == left) ? right : left;
  const Edge& e = m.edge[anchor];
  const Edge& prev = ref.edge[anchor];
  const Edge& other = ref.edge[side];
  if (m.edge[side].ok() || !e.ok() || !prev.ok() || !other.ok() ||
      e.cover < 0.75 || prev.cover < 0.75 || other.cover < 0.45 ||
      e.strength < 0.60 * prev.strength || std::min(e.strength, other.strength) < 0.04) return;
  const int dim = axis ? g.height : g.width;
  const double predicted = other.position + e.position - prev.position;
  const int centre = int(std::lround(geo.center[side])), at = int(std::lround(predicted));
  const int reach = std::max(7, int(std::ceil(0.004 * dim)) + 4);
  const int low = std::max({0, centre - radius - 2, at - reach});
  const int high = std::min({dim, centre + radius + 3, at + reach + 1});
  if (high - low < 9) return;
  const int lo = geo.lo(side), hi = geo.hi(side);
  auto find = [&](int a, int b) {
    return edgeInProfile(crossProfile(g, side, low, high - low, a, b), low, side, geo.bright[side]);
  };
  const Edge peak = find(lo, hi);
  if (!peak.ok() || peak.strength < 0.35 * other.strength ||
      std::abs(peak.position - predicted) > std::max(1.5, 0.004 * dim)) return;
  int matches = 0;
  for (int k = 0; k < 6; ++k) {
    const Edge section = find(lo + k * (hi - lo) / 6, lo + (k+1) * (hi - lo) / 6);
    if (section.strength >= 0.3 * peak.strength && std::abs(section.position - peak.position) <= 3) ++matches;
  }
  if (matches >= 3) m.edge[side] = peak;
}

template <class G>
std::array<Reading, 2> readEdges(const G& g, const Geometry& geo, const EdgeSet& ref, const bool use[4], int radius,
                                 EdgeSet* measured = nullptr) {
  std::array<Reading, 2> r;
  auto m = measureEdges(g, geo, use, radius);
  for (int axis : {0, 1}) recoverOppositeEdge(g, geo, ref, use, radius, axis, m);
  if (measured) *measured = m;
  std::vector<double> angles;
  for (int side = 0; side < 4; ++side) {
    if (use[side] && m.edge[side].ok() && ref.edge[side].ok() && m.edge[side].cover >= 0.45) {
      const double da = vertical(side) ? (m.edge[side].slope - ref.edge[side].slope) : -(m.edge[side].slope - ref.edge[side].slope);
      if (std::abs(da) <= 0.05) angles.push_back(da);
    }
  }
  if (!angles.empty()) r[0].angle = median(angles);
  for (int axis = 0; axis < 2; ++axis) {
    const int s0 = axis * 2, s1 = s0 + 1;
    // When both already verified aperture edges are independently registered, a modest
    // change of frame height should hold the midpoint instead of switching between edges.
    // Two thin lines between exposures move apart and together as the frame spacing varies along
    // a print; the frame is held by its middle there too.
    const bool paired = axis == 1 && ((geo.pairedAperture && m.edge[s0].sectionsMatched && m.edge[s1].sectionsMatched) ||
                                      (geo.frameLineWidth[s0] > 0 && geo.frameLineWidth[s1] > 0));
    const AxisResult res = solveAxis(m.edge[s0], m.edge[s1], ref.edge[s0], ref.edge[s1], radius, axis ? g.height : g.width, paired);
    r[size_t(axis)].value = res.shift;
    if (res.used == 1) {
      const int s = m.edge[s0].ok() && std::isfinite(r[size_t(axis)].value) && std::abs(-(m.edge[s0].position - ref.edge[s0].position) - res.shift) < 1e-9 ? s0 : s1;
      const double fit = geo.frameLineWidth[s] > 0 ? 1.0 : m.edge[s].fit;
      r[size_t(axis)].quality = ref.edge[s].strength > 0 ? std::min(1.0, m.edge[s].strength / ref.edge[s].strength) * fit : 0;
      // A lone edge less than half as clear as on the reference, or visible along less than a
      // quarter of the side, is not followed: it is usually a line in the picture standing in for
      // an edge that is not there (after a cut, in a dark scene).
      if (r[size_t(axis)].quality < 0.5 || m.edge[s].cover < 0.25) {
        if (r[size_t(axis)].quality >= 0.2 && m.edge[s].cover >= 0.25) r[size_t(axis)].weak = r[size_t(axis)].value;
        r[size_t(axis)].value = kNaN;
      }
    }
    if (res.used == 2 || res.disagree) {
      r[size_t(axis)].a = -(m.edge[s0].position - ref.edge[s0].position);
      r[size_t(axis)].b = -(m.edge[s1].position - ref.edge[s1].position);
      r[size_t(axis)].disagree = res.disagree;
    }
  }
  if (use[kLeft] && use[kRight] && geo.band[kLeft].outer.ok() && geo.band[kRight].outer.ok()) {
    const SideBand left = sideBand(g, geo, kLeft, radius), right = sideBand(g, geo, kRight, radius);
    // Require both bands on this frame. Otherwise retain the ordinary
    // edge reading and its usual checks against neighbouring frames.
    if (left.inner.ok() && right.inner.ok()) {
      const double a = geo.band[kLeft].inner.position - left.inner.position;
      const double b = right.inner.position - geo.band[kRight].inner.position;
      if (std::abs(a - b) < .035 * g.width && std::abs(a + b) <= 2 * radius) {
        r[0].a = a; r[0].b = b; r[0].value = (a + b) / 2;
        r[0].disagree = false;
      }
    }
  }
  return r;
}

// At a clip boundary a genuine one-frame slip and a false border can look
// identical. Let the picture vote for an existing gate reading, never supply a
// new track. Compare separate interior bands so a moving subject cannot vote
// for the whole image. Both crops have the same origin.
inline std::vector<double> interiorVerticalVotes(const Gray& here, const Gray& next,
                                                 double neighbour, int reach, double minQ) {
  std::vector<double> votes;
  const int w = here.width, h = here.height;
  if (w != next.width || h != next.height || w < 70 || h < 64 ||
      !std::isfinite(neighbour) || reach < 4 || reach * 3 >= h) return votes;
  for (int i = 0; i < 7; ++i) {
    const int x0 = here.x0 + w * i / 7, x1 = here.x0 + w * (i + 1) / 7;
    auto profile = [&](const Gray& im, int inset) {
      auto v = rowProfile(im, x0, x1, im.y0 + inset, im.y0 + h - inset);
      // Remove broad gradients and exposure differences before correlation.
      const size_t step = std::max(2, h / 100);
      for (size_t j = 0; j + step < v.size(); ++j) v[j] = v[j + step] - v[j];
      v.resize(v.size() - step);
      return v;
    };
    double q = 0;
    const double shift = bestShift(profile(here, 0), profile(next, reach), reach, &q);
    if (std::isfinite(shift) && q >= minQ) votes.push_back(neighbour + shift);
  }
  return votes;
}

inline double confirmEndShift(const Gray& here, const Gray& next, const Reading& gate,
                              double neighbour, int radius, int height) {
  const int reach = std::min(here.height / 4, radius * 2);
  const auto votes = interiorVerticalVotes(here, next, neighbour, reach, 0.75);
  const double tolerance = std::max(2.0, height * 0.003);
  for (double candidate : {gate.value, gate.a, gate.b}) {
    if (!std::isfinite(candidate)) continue;
    int agree = 0;
    for (double v : votes) agree += std::abs(v - candidate) <= tolerance;
    if (agree >= 5) return candidate;
  }
  return kNaN;
}

// Confirm an isolated vertical gate slip (rejected lone edge or disagreeing opposite edges)
// against independent interior bands of the resolved neighbouring frame(s).
inline double confirmVerticalSlip(const Gray& here, const Gray* prev, double valPrev,
                                  const Gray* next, double valNext, const Reading& gate,
                                  int radius, int wideRadius, int height, bool isEnd) {
  if (!(gate.disagree || (std::isfinite(gate.value) && gate.quality >= 0.7))) return kNaN;
  const int reach = std::min(here.height / 4, std::max(radius * 2, wideRadius));
  const double minQ = isEnd ? 0.75 : 0.80;
  const auto vPrev = (prev && std::isfinite(valPrev)) ? interiorVerticalVotes(here, *prev, valPrev, reach, minQ) : std::vector<double>{};
  const auto vNext = (next && std::isfinite(valNext)) ? interiorVerticalVotes(here, *next, valNext, reach, minQ) : std::vector<double>{};
  if (vPrev.size() < 5 && vNext.size() < 5) return kNaN;
  const double baseTol = std::max(2.0, height * 0.003);
  for (double candidate : {gate.value, gate.a, gate.b}) {
    if (!std::isfinite(candidate)) continue;
    auto countAgree = [&](const std::vector<double>& votes, double nb) {
      const double tol = std::max(baseTol, 0.20 * std::abs(candidate - nb));
      int n = 0;
      for (double v : votes) n += std::abs(v - candidate) <= tol;
      return n;
    };
    const int aPrev = vPrev.size() >= 5 ? countAgree(vPrev, valPrev) : -1;
    const int aNext = vNext.size() >= 5 ? countAgree(vNext, valNext) : -1;
    if (aPrev < 5 && aNext < 5) continue;
    // When both neighbours have strong picture consensus, neither may contradict the candidate.
    if (aPrev >= 0 && aNext >= 0) {
      const double mPrev = median(vPrev), mNext = median(vNext);
      const double tPrev = std::max({baseTol, 10.0, 0.20 * std::abs(candidate - valPrev)});
      const double tNext = std::max({baseTol, 10.0, 0.20 * std::abs(candidate - valNext)});
      if (std::abs(mPrev - candidate) > tPrev || std::abs(mNext - candidate) > tNext) continue;
    }
    return candidate;
  }
  return kNaN;
}

// Predict a rigid whole-frame vertical shift from resolved neighbour(s) when the normal edge search
// lost a splice-blurred or wide-jump frame. Requires tight consensus across interior bands.
inline double predictRigidVerticalShift(const Gray& here, const Gray* prev, double valPrev,
                                        const Gray* next, double valNext,
                                        int radius, int wideRadius, int height) {
  const int reach = std::min(here.height / 4, std::max(radius * 2, wideRadius));
  const bool haveBoth = prev && std::isfinite(valPrev) && next && std::isfinite(valNext);
  auto consensus = [&](const Gray* nb, double val, double minQ, int minBands, double maxSpread) -> double {
    if (!nb || !std::isfinite(val)) return kNaN;
    auto votes = interiorVerticalVotes(here, *nb, val, reach, minQ);
    if (int(votes.size()) < minBands) return kNaN;
    std::sort(votes.begin(), votes.end());
    if (votes.back() - votes.front() > maxSpread) return kNaN;
    return median(votes);
  };
  if (haveBoth) {
    const double sp = std::max(4.0, 0.004 * height);
    const double p0 = consensus(prev, valPrev, 0.85, 5, sp);
    const double p1 = consensus(next, valNext, 0.85, 5, sp);
    if (std::isfinite(p0) && std::isfinite(p1) && std::abs(p0 - p1) <= std::max(10.0, 0.008 * height))
      return 0.5 * (p0 + p1);
    return kNaN;
  }
  const double sp = std::max(3.0, 0.003 * height);
  if (prev && std::isfinite(valPrev)) return consensus(prev, valPrev, 0.90, 6, sp);
  if (next && std::isfinite(valNext)) return consensus(next, valNext, 0.90, 6, sp);
  return kNaN;
}

// Locate a splice-blurred vertical frame edge in a narrow window around an interior-predicted shift.
// Returns the actual measured frame edge shift only when a straight edge is confirmed there.
template <class G>
double recoverSoftVerticalEdge(const G& hereEdge, const Geometry& geo, const EdgeSet& ref,
                               const bool use[4], double predY, int height) {
  if (!std::isfinite(predY)) return kNaN;
  const int localR = std::max(14, int(std::lround(0.012 * height)));
  const double maxDiff = std::max(6.0, 0.005 * height);
  double found[2] = {kNaN, kNaN};
  for (int k = 0; k < 2; ++k) {
    const int side = kTop + k;
    // A thin frame line is followed by its inner lip, an edge like any other here.
    if (!use[side] || !geo.found[side] || !ref.edge[side].ok() ||
        geo.margin[side] || geo.broad[side]) continue;
    const double predPos = ref.edge[side].position - predY;
    const int c = int(std::lround(predPos));
    const int lo = geo.lo(side), hi = geo.hi(side);
    const int first = std::max(hereEdge.y0, c - localR - 2);
    const int n = std::min(hereEdge.y0 + hereEdge.height, c + localR + 3) - first;
    if (n < 9 || c < hereEdge.y0 || c >= hereEdge.y0 + hereEdge.height || hi - lo < 8) continue;
    const int sections = std::max(1, std::min(24, (hi - lo) / 8));
    std::vector<double> pos, str, at;
    for (int s = 0; s < sections; ++s) {
      const int a = lo + (hi - lo) * s / sections, b = lo + (hi - lo) * (s + 1) / sections;
      auto profile = crossProfile(hereEdge, side, first, n, a, b);
      if (!geo.bright[side]) {
        const int left = std::clamp(7 - first, 0, n - 1);
        const int right = std::clamp(height - 8 - first, left, n - 1);
        if (left && profile.front() < 0.1 && profile[left] > 0.1)
          std::fill(profile.begin(), profile.begin() + left, profile[left]);
        if (right < n - 1 && profile.back() < 0.1 && profile[right] > 0.1)
          std::fill(profile.begin() + right + 1, profile.end(), profile[right]);
      }
      Edge part = edgeInProfile(profile, first, side, geo.bright[side]);
      if (part.ok()) { pos.push_back(part.position); str.push_back(part.strength); at.push_back(0.5 * (a + b)); }
    }
    if (pos.empty()) continue;
    std::vector<double> sorted = str;
    std::sort(sorted.begin(), sorted.end());
    const double clear = 0.35 * sorted[size_t(0.9 * (sorted.size() - 1))];
    std::vector<double> kept, keptStr, keptAt;
    for (size_t i = 0; i < pos.size(); ++i)
      if (str[i] >= clear) { kept.push_back(pos[i]); keptStr.push_back(str[i]); keptAt.push_back(at[i]); }
    if (int(kept.size()) < std::max(2, sections / 4)) continue;
    const double typical = median(keptStr);
    if (typical < 0.10 * ref.edge[side].strength) continue;
    const double centre = 0.5 * (lo + hi);
    auto fit = [&](const std::vector<char>& u, double& a0, double& a1) {
      double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
      for (size_t i = 0; i < kept.size(); ++i) if (u[i]) {
        const double x = keptAt[i] - centre;
        sw += 1; sx += x; sy += kept[i]; sxx += x * x; sxy += x * kept[i];
      }
      const double det = sw * sxx - sx * sx;
      a1 = det > 1e-9 ? (sw * sxy - sx * sy) / det : 0.0;
      a0 = sw > 0 ? (sy - a1 * sx) / sw : kNaN;
    };
    std::vector<char> u(kept.size(), 1);
    double a0 = kNaN, a1 = 0;
    const double mid = median(kept);
    for (size_t i = 0; i < kept.size(); ++i) u[i] = std::abs(kept[i] - mid) <= 5.0 + 0.02 * std::abs(keptAt[i] - centre);
    fit(u, a0, a1);
    int agree = 0;
    for (size_t i = 0; i < kept.size(); ++i) { u[i] = std::abs(kept[i] - (a0 + a1 * (keptAt[i] - centre))) <= 3.5; agree += u[i]; }
    if (agree * 10 < int(kept.size()) * 6 || agree < 2 || double(agree) / double(sections) < 0.50) continue;
    fit(u, a0, a1);
    if (!std::isfinite(a0) || std::abs(a1) > 0.05) continue;
    const double cand = ref.edge[side].position - a0;
    if (std::abs(cand - predY) <= maxDiff) found[k] = cand;
  }
  if (std::isfinite(found[0]) && std::isfinite(found[1])) {
    if (std::abs(found[0] - found[1]) <= std::max(3.0, 0.006 * height)) return 0.5 * (found[0] + found[1]);
    return std::abs(found[0] - predY) <= std::abs(found[1] - predY) ? found[0] : found[1];
  }
  return std::isfinite(found[0]) ? found[0] : found[1];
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
inline double resolveReading(const std::vector<Reading>& winIn, int centre, double threshold) {
  bool align = false;
  for (const Reading& x : winIn) align |= x.needsLines || x.fromLines;
  const std::vector<Reading> aligned = align ? alignToFrame(winIn) : std::vector<Reading>{};
  const std::vector<Reading>& win = align ? aligned : winIn;
  const Reading& r = win[size_t(centre)];
  const double base = threshold;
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
  auto confirmedWithin = [&](double v, double tol) {
    for (int j : {centre - 1, centre + 1})
      if (j >= 0 && j < int(win.size()) && std::isfinite(win[size_t(j)].value) && std::abs(win[size_t(j)].value - v) <= tol) return true;
    return false;
  };
  auto confirmedByNeighbour = [&](double v) { return confirmedWithin(v, std::max(3.0, threshold / 2)); };
  // A faint lone edge: kept only when it lies with the frames around and a neighbouring frame,
  // read clearly, is at the same place.
  if (!std::isfinite(r.value) && std::isfinite(r.weak) && !r.disagree) {
    if (!context || std::abs(r.weak - mid) > threshold) return kNaN;
    return confirmedByNeighbour(r.weak) ? r.weak : kNaN;
  }
  // A wider reading that replaced a normal reading with a candidate of its own is kept when the
  // frame before or after reads the same. Otherwise the normal reading is decided instead, and
  // kept if a neighbouring frame confirms it: a wider strip or edge search can lock onto
  // something that does not move with the film. When neither is confirmed, the wider reading
  // stands if one of the normal estimates agrees with it (a real one-frame slip at a splice).
  if (r.wide && r.hasNormal && !confirmedByNeighbour(r.value)) {
    std::vector<Reading> alt(win);
    Reading& n = alt[size_t(centre)];
    n = Reading{};
    n.value = r.nValue; n.a = r.nA; n.b = r.nB; n.quality = r.nQuality; n.disagree = r.nDisagree;
    // Judged on the plain tolerance: on strongly weaving film the wider one would let almost
    // any reading count as confirmed.
    const double normal = resolveReading(alt, centre, base);
    if (std::isfinite(normal) && confirmedWithin(normal, std::max(3.0, base / 2))) return normal;
    const double tol = std::max(1.5, std::abs(r.a - r.b) + 1.0);
    for (double c : {r.nValue, r.nA, r.nB})
      if (std::isfinite(c) && std::abs(c - r.value) <= tol) return r.value;
    return normal;
  }
  if (r.disagree) {
    if (!std::isfinite(r.a) || !std::isfinite(r.b)) return kNaN;
    if (context) {
      const double pick = std::abs(r.a - mid) <= std::abs(r.b - mid) ? r.a : r.b;
      if (std::abs(pick - mid) <= threshold) return pick;
    }
    // Right at a slip the frames around are split between the two positions, so their median
    // decides nothing. When both estimates land next to the frame before or after, the film has
    // already moved there on this frame: their mean is used.
    // The neighbour must itself be read by two agreeing estimates, so this never chains from one
    // doubtful frame to the next.
    for (int j : {centre + 1, centre - 1}) {
      if (j < 0 || j >= int(win.size()) || !win[size_t(j)].supported()) continue;
      const double nb = win[size_t(j)].value;
      const double mean = 0.5 * (r.a + r.b);
      if (std::abs(r.a - nb) <= base && std::abs(r.b - nb) <= base && std::abs(mean - nb) <= std::max(3.0, base / 2)) return mean;
    }
    return kNaN;
  }
  if (!std::isfinite(r.value)) return kNaN;
  if (std::isfinite(r.a) && std::isfinite(r.b)) return r.value;
  // One edge found by the wider search: kept only if the frame before or after reads the same.
  if (r.wide && !confirmedByNeighbour(r.value)) return kNaN;
  // A lone edge with hardly any readable frames around cannot be checked, and gap filling would
  // copy it onto the frames next to it: one misread would move several frames. Not followed.
  if (!context) return kNaN;
  // A real film or frame edge is there on every frame, or lost for a stretch (a dark scene, a
  // cut) and then back. A lone edge that comes and goes from one frame to the next (a faint
  // edge, or a line in the picture) is not a dependable reference: following it on some frames
  // and not on others would add jitter. Not followed.
  int flips = 0, prev = -1;
  for (int j = 0; j < int(win.size()); ++j) {
    if (!win[size_t(j)].inRange) continue;
    const int seen = std::isfinite(win[size_t(j)].value) || std::isfinite(win[size_t(j)].weak) ? 1 : 0;
    flips += prev >= 0 && seen != prev;
    prev = seen;
  }
  if (flips > 4) return kNaN;
  // Judge only with frames on both sides: at the start or end of a clip, or next to a gap,
  // fast weave on one side alone would make a correct reading look wrong.
  bool before = false, after = false;
  for (int j = 0; j < int(win.size()); ++j)
    if (std::isfinite(win[size_t(j)].value)) { before |= j < centre; after |= j > centre; }
  if (std::abs(r.value - mid) <= threshold) return r.value;
  if (!before || !after) {
    // A cut can leave one isolated false edge on the first or last frame.
    // Keep it only when its neighbour confirms the displacement, or when it continues the steady
    // movement of the next two frames (fast weave at the start or end of a clip). The nearer of
    // the two may be a faint edge; the farther must be read clearly.
    if (confirmedByNeighbour(r.value)) return r.value;
    const int dir = before ? -1 : 1, j1 = centre + dir, j2 = centre + 2 * dir;
    if (j2 < 0 || j2 >= int(win.size())) return kNaN;
    const double v1 = std::isfinite(win[size_t(j1)].value) ? win[size_t(j1)].value : win[size_t(j1)].weak;
    const double v2 = win[size_t(j2)].value;
    if (!std::isfinite(v1) || !std::isfinite(v2) || std::abs(r.value - v1) > threshold) return kNaN;
    return std::abs(2 * v1 - v2 - r.value) <= std::max(3.0, threshold / 2) ? r.value : kNaN;
  }
  // The same far-off position already lost to the opposite edge on nearby frames (two edges that
  // disagreed, the other one agreeing with the frames around): it is a line in the picture, here
  // read alone because the opposite edge was lost.
  const double same = std::max(3.0, base / 2);
  for (int j = 0; j < int(win.size()); ++j) {
    const Reading& o = win[size_t(j)];
    if (j == centre || !o.disagree || !std::isfinite(o.a) || !std::isfinite(o.b)) continue;
    if ((std::abs(o.a - r.value) <= same && std::abs(o.b - mid) <= threshold) || (std::abs(o.b - r.value) <= same && std::abs(o.a - mid) <= threshold)) return kNaN;
  }
  // A clear, straight edge as strong as on the reference frame is the film edge itself: the
  // film really jumped (a short slip at a splice), and stays there for more than one frame. A
  // picture detail is weaker or ragged, or gone on the next frame.
  if (r.quality >= 0.7 && confirmedWithin(r.value, same)) return r.value;
  int close = 0;
  for (double v : around) close += std::abs(v - mid) <= threshold / 2;
  return close * 10 >= int(around.size()) * 6 ? kNaN : r.value;
}

// Resolves optional rotation correction angle (radians) over the sliding window, rejecting isolated
// outliers while preserving smooth or stepped gate tilt.
inline double resolveAngle(const std::vector<Reading>& win, int centre) {
  const double a = win[size_t(centre)].angle;
  if (!std::isfinite(a) || std::abs(a) > 0.05) return kNaN;
  std::vector<double> around;
  for (int j = 0; j < int(win.size()); ++j)
    if (j != centre && std::isfinite(win[size_t(j)].angle) && std::abs(win[size_t(j)].angle) <= 0.05)
      around.push_back(win[size_t(j)].angle);
  if (around.size() < 3) return a;
  const double mid = median(around);
  std::vector<double> dev;
  for (double v : around) dev.push_back(std::abs(v - mid));
  const double thr = std::max(0.012, 4.0 * 1.4826 * median(dev) + 0.004);
  if (std::abs(a - mid) <= thr) return a;
  for (int j : {centre - 1, centre + 1})
    if (j >= 0 && j < int(win.size()) && std::isfinite(win[size_t(j)].angle) && std::abs(win[size_t(j)].angle - a) <= 0.006)
      return a;
  return kNaN;
}

// User-placed tracking region (normalized 0..1 centre, box size as % of width).
struct RegionSpec {
  bool enabled = false;
  double cx = 0.5, cy = 0.5;
  double sizePct = 6.0;
  int axisMode = 0;  // 0 Auto (from gradient structure), 1 2-D (X & Y), 2 Horizontal edge (Y), 3 Vertical edge (X)
};

struct CustomRegion {
  bool found = false;
  int mode = 0;  // 1 2-D feature, 2 horizontal edge (Y only), 3 vertical edge (X only)
  int tx0 = 0, tx1 = 0, ty0 = 0, ty1 = 0;
  int step = 1;
  double cx = 0, cy = 0;
  std::vector<float> patch2d;  // zero-mean 2-D template (mode 1)
  double norm2d = 0;
  Edge stepEdge[2];
  std::vector<double> prof1d;  // zero-mean 1-D template (mode 2: Y, mode 3: X)
  double norm1d = 0;
};

inline void customRegionBounds(const CustomRegion& reg, int radius, int& x0, int& x1, int& y0, int& y1) {
  x0 = reg.tx0 - (reg.mode == 2 ? 0 : radius);
  x1 = reg.tx1 + (reg.mode == 2 ? 0 : radius);
  y0 = reg.ty0 - (reg.mode == 3 ? 0 : radius);
  y1 = reg.ty1 + (reg.mode == 3 ? 0 : radius);
}

// The picture inside an aperture corner can change between frames. Once the
// template has identified the corner, refine each sharp step independently.
// A diffuse feature or two competing walls keep the template result.
template <class G>
Edge regionStep(const G& g, const CustomRegion& reg, int axis, int dx, int dy) {
  const int x0 = std::max(g.x0, reg.tx0 + dx), y0 = std::max(g.y0, reg.ty0 + dy);
  const int w = std::min(g.x0 + g.width, reg.tx1 + dx) - x0;
  const int h = std::min(g.y0 + g.height, reg.ty1 + dy) - y0;
  if (w < 6 || h < 6) return {};
  const int n = axis ? h : w, span = axis ? w : h;
  const int step = std::max(1, span / 64);
  std::vector<double> p(n);
  for (int j = 0; j < span; j += step)
    for (int i = 0; i < n; ++i) {
      const double v = g.at(x0 + (axis ? j : i), y0 + (axis ? i : j));
      p[i] += v * v;  // recover linear light before measuring partial pixel coverage
    }
  int k = 1;
  for (int i = 2; i < n; ++i)
    if (std::abs(p[i] - p[i-1]) > std::abs(p[k] - p[k-1])) k = i;
  if (k < 2 || k > n - 2) return {};
  const double slope = p[k] - p[k-1];
  const double sign = slope < 0 ? -1 : 1;
  const double a = std::max(0.0, sign * (p[k-1] - p[k-2]));
  const double b = std::max(0.0, sign * (p[k+1] - p[k]));
  const double total = a + std::abs(slope) + b;
  if (total < 0.015 * ((span + step - 1) / step)) return {};
  for (int i = 1; i < n; ++i)
    if (std::abs(i - k) > 1 && std::abs(p[i] - p[i-1]) > 0.45 * total) return {};
  Edge edge;
  edge.position = (axis ? y0 : x0) + k + (b - a) / total;
  edge.strength = sign * total;
  return edge;
}

template <class G>
CustomRegion detectCustomRegion(const G& ref, const RegionSpec& spec) {
  CustomRegion reg;
  if (!spec.enabled || ref.width < 40 || ref.height < 40) return reg;
  const int w = ref.width, h = ref.height;
  const int half = std::clamp(int(std::lround(0.5 * std::clamp(spec.sizePct, 1.0, 25.0) / 100.0 * w)), 10, std::min(w, h) / 4);
  const int rawCx = std::clamp(int(std::lround(std::clamp(spec.cx, 0.0, 1.0) * (w - 1))), 8, w - 9);
  const int rawCy = std::clamp(int(std::lround(std::clamp(spec.cy, 0.0, 1.0) * (h - 1))), 8, h - 9);
  // Classify mode first using a small local probe around the requested centre.
  const int probeH = std::min({half, 24, rawCx, w - 1 - rawCx, rawCy, h - 1 - rawCy});
  if (probeH < 6) return reg;
  double sxx = 0, syy = 0;
  for (int y = rawCy - probeH + 1; y < rawCy + probeH - 1; ++y)
    for (int x = rawCx - probeH + 1; x < rawCx + probeH - 1; ++x) {
      const double gx = double(ref.at(x + 1, y)) - double(ref.at(x - 1, y));
      const double gy = double(ref.at(x, y + 1)) - double(ref.at(x, y - 1));
      sxx += gx * gx;
      syy += gy * gy;
    }
  if (sxx + syy <= 1e-9) return reg;
  if (spec.axisMode >= 1 && spec.axisMode <= 3) reg.mode = spec.axisMode;
  else if (sxx >= 0.12 * syy && syy >= 0.12 * sxx) reg.mode = 1;
  else if (syy > sxx) reg.mode = 2;
  else reg.mode = 3;

  // For 1-D edges, use a thin-across / wide-along strip scaled to frame resolution so borders
  // close to the scan edge keep full search room while 4K/4.6K dividers stay well inside the box.
  const int maxAcross = std::max(12, std::min(w, h) / 48);
  int hx = half, hy = half;
  if (reg.mode == 2) { hx = std::min(w / 4, std::max(half * 2, 48)); hy = std::clamp(half / 2, 10, maxAcross); }
  else if (reg.mode == 3) { hx = std::clamp(half / 2, 10, maxAcross); hy = std::min(h / 4, std::max(half * 2, 48)); }
  const int cx = std::clamp(rawCx, hx, w - 1 - hx);
  const int cy = std::clamp(rawCy, hy, h - 1 - hy);
  reg.tx0 = std::max(0, cx - hx);
  reg.tx1 = std::min(w, cx + hx);
  reg.ty0 = std::max(0, cy - hy);
  reg.ty1 = std::min(h, cy + hy);
  if (reg.tx1 - reg.tx0 < 12 || reg.ty1 - reg.ty0 < 12) return reg;
  reg.cx = 0.5 * (reg.tx0 + reg.tx1);
  reg.cy = 0.5 * (reg.ty0 + reg.ty1);

  if (reg.mode == 2) {
    // 1-D vertical gradient template: locks onto the exact edge transition, immune to scene brightness.
    const int ny = reg.ty1 - reg.ty0, nx = reg.tx1 - reg.tx0;
    std::vector<double> rawP(size_t(ny), 0.0);
    for (int y = 0; y < ny; ++y) {
      double s = 0;
      for (int x = reg.tx0; x < reg.tx1; ++x) s += ref.at(x, reg.ty0 + y);
      rawP[size_t(y)] = s / double(nx);
    }
    reg.prof1d.assign(size_t(ny - 2), 0.0);
    for (int y = 1; y < ny - 1; ++y) reg.prof1d[size_t(y - 1)] = rawP[size_t(y + 1)] - rawP[size_t(y - 1)];
    double n2 = 0; for (double v : reg.prof1d) n2 += v * v;
    if (n2 <= 1e-10) return reg;
    reg.norm1d = n2;
  } else if (reg.mode == 3) {
    const int nx = reg.tx1 - reg.tx0, ny = reg.ty1 - reg.ty0;
    std::vector<double> rawP(size_t(nx), 0.0);
    for (int x = 0; x < nx; ++x) {
      double s = 0;
      for (int y = reg.ty0; y < reg.ty1; ++y) s += ref.at(reg.tx0 + x, y);
      rawP[size_t(x)] = s / double(ny);
    }
    reg.prof1d.assign(size_t(nx - 2), 0.0);
    for (int x = 1; x < nx - 1; ++x) reg.prof1d[size_t(x - 1)] = rawP[size_t(x + 1)] - rawP[size_t(x - 1)];
    double n2 = 0; for (double v : reg.prof1d) n2 += v * v;
    if (n2 <= 1e-10) return reg;
    reg.norm1d = n2;
  } else {
    reg.step = std::max(1, std::max(reg.tx1 - reg.tx0, reg.ty1 - reg.ty0) / 36);
    double m = 0;
    int cnt = 0;
    for (int y = reg.ty0; y < reg.ty1; y += reg.step)
      for (int x = reg.tx0; x < reg.tx1; x += reg.step) { m += ref.at(x, y); ++cnt; }
    if (cnt < 16) return reg;
    m /= double(cnt);
    reg.patch2d.reserve(size_t(cnt));
    double n2 = 0;
    for (int y = reg.ty0; y < reg.ty1; y += reg.step)
      for (int x = reg.tx0; x < reg.tx1; x += reg.step) {
        const float d = float(ref.at(x, y) - m);
        reg.patch2d.push_back(d);
        n2 += double(d) * d;
      }
    if (n2 <= 1e-10) return reg;
    reg.norm2d = n2;
    for (int a = 0; a < 2; ++a) reg.stepEdge[a] = regionStep(ref, reg, a, 0, 0);
  }
  reg.found = true;
  FGS_LOG("custom region: mode %d box %d..%d x %d..%d (step %d)\n", reg.mode, reg.tx0, reg.tx1, reg.ty0, reg.ty1, reg.step);
  return reg;
}

struct RegionMatch {
  double dx = kNaN, dy = kNaN;  // corrections (-measured shift), NaN on unmeasured axis
  double quality = 0;
};

template <class G>
RegionMatch measureCustomRegion(const G& g, const CustomRegion& reg, int radius) {
  RegionMatch out;
  if (!reg.found || radius < 2) return out;
  // A box can touch the edge of the scan. Compare the part that still
  // overlaps, including shifts towards the raster, while retaining at
  // least three quarters of the template in each measured direction.
  const int nx = reg.tx1 - reg.tx0, ny = reg.ty1 - reg.ty0;
  if (reg.mode == 2 || reg.mode == 3) {
    const bool rows = reg.mode == 2;
    const int t0 = rows ? reg.ty0 : reg.tx0, t1 = rows ? reg.ty1 : reg.tx1;
    const int start = rows ? g.y0 : g.x0, end = start + (rows ? g.height : g.width);
    const int a = rows ? reg.tx0 : reg.ty0, b = rows ? reg.tx1 : reg.ty1;
    const int across = rows ? g.x0 : g.y0;
    if (a < across || b > across + (rows ? g.width : g.height)) return out;
    const int s0 = std::max(start, t0 - radius), s1 = std::min(end, t1 + radius);
    const int ng = int(reg.prof1d.size());
    if (s1 - s0 < 3 || ng < 3) return out;
    std::vector<double> profile(size_t(s1 - s0), 0.);
    for (int i = s0; i < s1; ++i) {
      double sum = 0;
      for (int j = a; j < b; ++j) sum += rows ? g.at(j, i) : g.at(i, j);
      profile[size_t(i - s0)] = sum / double(b - a);
    }
    const int low = std::max(-radius, s0 - t0 - ng/4);
    const int high = std::min(radius, s1 - t1 + ng/4);
    if (high - low < 2) return out;
    std::vector<double> sc(size_t(high - low + 1), -2.);
    for (int shift = low; shift <= high; ++shift) {
      const int k = t0 + shift - s0;
      double cv = 0, cov = 0, rn = 0;
      for (int i = std::max(0, -k); i < std::min(ng, s1 - s0 - 2 - k); ++i) {
        const double v = profile[size_t(k + i + 2)] - profile[size_t(k + i)];
        const double ref = reg.prof1d[size_t(i)];
        cv += v * v;
        cov += v * ref;
        rn += ref * ref;
      }
      if (rn >= 0.5 * reg.norm1d && cv > 0.04 * rn)
        sc[size_t(shift - low)] = cov / std::sqrt(cv * rn);
    }
    const size_t best = size_t(std::max_element(sc.begin(), sc.end()) - sc.begin());
    out.quality = std::max(0., sc[best]);
    if (best == 0 || best + 1 == sc.size() || sc[best] < 0.70) return out;
    const double l = sc[best - 1], m = sc[best], r = sc[best + 1];
    const double curve = l - 2 * m + r;
    const double frac = curve < -1e-9 && l >= -1 && r >= -1
        ? std::clamp(0.5 * (l - r) / curve, -0.5, 0.5) : 0.0;
    (rows ? out.dy : out.dx) = -(double(low + int(best)) + frac);
    return out;
  }
  // Mode 1: 2-D coarse-to-fine ZNCC
  const int sxMin = std::max(-radius, g.x0 - reg.tx0 - nx/4);
  const int sxMax = std::min(radius, (g.x0 + g.width) - reg.tx1 + nx/4);
  const int syMin = std::max(-radius, g.y0 - reg.ty0 - ny/4);
  const int syMax = std::min(radius, (g.y0 + g.height) - reg.ty1 + ny/4);
  if (sxMax - sxMin < 2 || syMax - syMin < 2) return out;
  const int nPix = int(reg.patch2d.size());
  auto eval = [&](int shx, int shy, int sub) {
    const int l = std::max(reg.tx0, g.x0 - shx), r = std::min(reg.tx1, g.x0 + g.width - shx);
    const int t = std::max(reg.ty0, g.y0 - shy), b = std::min(reg.ty1, g.y0 + g.height - shy);
    const int stride = (nx + reg.step - 1) / reg.step;
    const int firstX = (l - reg.tx0 + reg.step - 1) / reg.step;
    const int firstY = (t - reg.ty0 + reg.step - 1) / reg.step;
    const int lastX = (r - reg.tx0 + reg.step - 1) / reg.step;
    const int lastY = (b - reg.ty0 + reg.step - 1) / reg.step;
    double sum = 0, total = 0, cv = 0, cov = 0, rn = 0;
    int count = 0;
    for (int j = firstY; j < lastY; ++j)
      for (int i = firstX; i < lastX; ++i) {
        const int idx = j * stride + i;
        if (sub > 1 && (idx % sub) != 0) continue;
        const double v = g.at(reg.tx0 + i*reg.step + shx, reg.ty0 + j*reg.step + shy);
        const double ref = reg.patch2d[size_t(idx)];
        sum += v; total += ref;
        cv += v * v; rn += ref * ref; cov += v * ref; ++count;
      }
    if (count < 8) return -2.0;
    // Re-centre both sets of samples over their common support.
    cv -= sum * sum / count;
    rn -= total * total / count;
    cov -= sum * total / count;
    if (cv <= 0 || rn <= 0 || rn < 0.2 * reg.norm2d / sub) return -2.0;
    const double denom = std::sqrt(cv * rn);
    return denom > 1e-12 ? std::clamp(cov / denom, -1., 1.) : -2.0;
  };
  const int coarse = std::max(2, radius / 16);
  struct Peak { int x, y; double s; };
  std::vector<Peak> peaks;
  for (int shy = syMin; shy <= syMax; shy += coarse)
    for (int shx = sxMin; shx <= sxMax; shx += coarse)
      peaks.push_back({shx, shy, eval(shx, shy, nPix > 256 ? 2 : 1)});
  std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) { return a.s > b.s; });
  std::vector<Peak> seeds;
  for (const Peak& p : peaks) {
    bool close = false;
    for (const Peak& s : seeds) close |= std::abs(p.x - s.x) <= coarse && std::abs(p.y - s.y) <= coarse;
    if (!close) { seeds.push_back(p); if (seeds.size() == 3) break; }
  }
  int bx = 0, by = 0;
  double best = -2.0;
  for (const Peak& seed : seeds) {
    const int rx0 = std::max(sxMin, seed.x - coarse - 1), rx1 = std::min(sxMax, seed.x + coarse + 1);
    const int ry0 = std::max(syMin, seed.y - coarse - 1), ry1 = std::min(syMax, seed.y + coarse + 1);
    for (int shy = ry0; shy <= ry1; ++shy)
      for (int shx = rx0; shx <= rx1; ++shx) {
        const double sc = eval(shx, shy, 1);
        if (sc > best) { best = sc; bx = shx; by = shy; }
      }
  }
  out.quality = std::max(0.0, best);
  if (best < 0.55 || bx <= sxMin || bx >= sxMax || by <= syMin || by >= syMax) return out;
  auto quad = [](double a, double b, double c) {
    if (a < -1. || c < -1.) return 0.;
    const double d = a - 2 * b + c;
    return d < -1e-9 ? std::clamp(0.5 * (a - c) / d, -0.5, 0.5) : 0.0;
  };
  const double fractionX = quad(eval(bx - 1, by, 1), best, eval(bx + 1, by, 1));
  const double fractionY = quad(eval(bx, by - 1, 1), best, eval(bx, by + 1, 1));
  out.dx = -(double(bx) + fractionX);
  out.dy = -(double(by) + fractionY);
  for (int axis = 0; axis < 2; ++axis) {
    const auto& ref = reg.stepEdge[axis];
    if (!ref.ok()) continue;
    const Edge now = regionStep(g, reg, axis, bx, by);
    double& shift = axis ? out.dy : out.dx;
    const double refined = ref.position - now.position;
    if (now.strength * ref.strength > 0 && std::abs(refined - shift) < 1.0) shift = refined;
  }
  return out;
}

// What a clip is tracked by, decided once from the reference frame and frames near it.
enum Track { kTrackEdges = 0, kTrackPerforations = 1, kTrackAutomatic = 2, kTrackCustom = 3 };
struct Setup {
  Geometry geometry;
  EdgeSet reference;
  Strip strip;
  Strip otherStrip;         // opposite side's perforations when both sides carry matching holes
  CustomRegion regions[2];  // user-placed tracking regions (kTrackCustom)
  int track = kTrackEdges;  // resolved: edges, perforations, or custom
  int side = kLeft;         // resolved perforation side
  bool automatic = false;   // track or side was chosen by the plugin
  // Share of the sample frames on which each axis could be read (horizontal, vertical).
  double cover[2] = {0, 0};
  // Whether each axis has something reliable to follow. An axis that rests on a single frame
  // edge which is lost, or much fainter than on the reference, on any sample frame is left as
  // it is: such an "edge" is usually a line in the picture, and following it moves steady film.
  bool trusted[2] = {true, true};
  // Wider search for frames the normal one cannot read (see takeWide). 0 when there is none.
  int wideRadius = 0;
  Strip wideStrip;       // perforations: the same holes, profiled for the wider search
  Strip otherWideStrip;  // opposite side's perforations, profiled for the wider search
  // Perforations only: on the sample frames the picture frame moves against steady
  // perforations on this axis (a print whose picture was printed out of step with the holes).
  bool frameMoves[2] = {false, false};
  // Perforations only: this axis follows the frame edges instead (Automatic, when frameMoves).
  bool edgeAxis[2] = {false, false};
  bool edgesFollowHoles = false;  // both aperture sides tracked the same sideways weave
  // Perforations, Automatic: both side edges of the picture were found, so a sideways gate slip
  // can be checked against the picture (followSlip).
  bool slipSides = false;
  bool checkClippedPerforations = false;  // use the aperture when only clipped hole readings are doubtful
  // Perforations, Automatic: the frame lines, followed vertically when found.
  FrameLines lines;
  // The sample frame the profiles come from: 0, the reference frame, unless that one is a
  // splice, a leader or a torn frame (see setupTracking).
  int profileSample = 0;
  // Correct Frame Size: the typical height between the two followed horizontal edges on the
  // sample frames, against the reference frame's (1: the same). NaN without such a pair.
  double typicalHeight = kNaN;
};

// The wider search: two and a half times the normal one, at most 8% of the width.
inline int wideSearch(int radius, int width) { return std::min(radius * 5 / 2, int(0.08 * width)); }

// A frame the normal search could not read on an axis (the film slipped further than the
// search range, usually at a splice) is read again with the wider search. That reading is used
// when two independent estimates agree on it (two opposite edges or both halves of the
// perforation strip), or when it comes from one clear edge (as clear as resolveReading wants for a real slip).
// Over a wide search a lone edge can lock onto a nearby line, so resolveReading also wants the
// frame before or after to agree with it.
inline void takeWide(std::array<Reading, 2>& r, const std::array<Reading, 2>& wide, bool perf = false) {
  // Horizontal hole templates depend on vertical alignment. A slip beyond the
  // normal search can put both halves of one strip on the same wrong wall.
  // If the wider search aligns both rows and they agree on both axes, use
  // their horizontal position too. Keep an independently verified normal fit.
  if (perf && !r[1].supported() &&
      wide[0].pairedPerforations && wide[1].pairedPerforations) {
    r[0] = wide[0];
    r[0].wide = true;
  }
  for (size_t a = 0; a < 2; ++a) {
    const Reading& w = wide[a];
    if (r[a].supported() || (!perf && std::isfinite(r[a].value)) || !std::isfinite(w.value) || w.disagree) continue;
    const bool two = std::isfinite(w.a) && std::isfinite(w.b);
    const bool normal = std::isfinite(r[a].value) || r[a].disagree;
    // A normal perforation reading with a candidate of its own is replaced only by two agreeing
    // wider estimates. Either way the normal candidate is kept in case no neighbouring frame
    // confirms the wider one.
    if (perf && normal && !two) continue;
    if (!two && w.quality < 0.7) continue;
    const Reading n = r[a];
    r[a] = w;
    r[a].wide = true;
    if (normal) {
      r[a].hasNormal = true;
      r[a].nValue = n.value; r[a].nA = n.a; r[a].nB = n.b; r[a].nQuality = n.quality; r[a].nDisagree = n.disagree;
    }
  }
  if (!std::isfinite(r[0].angle) && std::isfinite(wide[0].angle)) r[0].angle = wide[0].angle;
}
// Whether the wider search is worth trying: an axis not read, or (perforations) read without
// both halves of the strip agreeing on it.
inline bool wantsWide(const std::array<Reading, 2>& r, bool perf = false) {
  for (const Reading& x : r)
    if (!std::isfinite(x.value) || (perf && !x.supported())) return true;
  return false;
}

// Share of sample frames whose two independent estimates both exist and agree, per axis.
template <class G>
std::array<double, 2> stripCover(const std::vector<const G*>& frames, const Strip& s, int radius) {
  std::array<double, 2> c{0, 0};
  if (!s.found || frames.empty()) return c;
  for (const G* f : frames) {
    const auto r = readStrip(*f, s, radius);
    for (int a = 0; a < 2; ++a)
      if (std::isfinite(r[size_t(a)].value) && std::isfinite(r[size_t(a)].a) && std::isfinite(r[size_t(a)].b)) c[size_t(a)] += 1;
  }
  for (auto& v : c) v /= double(frames.size());
  return c;
}
// The same with the wider search on frames the normal one cannot read, as readFrame does: a
// splice right at the reference frame can put the holes of the frames after it further away
// than the normal search, though well under half the distance between holes.
template <class G>
std::array<double, 2> stripCoverWide(const std::vector<const G*>& frames, const Strip& s, const Strip& w, int radius) {
  std::array<double, 2> c{0, 0};
  if (!s.found || frames.empty()) return c;
  for (const G* f : frames) {
    auto r = readStrip(*f, s, radius);
    if (w.found && wantsWide(r, true)) {
      const auto x = readStrip(*f, w, w.radius);
      for (int a = 0; a < 2; ++a) if (!r[size_t(a)].supported() && x[size_t(a)].supported()) r[size_t(a)] = x[size_t(a)];
    }
    for (int a = 0; a < 2; ++a) if (r[size_t(a)].supported()) c[size_t(a)] += 1;
  }
  for (auto& v : c) v /= double(frames.size());
  return c;
}
template <class G>
std::array<double, 2> edgeCover(const std::vector<const G*>& frames, const Geometry& geo, const EdgeSet& ref, const bool use[4], int radius) {
  std::array<double, 2> c{0, 0};
  if (frames.empty()) return c;
  for (const G* f : frames) {
    const auto r = readEdges(*f, geo, ref, use, radius);
    for (int a = 0; a < 2; ++a) if (std::isfinite(r[size_t(a)].value)) c[size_t(a)] += 1;
  }
  for (auto& v : c) v /= double(frames.size());
  return c;
}

// Per axis: false when most sample frames read the axis from one edge only and, on some sample
// frame, that edge is missing or less than half as clear as on the reference frame. Two opposite
// edges that agree confirm each other; a single edge has only its clarity to vouch for it.
template <class G>
std::array<bool, 2> edgeTrust(const std::vector<const G*>& frames, const Geometry& geo, const EdgeSet& ref, const bool use[4], int radius) {
  std::array<bool, 2> t{true, true};
  if (frames.empty()) return t;
  const int wide = wideSearch(radius, frames.front()->width);
  int single[2]{}, read[2]{};
  bool doubtful[2]{};
  for (const G* f : frames) {
    EdgeSet m, mw;
    const auto normal = readEdges(*f, geo, ref, use, radius, &m);
    std::array<Reading, 2> wider;
    bool readWide = false;
    for (int a = 0; a < 2; ++a) {
      const int s0 = a * 2, s1 = s0 + 1;
      const bool hasBoth = geo.found[s0] && geo.found[s1] && use[s0] && use[s1];
      Reading r = normal[size_t(a)];
      const EdgeSet* measurement = &m;
      // A splice can move farther than the normal search. Read both axes
      // together and reuse that measurement when checking a lone edge.
      if (!std::isfinite(r.value) && !r.disagree && wide > radius + 2) {
        if (!readWide) {
          wider = readEdges(*f, geo, ref, use, wide, &mw);
          readWide = true;
        }
        const Reading& rw = wider[size_t(a)];
        if (std::isfinite(rw.value) && (rw.supported() || (!hasBoth && rw.quality >= 0.7))) {
          measurement = &mw;
          r = rw;
        }
      }
      const bool two = std::isfinite(r.a) && std::isfinite(r.b);
      if (!std::isfinite(r.value)) { if (!two) doubtful[a] = true; continue; }
      ++read[a];
      if (!two) {
        ++single[a];
        const auto& edge = measurement->edge;
        const int s = edge[s0].ok() && std::abs(-(edge[s0].position - ref.edge[s0].position) - r.value) < 1e-9 ? s0 : s1;
        if (r.quality < 0.5 || edge[s].cover < 0.35) doubtful[a] = true;
      }
    }
  }
  for (int a = 0; a < 2; ++a) {
    const int s0 = a * 2, s1 = s0 + 1;
    t[size_t(a)] = ((geo.found[s0] && use[s0]) || (geo.found[s1] && use[s1])) &&
                   !(single[a] * 2 > read[a] && doubtful[a]);
  }
  return t;
}

// `raw` are the sample frames as sent (reference first), `edges` the same frames on the
// perceptual scale used for frame edges. `track` and `side` may be automatic (2).
// Automatic: perforations, when a strip of holes is found whose upper and lower halves agree
// on both axes on nearly every sample frame (they repeat on every frame, stay visible in dark
// scenes and are not cut by the picture); otherwise the frame edges.
template <class G>
void addWide(Setup& st, const std::vector<const G*>& raw, int radius,
             StripScores<G>* scores = nullptr) {
  if (raw.empty()) return;
  const int wide = wideSearch(radius, raw.front()->width);
  if (wide <= radius + 2) return;
  if (st.track != kTrackPerforations) { st.wideRadius = wide; return; }
  if (!st.strip.found) return;
  // The same holes, searched further. Kept only when the search really is wider (it stays under
  // half the distance between holes) and the columns overlap the holes already chosen.
  auto makeWide = [&](const Strip& base, int side) {
    Strip w = detectStripSafe(raw, st.geometry, side, wide, scores);
    if (!w.found || w.radius <= base.radius + 2 || w.hole1 <= base.hole0 || w.hole0 >= base.hole1) return Strip{};
    // Vertical slips can be large (splices), but horizontal weave stays within the normal search.
    const int baseRx = base.radiusX > 0 ? base.radiusX : base.radius;
    w.radiusX = w.radiusX > 0 ? std::min(w.radiusX, baseRx) : baseRx;
    if (!base.holeCols.empty()) {
      w.brightHoles = base.brightHoles;
      readHoleSides(w, *raw.front(), base.side0, base.side1, w.radius);
    } else if (!base.holePatches.empty()) {
      w.brightHoles = base.brightHoles;
      w.holePatches = base.holePatches;
      w.patchRx = base.patchRx;
      w.wallX0 = base.wallX0;
      w.wallX1 = base.wallX1;
    }
    return w;
  };
  Strip w = makeWide(st.strip, st.side);
  if (!w.found) return;
  st.wideStrip = w;
  st.wideRadius = w.radius;
  if (st.otherStrip.found) st.otherWideStrip = makeWide(st.otherStrip, 1 - st.side);
  FGS_LOG("wider search for lost frames: %d px\n", st.wideRadius);
}

enum class SearchMode { Normal, IgnoreHoles, PairedOnly };

template <class G>
Setup setupTrackingNormal(const std::vector<const G*>& raw, const std::vector<const G*>& edges, int track, int side, const bool use[4], int radius, SearchMode mode = SearchMode::Normal,
                          StripScores<G>* scores = nullptr) {
  Setup st;
  st.geometry = detectGeometry(edges, radius);
  st.reference = edges.empty() ? EdgeSet() : measureEdges(*edges.front(), st.geometry, use, radius);
  const bool autoTrack = track == kTrackAutomatic, autoSide = side > kRight;
  st.automatic = autoTrack || (track == kTrackPerforations && autoSide);
  if (track != kTrackEdges) {
    double best = -1;
    Strip cand[2];
    std::array<double, 2> candCover[2] = {{0, 0}, {0, 0}};
    for (int s : {kLeft, kRight}) {
      if (!autoSide && s != side) continue;
      Strip strip = detectStripSafe(raw, st.geometry, s, radius, scores);
      // When probing alternate reference frames only a matched pair of
      // periodic strips can replace the current setup.
      if (mode == SearchMode::PairedOnly && (!strip.found || strip.pitch <= 0)) return st;
      // Chosen on the column variation when 2-D hole patches are absent; keep verified 2-D hole
      // patches so holes clipped at the scan edge (flat white interior) are scored on their walls.
      Strip columns = strip;
      columns.holeCols.clear();
      columns.holeColsHalf[0].clear();
      columns.holeColsHalf[1].clear();
      // Lost sample frames are read again with the wider search, as every frame is.
      Strip wideColumns;
      const int wr = wideSearch(radius, raw.front()->width);
      if (strip.found && wr > radius + 2) {
        wideColumns = detectStripSafe(raw, st.geometry, s, wr, scores);
        if (!wideColumns.found || wideColumns.radius <= strip.radius + 2 || wideColumns.hole1 <= strip.hole0 || wideColumns.hole0 >= strip.hole1) wideColumns = Strip{};
        wideColumns.holeCols.clear(); wideColumns.holeColsHalf[0].clear(); wideColumns.holeColsHalf[1].clear();
      }
      const auto c = stripCoverWide(raw, columns, wideColumns, radius);
      // Automatic choice: the holes must also repeat down the strip. Picture content or a
      // static border can read consistently but has no regular spacing.
      // Two sides read equally often: the one the normal search reads better.
      const auto cn = stripCover(raw, columns, radius);
      const bool validPerf = strip.pitch > 0 || (strip.singleHole && c[1] >= 0.75);
      const double score = (autoTrack || autoSide) && !validPerf ? 0.0 : std::min(c[0], c[1]) + 1e-3 * std::min(cn[0], cn[1]);
      FGS_LOG("perforations %s: %s, cover %.2f %.2f\n", s == kLeft ? "left" : "right", strip.found ? "found" : "not found", c[0], c[1]);
      cand[s] = strip;
      candCover[s] = c;
      if (strip.found && score > best) { best = score; st.strip = strip; st.side = s; st.cover[0] = c[0]; st.cover[1] = c[1]; }
    }
    // Both sides of one film carry the same holes. A band on one side that repeats at 2 to 4
    // times the other side's hole spacing is the frame repeating (picture crossed by the frame
    // lines, e.g. a row of windows), not holes: the side with the holes' own spacing is followed.
    if (autoSide && cand[kLeft].found && cand[kRight].found && cand[kLeft].pitch > 0 && cand[kRight].pitch > 0) {
      const int big = cand[kLeft].pitch > cand[kRight].pitch ? kLeft : kRight, lesser = 1 - big;
      const double ratio = double(cand[big].pitch) / cand[lesser].pitch;
      const auto& cs = candCover[lesser];
      if (ratio > 1.8 && ratio < 4.3 && std::abs(ratio - std::round(ratio)) < 0.12 && st.side == big && std::min(cs[0], cs[1]) >= 0.5) {
        FGS_LOG("perforations %s: spacing %d is %.2f times the other side's %d, the frame repeating; following %s\n",
                big == kLeft ? "left" : "right", cand[big].pitch, ratio, cand[lesser].pitch, lesser == kLeft ? "left" : "right");
        st.strip = cand[lesser]; st.side = lesser; st.cover[0] = cs[0]; st.cover[1] = cs[1];
      }
    }
    auto attachOther = [&]() {
      if (!autoSide || !st.strip.found || st.strip.pitch <= 0) return;
      const int os = 1 - st.side;
      if (!cand[os].found || cand[os].pitch <= 0) return;
      const double maxP = std::max(st.strip.pitch, cand[os].pitch);
      if (std::abs(st.strip.pitch - cand[os].pitch) <= std::max(4.0, 0.03 * maxP) && candCover[os][1] >= 0.5) {
        st.otherStrip = cand[os];
        allowPairedWallSearch(st.strip, st.otherStrip, raw.front()->width);
        FGS_LOG("perforations both sides: using %s as secondary (pitch %d vs %d)\n", os == kLeft ? "left" : "right", cand[os].pitch, st.strip.pitch);
      }
    };
    if (!autoTrack) { st.track = kTrackPerforations; attachOther(); return st; }  // asked for perforations: report what was found
    // Automatic: evenly spaced holes (or a verified single Super 8 hole) that read on at least half
    // the sample frames, and at least as reliably as the frame edges. Also prefer strongly verified
    // periodic perforations (>= 0.75 cover on both axes) over single-sided frame edges (which lack
    // an opposing side and can lock onto an optical soundtrack).
    if (mode == SearchMode::PairedOnly) {
      attachOther();
      if (!st.otherStrip.found || std::min(st.cover[0], st.cover[1]) < 0.75) return st;
    }
    const auto ce = edgeCover(edges, st.geometry, st.reference, use, radius);
    if (mode != SearchMode::IgnoreHoles && st.strip.found && best >= 0.5 && best + 1e-9 >= std::min(ce[0], ce[1])) {
      st.track = kTrackPerforations;
      if (mode != SearchMode::PairedOnly) attachOther();
      return st;
    }
    if (mode == SearchMode::PairedOnly) return st;
    st.strip = Strip{};
    st.otherStrip = Strip{};
    st.track = kTrackEdges;
    st.cover[0] = ce[0]; st.cover[1] = ce[1];
    const auto t = edgeTrust(edges, st.geometry, st.reference, use, radius);
    st.trusted[0] = t[0]; st.trusted[1] = t[1];
    return st;
  }
  st.track = kTrackEdges;
  const auto c = edgeCover(edges, st.geometry, st.reference, use, radius);
  st.cover[0] = c[0]; st.cover[1] = c[1];
  const auto t = edgeTrust(edges, st.geometry, st.reference, use, radius);
  st.trusted[0] = t[0]; st.trusted[1] = t[1];
  return st;
}

// Per axis, with perforations tracked: whether the picture frame moves against the holes on the
// sample frames. It does when both halves of the strip and both opposite frame edges read and
// agree on nearly every sample frame, and each edge's movement minus the holes' movement spreads
// by more than about 0.1% of the width (2 px on a 2K scan). In some prints the picture was printed out of step with the
// perforations; the holes then hold still while the picture still weaves.
template <class G>
std::array<bool, 2> frameInsidePerforations(const std::vector<const G*>& raw, const std::vector<const G*>& edges, const Setup& st, const bool use[4], int radius,
                                            bool* edgesFollowHoles = nullptr) {
  if (edgesFollowHoles) *edgesFollowHoles = false;
  std::array<bool, 2> moves{false, false};
  if (st.track != kTrackPerforations || !st.strip.found || raw.size() < 3 || raw.size() != edges.size()) return moves;
  const double limit = std::max(2.0, 0.001 * raw.front()->width);
  std::vector<std::array<Reading, 2>> strips, borders;
  for (size_t f = 1; f < raw.size(); ++f) {
    strips.push_back(readStrip(*raw[f], st.strip, radius));
    borders.push_back(readEdges(*edges[f], st.geometry, st.reference, use, radius));
  }
  for (int a = 0; a < 2; ++a) {
    // Each frame edge against the holes, separately: a translation of the picture frame moves
    // both opposite edges the same way. One edge alone moving (the picture's width changing, a
    // misread) is not the frame moving.
    double lo[2] = {0, 0}, hi[2] = {0, 0};  // the reference: all at 0
    int both = 0;
    double excursion = 0;
    for (size_t f = 0; f < strips.size(); ++f) {
      const Reading& p = strips[f][size_t(a)];
      const Reading& e = borders[f][size_t(a)];
      // Only frames where both halves of the strip and both frame edges agree.
      if (!p.supported() || !e.supported()) continue;
      ++both;
      excursion = std::max(excursion, std::abs(p.value));
      const double d[2] = {e.a - p.value, e.b - p.value};
      for (int k = 0; k < 2; ++k) { lo[k] = std::min(lo[k], d[k]); hi[k] = std::max(hi[k], d[k]); }
    }
    const int others = int(raw.size()) - 1;
    const double spread = std::min(hi[0] - lo[0], hi[1] - lo[1]);
    const bool covered = both >= std::max(2, others - 1);
    moves[size_t(a)] = covered && spread > limit;
    if (a == 0 && edgesFollowHoles && covered && excursion > limit &&
        std::max(hi[0] - lo[0], hi[1] - lo[1]) <= limit)
      *edgesFollowHoles = true;
    FGS_LOG("frame against perforations, %s: read on %d/%d, spread %.2f/%.2f px (limit %.2f)\n", a ? "vertical" : "horizontal", both, others, hi[0] - lo[0], hi[1] - lo[1], limit);
  }
  return moves;
}

// A full, straight aperture can register small movements below the
// picture-to-perforation test's threshold. Demand the same surround on
// all four sides, and confirm the two horizontal borders move together
// on the sample frames. Where the row of holes touches the picture, its
// wall can masquerade as the near side of the aperture. Register against
// the far side only if it is strong and tracks the film throughout.
template <class G>
void registerAperture(const std::vector<const G*>& raw, const std::vector<const G*>& edges, Setup& st, const bool use[4], int radius) {
  if (edges.size() < 4 || raw.size() != edges.size()) return;
  auto& g = st.geometry;
  const int nearSide = st.strip.side, farSide = 1 - nearSide;
  for (int s = 0; s < 4; ++s) {
    if (!use[s] || !g.found[s] || g.bright[s] != g.bright[kTop] || std::isfinite(g.padPos[s])) return;
    if (s != nearSide) {
      const Edge& e = st.reference.edge[s];
      if (!e.ok() || e.strength < 0.08 || e.cover < 0.8) return;
    }
  }
  if (g.center[kBottom] - g.center[kTop] < 0.55 * g.height ||
      g.center[kRight] - g.center[kLeft] < 0.60 * g.width) return;
  const double wall = st.strip.holePatches.empty() ?
      (nearSide == kLeft ? st.strip.hole1 : st.strip.hole0) :
      (nearSide == kLeft ? st.strip.holePatches.front().tx1 : st.strip.holePatches.front().tx0);
  const bool adjacent = std::abs(wall - g.center[nearSide]) <= std::max(4.0, 0.006 * g.width);
  const double tolerance = std::max(1.0, 0.001 * g.height);
  double minY = 0, maxY = 0;
  int count = 0, follows = 0;
  for (size_t i = 1; i < edges.size(); ++i) {
    EdgeSet measured;
    const auto r = readEdges(*edges[i], g, st.reference, use, radius, &measured);
    const auto& y = r[1];
    if (!y.supported() || std::abs(y.a - y.b) > tolerance) continue;
    const auto& e = measured.edge[farSide];
    if (e.cover < 0.8 || e.strength < 0.5 * st.reference.edge[farSide].strength) continue;
    minY = std::min(minY, y.value);
    maxY = std::max(maxY, y.value);
    ++count;
    if (adjacent) {
      const auto p = readStrip(*raw[i], st.strip, radius);
      const double x = st.reference.edge[farSide].position - e.position;
      follows += p[0].supported() && std::abs(x - p[0].value) <= std::max(2.0, 0.0015 * g.width);
    }
  }
  if (count < int(edges.size()) - 2 || maxY - minY < tolerance) return;
  st.edgeAxis[1] = true;
  if (adjacent && follows >= int(edges.size()) - 2) {
    g.found[nearSide] = false;
    st.edgeAxis[0] = true;
  }
}

// Perforations: how well the hole pattern of each sample frame matches the other sample frames
// (mean correlation of the row profiles at their best shift). A splice or a damaged frame as
// reference matches the others worse than an ordinary frame does.
template <class G>
std::vector<double> sampleTypicality(const std::vector<const G*>& raw, const Strip& s) {
  std::vector<double> score(raw.size(), 0.0);
  if (!s.found || raw.size() < 3) return score;
  const int R = s.radius > 0 ? s.radius : 8;
  const int h = raw.front()->height;
  if (s.y0 - R < 0 || s.y1 + R > h) return score;
  std::vector<std::vector<double>> full, inner;
  for (const G* f : raw) {
    full.push_back(rowProfile(*f, s.hole0, s.hole1, s.y0 - R, s.y1 + R));
    inner.push_back(rowProfile(*f, s.hole0, s.hole1, s.y0, s.y1));
  }
  for (size_t j = 0; j < raw.size(); ++j) {
    double sum = 0;
    for (size_t k = 0; k < raw.size(); ++k) {
      if (k == j) continue;
      double q = 0;
      bestShift(full[j], inner[k], R, &q);
      sum += q;
    }
    score[j] = sum / double(raw.size() - 1);
  }
  return score;
}

// Whether the "holes" are really the frame lines. With one hole per frame (Super 8), the lines
// above and below the picture can look like two more holes, and the strip then follows a mix of
// them and the picture. Holes that far apart set the frame's height, so a pair of frame lines
// seen on the sample frames must be a whole number of hole spacings apart.
template <class G>
bool holesAreFrameLines(const std::vector<const G*>& edges, const Setup& st, const bool use[4], int radius) {
  if (edges.empty() || !use[kTop] || !use[kBottom] || st.otherStrip.found || st.strip.pitch <= 0.4 * edges.front()->height) return false;
  Geometry g = st.geometry;
  if (!detectThinFrameEdges(g, edges, use, radius) || g.frameLineWidth[kTop] <= 0 || g.frameLineWidth[kBottom] <= 0) return false;
  const double n = (g.center[kBottom] - g.center[kTop]) / st.strip.pitch;
  FGS_LOG("frame lines %.2f hole spacings apart\n", n);
  return std::abs(n - std::round(n)) > 0.015 * n;
}

template <class G>
Setup setupTrackingFrom(const std::vector<const G*>& raw, const std::vector<const G*>& edges, int track, int side, const bool use[4], int radius, const Setup* keep = nullptr, SearchMode mode = SearchMode::Normal,
                        StripScores<G>* scores = nullptr) {
  // keep: what to follow was already chosen; preserve autoSide so both perforation rows still pair.
  Setup st = keep ? setupTrackingNormal(raw, edges, keep->track, side > kRight ? side : keep->side, use, radius, SearchMode::Normal, scores)
                  : setupTrackingNormal(raw, edges, track, side, use, radius, mode, scores);
  if (mode == SearchMode::PairedOnly && st.track != kTrackPerforations) return st;
  if (keep) st.automatic = keep->automatic;
  addWide(st, raw, radius, scores);
  if (track == kTrackAutomatic && st.track == kTrackEdges && !edges.empty()) {
    const bool weakVertical = !st.trusted[1] || st.cover[1] < 0.75;
    const bool pillarbox = std::isfinite(st.geometry.padPos[kLeft]) && std::isfinite(st.geometry.padPos[kRight]);
    const bool loneVertical = st.reference.edge[kTop].ok() != st.reference.edge[kBottom].ok();
    // Both horizontal edges against a bright surround: on a print with picture
    // beyond each frame line, these can be the far lips of the two lines, which
    // belong to the neighbouring exposures and do not follow this frame.
    const bool brightPair = use[kTop] && use[kBottom] && st.reference.edge[kTop].ok() && st.reference.edge[kBottom].ok() &&
                            st.geometry.bright[kTop] && st.geometry.bright[kBottom];
    if (weakVertical || (loneVertical && use[kTop] && use[kBottom]) || brightPair) {
      Geometry geometry = st.geometry;
      if (detectThinFrameEdges(geometry, edges, use, radius)) {
        bool outerLip = false;
        if (!weakVertical && geometry.frameLineWidth[kTop] > 0 && geometry.frameLineWidth[kBottom] > 0) {
          // A lone transition can be the outside of a line, belonging to
          // the next exposure. Use the two inside lips when both lines
          // are verified. In a pillarboxed transfer keep the line centres
          // to avoid following changes in either shoulder.
          const auto atOuterLip = [&](int s) {
            const double width = geometry.frameLineWidth[s];
            const double outer = geometry.center[s] - 0.5 * inward(s) * width;
            return std::abs(st.reference.edge[s].position - outer) <= std::max(3.0, 0.3 * width);
          };
          outerLip = loneVertical ? atOuterLip(st.reference.edge[kTop].ok() ? kTop : kBottom)
                                  : atOuterLip(kTop) && atOuterLip(kBottom);
          geometry.useFrameLineCenters = pillarbox && outerLip;
        }
        FGS_LOG("thin frame lines: top %.1f/%.1f bottom %.1f/%.1f, outer lips %d\n", geometry.center[kTop], geometry.frameLineWidth[kTop],
                geometry.center[kBottom], geometry.frameLineWidth[kBottom], int(outerLip));
        if (weakVertical || outerLip) {
          const EdgeSet reference = measureEdges(*edges.front(), geometry, use, radius);
          const double cover = edgeCover(edges, geometry, reference, use, radius)[1];
          if (cover >= 0.75) {
            st.geometry = std::move(geometry);
            st.reference = reference;
            st.cover[1] = cover;
            st.trusted[1] = true;
          }
        }
      }
    }

    auto& geometry = st.geometry;
    int pairedSamples = 0;
    const bool nearBorders = geometry.center[kTop] <= 0.06 * geometry.height &&
                             geometry.center[kBottom] >= 0.94 * geometry.height;
    if (nearBorders && st.cover[1] < 1.0 && st.reference.edge[kTop].ok() && st.reference.edge[kBottom].ok()) {
      for (const G* f : edges) pairedSamples += readEdges(*f, geometry, st.reference, use, radius)[1].supported();
    }
    const bool paired = pairedSamples >= 2 && pairedSamples * 2 >= int(edges.size());
    for (int s : {kTop, kBottom}) {
      if (!st.reference.edge[s].ok()) continue;
      const double p = st.reference.edge[s].position;
      const double depth = s == kTop ? p : geometry.height - p;
      const double width = geometry.frameLineWidth[s];
      const double tilt = std::abs(st.reference.edge[s].slope) * (geometry.hi(s) - geometry.lo(s));
      const bool clipped = width > 0 && depth <= width + 3 && tilt > std::max(1.0, 0.0015 * geometry.height);
      if (!clipped && !paired) continue;
      geometry.sectionAnchor[s] = p;
      const double lip = clipped ? geometry.center[s] + 0.5 * inward(s) * width : p;
      addEdgeSections(*edges.front(), geometry, s, lip, clipped);
    }
    geometry.pairedAperture = paired && !geometry.sections[kTop].empty() && !geometry.sections[kBottom].empty();
    if (!geometry.sections[kTop].empty() || !geometry.sections[kBottom].empty())
      st.reference = measureEdges(*edges.front(), geometry, use, radius);
  }
  // Perforations are followed by default. When the frame moves against them, Automatic follows
  // the frame edges on that axis; asked for perforations, the plugin only suggests it.
  const auto moves = frameInsidePerforations(raw, edges, st, use, radius,
                                             track == kTrackAutomatic ? &st.edgesFollowHoles : nullptr);
  for (int a = 0; a < 2; ++a) {
    st.frameMoves[a] = moves[size_t(a)];
    // Keep the holes as the horizontal reference. A single edge beside
    // the picture can belong to a soundtrack or to the scene itself.
    st.edgeAxis[a] = moves[size_t(a)] && track == kTrackAutomatic && a == 1;
  }
  st.slipSides = track == kTrackAutomatic && st.track == kTrackPerforations && !st.edgeAxis[0] &&
                 st.reference.edge[kLeft].ok() && st.reference.edge[kRight].ok() && use[kLeft] && use[kRight];
  // Automatic on perforated film: the frame lines, when found, hold the picture vertically.
  if (track == kTrackAutomatic && st.track == kTrackPerforations && st.strip.found) {
    st.lines = detectFrameLines(edges, raw, st.strip, st.strip.radius > 0 ? st.strip.radius : radius, &st.wideStrip);
    if (!st.lines.found && mode != SearchMode::IgnoreHoles && holesAreFrameLines(edges, st, use, radius)) {
      Setup picture = setupTrackingFrom(raw, edges, track, side, use, radius, nullptr, SearchMode::IgnoreHoles, scores);
      if (picture.track == kTrackEdges && picture.trusted[1] && picture.cover[1] >= 0.75) return picture;
    }
    if (st.lines.found) st.edgeAxis[1] = false;
    else if (!st.edgeAxis[1] && use[kTop] && use[kBottom]) {
      // A thin line can be rejected by the ordinary edge search because it has
      // picture on both sides. Require the two inner lips and confirm their
      // independent motion against the perforations before following them.
      Setup picture = st;
      if (detectThinFrameEdges(picture.geometry, edges, use, radius) &&
          picture.geometry.frameLineWidth[kTop] > 0 && picture.geometry.frameLineWidth[kBottom] > 0) {
        picture.reference = measureEdges(*edges.front(), picture.geometry, use, radius);
        if (frameInsidePerforations(raw, edges, picture, use, radius)[1]) {
          st.geometry = std::move(picture.geometry);
          st.reference = picture.reference;
          st.frameMoves[1] = st.edgeAxis[1] = true;
        }
      }
    }
    if (!st.lines.found) registerAperture(raw, edges, st, use, radius);
    // A very thin perforation sliver beside digital padding can establish
    // vertical phase. Its horizontal match, however, is dominated by the
    // edge of the padding. Require a wider mark on one side for that axis.
    const auto clipped = [&](const Strip& strip, int s) {
      return !strip.found || (std::isfinite(st.geometry.padPos[s]) &&
        strip.hole1 - strip.hole0 < std::max(8, int(0.012 * raw.front()->width)));
    };
    if (clipped(st.strip, st.side) && clipped(st.otherStrip, 1 - st.side)) {
      st.trusted[0] = false;
      st.checkClippedPerforations = st.otherStrip.found && !st.lines.found && !st.edgeAxis[1] &&
        ((use[kTop] && st.reference.edge[kTop].ok()) || (use[kBottom] && st.reference.edge[kBottom].ok()));
    }
  }
  return st;
}

// The sample frames' positions (horizontal, vertical) against the reference frame, NaN where
// unread; the reference itself is at 0.
template <class G>
std::array<std::vector<double>, 2> samplePositions(const std::vector<const G*>& raw, const std::vector<const G*>& edges, const Setup& st, const bool use[4], int radius) {
  std::array<std::vector<double>, 2> p;
  for (size_t k = 0; k < raw.size(); ++k) {
    const auto r = k == 0 ? std::array<Reading, 2>() : st.track == kTrackPerforations ? readStrip(*raw[k], st.strip, radius) : readEdges(*edges[k], st.geometry, st.reference, use, radius);
    for (int a = 0; a < 2; ++a) p[size_t(a)].push_back(k == 0 ? 0.0 : r[size_t(a)].value);
  }
  return p;
}

// `raw` and `edges` are the sample frames, reference first. Everything is measured against the
// reference frame, so it must be an ordinary frame. A splice, a leader frame or a torn frame is
// not: either the other sample frames agree with each other but all sit well away from it (by
// more than 1% of the frame and four times their own spread), or, on perforated film, its hole
// pattern matches the others clearly worse than another sample frame's does. The profiles are
// then taken from the ordinary sample frame nearest the others, and the picture is held where
// the ordinary frames sit; the reference frame itself is corrected like any other.
template <class G>
Setup setupTracking(const std::vector<const G*>& raw, const std::vector<const G*>& edges, int track, int side, const bool use[4], int radius,
                    StripScores<G>* scores = nullptr) {
  Setup st = setupTrackingFrom(raw, edges, track, side, use, radius, nullptr, SearchMode::Normal, scores);
  if (track == kTrackAutomatic && side > kRight && raw.size() >= 2 && raw.size() == edges.size() &&
      (st.track == kTrackEdges || (!st.otherStrip.found && st.strip.pitch > 0.6 * raw.front()->height) ||
       (st.otherStrip.found && !st.lines.found))) {
    // A splice at the reference can hide the holes while the rest of the scan
    // shows both rows. Confirm their spacing on the other samples before using them.
    for (size_t k = 1; k < raw.size(); ++k) {
      std::vector<const G*> r2{raw[k]}, e2{edges[k]};
      for (size_t j = 0; j < raw.size(); ++j) {
        if (j == k) continue;
        r2.push_back(raw[j]); e2.push_back(edges[j]);
      }
      // Do not let an obscured first frame prevent initially finding the strip.
      if (r2.size() > 2) { r2.erase(r2.begin() + 1); e2.erase(e2.begin() + 1); }
      Setup alt = setupTrackingFrom(r2, e2, track, side, use, radius, nullptr, SearchMode::PairedOnly, scores);
      if (alt.track != kTrackPerforations || !alt.otherStrip.found || std::min(alt.cover[0], alt.cover[1]) < 0.75) continue;
      if (st.otherStrip.found && !alt.lines.found) continue;
      alt.profileSample = int(k);
      return alt;
    }
  }
  if (raw.size() < 4 || raw.size() != edges.size()) return st;
  const auto p = samplePositions(raw, edges, st, use, radius);
  const int dims[2] = {raw.front()->width, raw.front()->height};
  double med[2] = {0, 0};
  bool away[2] = {false, false};
  for (int a = 0; a < 2; ++a) {
    std::vector<double> v;
    for (size_t k = 1; k < p[size_t(a)].size(); ++k) if (std::isfinite(p[size_t(a)][k])) v.push_back(p[size_t(a)][k]);
    if (v.size() + 1 < raw.size()) continue;  // every other sample frame must read
    med[a] = median(v);
    std::vector<double> dev;
    for (double x : v) dev.push_back(std::abs(x - med[a]));
    const double spread = median(dev);
    away[a] = std::abs(med[a]) > std::max(0.01 * dims[a], 4 * spread + 2);
    FGS_LOG("sample frames %s: median %.2f spread %.2f%s\n", a ? "vertical" : "horizontal", med[a], spread, away[a] ? " (reference frame away from them)" : "");
  }
  size_t best = 0;
  if (away[0] || away[1]) {
    double bd = 1e300;
    for (size_t k = 1; k < raw.size(); ++k) {
      double d = 0;
      for (int a = 0; a < 2; ++a) if (away[a]) d += std::abs(p[size_t(a)][k] - med[a]);
      if (d < bd) { bd = d; best = k; }
    }
  } else if (st.track == kTrackPerforations) {
    const auto t = sampleTypicality(raw, st.strip);
    size_t b = 0;
    for (size_t k = 1; k < t.size(); ++k) if (t[k] > t[b]) b = k;
    FGS_LOG("hole pattern against the other sample frames:");
    for (double v : t) { (void)v; FGS_LOG(" %.3f", v); }
    FGS_LOG("\n");
    if (b > 0 && t[b] - t[0] >= 0.05) best = b;
  }
  if (best == 0) return st;
  // Exclude the atypical splice/leader frame 0 from the clean sample set so it cannot poison
  // perforation or frame-line detection when profiles are rebuilt from sample `best`.
  std::vector<const G*> r2{raw[best]}, e2{edges[best]};
  for (size_t k = 1; k < raw.size(); ++k) if (k != best) { r2.push_back(raw[k]); e2.push_back(edges[k]); }
  Setup alt = setupTrackingFrom(r2, e2, track, side, use, radius, &st, SearchMode::Normal, scores);
  if (alt.track != st.track || (alt.track == kTrackPerforations && !alt.strip.found)) return st;
  FGS_LOG("reference frame unlike the others: profiles from sample %zu\n", best);
  alt.profileSample = int(best);
  return alt;
}

// A splice can obscure a row of holes for one frame. Only borrow the
// aperture position if both sides tracked the holes on the sample frames
// and still agree in the normal search. Never override conflicting walls.
inline bool missingHoleWall(const Setup& st, const Reading& x) {
  return st.edgesFollowHoles && st.trusted[0] && !st.edgeAxis[0] && !std::isfinite(x.value) && !x.disagree;
}

inline void recoverHoleWall(const Setup& st, Reading& x, const Reading& edges) {
  if (missingHoleWall(st, x) && edges.supported() && !edges.wide &&
      std::abs(edges.a - edges.b) <= std::max(1.0, st.geometry.width * 0.001))
    x = edges;
}

// Perforations, on an axis where the picture moves against the holes (Setup::edgeAxis): the frame
// edges' reading. Two agreeing edges from the normal search stand on their own. Check a single
// edge or a wider match against the holes, then use the nearby picture-to-hole offset for gaps.
inline void followFrameEdges(std::array<Reading, 2>& r, const std::array<Reading, 2>& e, const bool edgeAxis[2], int width, int height) {
  for (size_t a = 0; a < 2; ++a) {
    if (!edgeAxis[a]) continue;
    const double holes = r[a].value, tol = std::max(6.0, 0.012 * (a ? height : width));
    const bool confirmed = e[a].supported() && !e[a].wide;
    if (std::isfinite(e[a].value) && (confirmed || !std::isfinite(holes) || std::abs(e[a].value - holes) <= tol)) {
      r[a] = e[a];
      r[a].fromLines = std::isfinite(holes);
      r[a].holes = holes;
    } else {
      r[a].needsLines = true;
      r[a].holes = holes;
    }
  }
}

// The picture's horizontal position from its two side edges, when both are read by the normal
// search and agree within about a pixel; otherwise NaN. Side edges are often soft, and one of
// them can be a soundtrack line, so a single frame on which they agree proves nothing alone.
inline double agreeingSides(const Reading& e, int width) {
  return e.supported() && !e.wide && std::abs(e.a - e.b) <= std::max(1.0, 0.0005 * width) ? e.value : kNaN;
}

// Perforations, horizontal: a gate slip. When the film jumps sideways in the gate by more than
// `threshold`, the picture can land a little off its usual place against the holes (on one
// print, a 17 px slip moved the picture about 1 px further than the holes). The holes alone
// then leave that change as a jump in the picture. On frames within K after a slip, add the
// change in the picture-to-hole offset (median over K frames each side, from frames whose two
// side edges agree), in full at the slip and less on each frame after it, so the jump becomes a
// drift over K frames. Frames further away keep the holes alone: the plugin sees K frames each
// way, and a change that stayed for good could not be carried further. Clips without such a
// slip, or without agreeing sides around it, are unchanged.
// `win` holds the readings of frames t-2K+1 .. t+K-1; frame t is at index 2K-1.
inline double followSlip(const std::vector<Reading>& win, int K, double threshold) {
  const int c = 2 * K - 1;
  if (int(win.size()) != 3 * K - 1) return 0;
  const auto offset = [&](int i) {
    const Reading& r = win[size_t(i)];
    return std::isfinite(r.value) && std::isfinite(r.sides) ? r.sides - r.value : kNaN;
  };
  double add = 0;
  for (int s = c - K + 1; s <= c; ++s) {
    const double a = win[size_t(s - 1)].value, b = win[size_t(s)].value;
    if (!std::isfinite(a) || !std::isfinite(b) || std::abs(b - a) <= threshold) continue;
    std::vector<double> pre, post;
    for (int j = s - K; j < s; ++j) if (std::isfinite(offset(j))) pre.push_back(offset(j));
    for (int j = s; j < s + K; ++j) if (std::isfinite(offset(j))) post.push_back(offset(j));
    if (pre.size() < 2 || post.size() < 2) continue;
    add += (median(post) - median(pre)) * (1.0 - double(c - s) / K);
  }
  return add;
}

inline double slipThreshold(int width) { return std::max(8.0, 0.004 * width); }

// If both perforation rows are cropped to slivers alongside fixed padding, a splice can
// leave a biased reading from just one row. When the aperture confirms its position, use
// the aperture's reading. Only the normal edge search participates.
inline void checkClippedPerforationReading(Reading& holes, const Reading& edge, int height) {
  const double tol = std::max(1.5, 0.004 * height);
  const auto close = [&](double a, double b) { return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tol; };
  const bool hasHoles = std::isfinite(holes.value);
  if (edge.supported() && (!hasHoles || close(edge.value, holes.value))) {
    holes = edge;
  } else if (hasHoles && edge.disagree) {
    const bool a = close(edge.a, holes.value), b = close(edge.b, holes.value);
    if (a != b) {
      holes.a = holes.value;
      holes.value = a ? edge.a : edge.b;
      holes.b = holes.value;
    }
  } else if (edge.quality >= 0.65 && close(edge.value, holes.value)) {
    holes.a = holes.value;
    holes.value = edge.value;
    holes.b = holes.value;
  } else if (holes.disagree && std::abs(holes.a - holes.b) > 2.0 * tol) {
    // Interpolate a missing reading when neither clipped row can establish the position.
    holes = Reading{};
  }
}

// The vertical reading of a perforated frame with frame lines: the frame lines when both read and
// agree, when both read and disagree (so resolveReading picks the line that agrees with the frames
// around, e.g. at a splice), or when one clear straight line reads; otherwise the holes, marked to
// be moved by the frame lines' offset on the frames around.
inline void useFrameLines(Reading& v, const Reading& lines) {
  const double holes = v.value;
  if (std::isfinite(lines.value) || (lines.disagree && std::isfinite(lines.a) && std::isfinite(lines.b))) {
    v = lines;
    v.fromLines = true;
    v.holes = holes;
    return;
  }
  v.needsLines = true;
  v.holes = holes;
}

// Measure the same points on the film when a tilted or bowed frame line
// shifts sideways. Otherwise that horizontal weave leaks into the vertical reading.
inline FrameLines alignedFrameLines(const Setup& st, const Reading& horizontal) {
  FrameLines fl = st.lines;
  if (st.trusted[0] && horizontal.supported() && fl.hi <= st.geometry.width) {
    const int shift = std::clamp(-int(std::lround(horizontal.value)), -fl.lo, st.geometry.width - fl.hi);
    fl.lo += shift;
    fl.hi += shift;
  }
  return fl;
}

// Search distance for the frame lines when the holes give no position: the normal one, or the wider
// one where the holes could not be read either (both lines must still be found and keep their
// distance, which a picture line cannot fake).
inline int frameLineRadius(const Setup& st, int radius, double holes) {
  return std::max(st.strip.radius > 0 ? st.strip.radius : radius, std::isfinite(holes) ? 0 : st.wideRadius);
}
// The holes' vertical reading near `guess` (a reading, e.g. from a frame line): the holes are
// matched within the strip's own search around that place instead of around the reference. NaN
// when they do not match there. Used where the film slipped by more than the holes can tell
// apart: the frame line says which hole, the holes say exactly where.
template <class G>
double holesNear(const G& g, const Strip& s, double guess) {
  if (!s.found || s.rows.empty() || s.radius <= 0 || !std::isfinite(guess)) return kNaN;
  const int r = s.radius, d0 = int(std::lround(-guess));
  const int a = std::max(s.y0, -d0), b = std::min(s.y1, g.height - d0);
  if (b - a < 4 * r) return kNaN;
  const std::vector<double> ref(s.rows.begin() + (a - s.y0), s.rows.begin() + (b - s.y0) + 2 * r);
  double q = 0;
  const double d = bestShift(ref, rowProfile(g, s.hole0, s.hole1, a + d0, b + d0), r, &q);
  FGS_LOG("  holes near %.1f (rows %d-%d, search %d): %.2f quality %.2f\n", guess, a, b, r, d, q);
  return std::isfinite(d) ? -(d0 + d) : kNaN;
}

// One clear frame line whose partner the film has carried off the scan, or onto its very edge
// where it is cut: with the holes found where the line puts them, it is the whole reading this
// frame has, and stands on its own against the frames around (a jumpy title slips further
// between frames than they can vouch for). The holes give the position when the
// picture and perforations are moving together.
template <class G, class R>
void edgeCutPartner(Reading& r, const G& g, const R& raw, const Setup& st, double holes) {
  if (r.supported() || r.disagree || !std::isfinite(r.value) || r.quality < 0.8 || st.strip.pitch <= 0) return;
  const double margin = st.lines.halfMax + 8;
  const double up = st.lines.center[0] - r.value, down = st.lines.center[1] - r.value;
  if (!(up < margin || down > g.height - 1 - margin)) return;
  double h = std::isfinite(holes) && std::abs(holes - r.value) < 0.25 * st.strip.pitch ? holes : holesNear(raw, st.strip, r.value);
  if (!std::isfinite(h)) h = holesNear(raw, st.wideStrip, r.value);
  FGS_LOG("  edge-cut frame line %.1f, holes there %.1f\n", r.value, h);
  if (std::isfinite(h) && std::abs(h - r.value) > 0.25 * st.strip.pitch) return;
  // Holes that do not match at all (a damaged frame, a splice, shrinkage that changes their
  // spacing) leave the line alone: kept only when its partner is wholly off the scan.
  if (!std::isfinite(h) && !(up < 0 || down > g.height - 1)) return;
  const double v = std::isfinite(h) && !st.frameMoves[1] ? h : r.value, q = r.quality;
  r = Reading{};
  r.value = v; r.a = v; r.b = v; r.quality = q;
}
// The frame lines near where the holes put them; failing that (the holes misread, as on the
// frames of a splice), anywhere within the wider search. `g` is the frame on the perceptual
// scale, `raw` as sent (what the holes are compared on).
template <class G, class R>
Reading readLinesNearHoles(const G& g, const R& raw, const Setup& st, const FrameLines& fl, int radius, double holes) {
  if (st.frameMoves[1] && fl.choice == 0) {
    const Reading picture = readFrameLines(g, fl, radius, kNaN);
    if (picture.supported()) return picture;
  }
  Reading l = readFrameLines(g, fl, frameLineRadius(st, radius, holes), holes);
  edgeCutPartner(l, g, raw, st, holes);
  const bool checkHoleOffset = fl.choice == 0 && !fl.dark && std::isfinite(holes) && st.strip.pitch > 0;
  if (checkHoleOffset) {
    // Frame-line candidates that shift far from a readable perforation must
    // resolve a whole-hole ambiguity, otherwise they are competing image lines.
    const auto consistent = [&](double value) {
      const double d = value - holes;
      return std::isfinite(d) && std::abs(std::remainder(d, st.strip.pitch)) <=
             std::max(5.0, 0.008 * fl.separation());
    };
    auto reject = [&](Reading& line) {
      if (consistent(line.value)) return;
      if (line.disagree) {
        const bool a = consistent(line.a), b = consistent(line.b);
        if (a || b) {
          line.value = a ? line.a : line.b;
          line.a = line.b = kNaN;
          line.disagree = false;
          return;
        }
      }
      line = Reading{};
    };
    reject(l);
    if (std::isfinite(l.value)) return l;
    Reading u = readFrameLines(g, fl, frameLineRadius(st, radius, kNaN), kNaN);
    edgeCutPartner(u, g, raw, st, holes);
    reject(u);
    if (std::isfinite(u.value)) return u;
  }
  if (l.supported()) return l;
  if (std::isfinite(holes) && !checkHoleOffset) {
    Reading u = readFrameLines(g, fl, frameLineRadius(st, radius, kNaN), kNaN);
    edgeCutPartner(u, g, raw, st, holes);
    if (u.supported()) return u;
    if (std::isfinite(l.value)) return l;
    if (std::isfinite(u.value) || (u.disagree && std::isfinite(u.a) && std::isfinite(u.b))) return u;
  }
  if (std::isfinite(l.value) || l.disagree) return l;
  // No frame line read at all: the film slipped further than the holes can tell (more than half
  // the distance between them, as on a jumpy title), so the holes read the next hole. The two
  // frame lines, both found at their own distance apart, still place the frame; one line alone
  // only when the other is off the scan. Where the holes read, they must sit a whole number of
  // holes away from the frame lines.
  Reading use = readFrameLines(g, fl, int(0.45 * fl.separation()), kNaN);
  edgeCutPartner(use, g, raw, st, holes);
  FGS_LOG("far frame lines: %.1f (%.1f %.1f) quality %.2f holes %.1f\n", use.value, use.a, use.b, use.quality, holes);
  if (!use.supported()) return l;
  if (std::isfinite(holes) && st.strip.pitch > 0) {
    const double off = (use.value - holes) / st.strip.pitch;
    if (std::abs(off - std::round(off)) * st.strip.pitch > std::max(6.0, 0.03 * st.strip.pitch)) return l;
  }
  return use;
}
// Rows a frame line can be read from on any frame (for hosts that fetch parts of the picture).
inline void frameLineRows(const Setup& st, int radius, int k, int& y0, int& y1) {
  const FrameLines& fl = st.lines;
  const int reach = std::max(st.strip.radius > 0 ? st.strip.radius : radius, st.wideRadius) + int(0.03 * fl.separation()) + std::max(4, int(0.004 * st.geometry.width)) + fl.halfMax + 8;
  y0 = int(fl.center[k]) - reach;
  y1 = int(fl.center[k]) + reach + 1;
}

// Sets up custom-region tracking from 1 or 2 user-placed regions on the reference frame, plus
// automatic frame edges as fallback for any axis a 1-D custom region does not measure.
template <class G>
Setup setupCustomTracking(const std::vector<const G*>& edges, const RegionSpec specs[2], const bool use[4], int radius) {
  Setup st;
  st.track = kTrackCustom;
  if (edges.empty()) return st;
  st.geometry = detectGeometry(edges, radius);
  st.reference = measureEdges(*edges.front(), st.geometry, use, radius);
  const auto t = edgeTrust(edges, st.geometry, st.reference, use, radius);
  st.trusted[0] = t[0]; st.trusted[1] = t[1];
  for (int k = 0; k < 2; ++k) st.regions[k] = detectCustomRegion(*edges.front(), specs[k]);
  // Any axis covered by at least one user-placed region is always trusted.
  for (int k = 0; k < 2; ++k) {
    if (!st.regions[k].found) continue;
    if (st.regions[k].mode == 1 || st.regions[k].mode == 3) { st.trusted[0] = true; st.cover[0] = 1.0; }
    if (st.regions[k].mode == 1 || st.regions[k].mode == 2) { st.trusted[1] = true; st.cover[1] = 1.0; }
  }
  const int wide = wideSearch(radius, edges.front()->width);
  if (wide > radius + 2) st.wideRadius = wide;
  return st;
}

// The renderer rotates around the image centre. Custom tracking measures the
// shift at the marks, which can both be on one side of the picture. Express
// that same inverse map at the image centre using the angle actually applied.
inline double appliedShift(const Setup& st, int axis, double value, double strength, double theta) {
  if (!std::isfinite(value)) return 0;
  const double shift = value * strength;
  if (st.track != kTrackCustom || std::abs(theta) <= 1e-6 ||
      !st.regions[0].found || !st.regions[1].found) return shift;
  double x = 0, y = 0;
  int count = 0;
  for (const auto& reg : st.regions) {
    if (reg.mode != 1 && reg.mode != (axis == 0 ? 3 : 2)) continue;
    x += reg.cx;
    y += reg.cy;
    ++count;
  }
  if (!count) return shift;  // This axis follows automatic frame edges.
  // Region centres are measured from the outer pixel boundary.
  const double rx = 0.5 * st.geometry.width - x / count;
  const double ry = 0.5 * st.geometry.height - y / count;
  const double c = 1 - std::cos(theta), s = std::sin(theta);
  return shift + (axis == 0 ? c * rx - s * ry : c * ry + s * rx);
}

// Measures 1 or 2 user-placed custom regions on `edge` (perceptual scale). When both regions
// measure the same axis, their midpoint is averaged so aperture-size changes hold the frame centre.
// Any axis not covered by the custom region(s) falls back to automatic frame edges if present.
template <class G>
std::array<Reading, 2> readCustomRegions(const G& edge, const Setup& st, const bool use[4], int radius) {
  std::array<Reading, 2> r;
  RegionMatch m[2];
  bool hasX[2] = {false, false}, hasY[2] = {false, false};
  for (int k = 0; k < 2; ++k) {
    if (!st.regions[k].found) continue;
    m[k] = measureCustomRegion(edge, st.regions[k], radius);
    hasX[k] = std::isfinite(m[k].dx);
    hasY[k] = std::isfinite(m[k].dy);
  }
  bool regionCovers[2] = {false, false};
  for (int k = 0; k < 2; ++k) {
    if (!st.regions[k].found) continue;
    regionCovers[0] |= (st.regions[k].mode == 1 || st.regions[k].mode == 3);
    regionCovers[1] |= (st.regions[k].mode == 1 || st.regions[k].mode == 2);
  }
  if (hasX[0] && hasX[1]) {
    r[0].value = 0.5 * (m[0].dx + m[1].dx);
    r[0].a = m[0].dx; r[0].b = m[1].dx;
    r[0].quality = std::min(m[0].quality, m[1].quality);
  } else if (hasX[0] || hasX[1]) {
    const int k = hasX[0] ? 0 : 1;
    r[0].value = m[k].dx; r[0].quality = m[k].quality;
  }
  if (hasY[0] && hasY[1]) {
    r[1].value = 0.5 * (m[0].dy + m[1].dy);
    r[1].a = m[0].dy; r[1].b = m[1].dy;
    r[1].quality = std::min(m[0].quality, m[1].quality);
  } else if (hasY[0] || hasY[1]) {
    const int k = hasY[0] ? 0 : 1;
    r[1].value = m[k].dy; r[1].quality = m[k].quality;
  }
  // Rotation from 2 active custom regions.
  if (st.regions[0].found && st.regions[1].found) {
    const double px = st.regions[1].cx - st.regions[0].cx;
    const double py = st.regions[1].cy - st.regions[0].cy;
    const double sep2 = px * px + py * py;
    if (hasX[0] && hasX[1] && hasY[0] && hasY[1] && sep2 >= 0.04 * edge.width * edge.width) {
      const double dmx = (-m[1].dx) - (-m[0].dx), dmy = (-m[1].dy) - (-m[0].dy);
      const double ang = -(px * dmy - py * dmx) / sep2;
      if (std::abs(ang) <= 0.05) r[0].angle = ang;
    } else if (hasY[0] && hasY[1] && std::abs(px) >= 0.2 * edge.width) {
      const double ang = (m[1].dy - m[0].dy) / px;
      if (std::abs(ang) <= 0.05) r[0].angle = ang;
    } else if (hasX[0] && hasX[1] && std::abs(py) >= 0.2 * edge.height) {
      const double ang = -(m[1].dx - m[0].dx) / py;
      if (std::abs(ang) <= 0.05) r[0].angle = ang;
    }
  }
  // Fallback to automatic frame edges on any axis not assigned to a custom region.
  if (!regionCovers[0] || !regionCovers[1]) {
    const auto e = readEdges(edge, st.geometry, st.reference, use, radius);
    const double angle = r[0].angle;
    for (int a = 0; a < 2; ++a) if (!regionCovers[a]) r[size_t(a)] = e[size_t(a)];
    if (std::isfinite(angle)) r[0].angle = angle;
  }
  return r;
}

// One frame read the way the plugin does: the normal search, then the wider one on any axis it
// could not read. `raw` is the frame as sent, `edge` on the perceptual scale.
template <class G>
std::array<Reading, 2> readFrame(const G& raw, const G& edge, const Setup& st, const bool use[4], int radius) {
  if (st.track == kTrackCustom) {
    auto r = readCustomRegions(edge, st, use, radius);
    if (st.wideRadius > 0 && wantsWide(r, false))
      takeWide(r, readCustomRegions(edge, st, use, st.wideRadius), false);
    return r;
  }
  const bool perf = st.track == kTrackPerforations;
  auto r = perf ? readStrips(raw, st.strip, st.otherStrip, radius) : readEdges(edge, st.geometry, st.reference, use, radius);
  if (st.wideRadius > 0 && wantsWide(r, perf))
    takeWide(r, perf ? readStrips(raw, st.wideStrip, st.otherWideStrip, st.wideRadius) : readEdges(edge, st.geometry, st.reference, use, st.wideRadius), perf);
  if (perf && (st.edgeAxis[0] || st.edgeAxis[1] || missingHoleWall(st, r[0]))) {
    auto e = readEdges(edge, st.geometry, st.reference, use, radius);
    recoverHoleWall(st, r[0], e[0]);
    const int wide = wideSearch(radius, edge.width);
    if (wide > radius + 2 && wantsWide(e)) takeWide(e, readEdges(edge, st.geometry, st.reference, use, wide));
    followFrameEdges(r, e, st.edgeAxis, edge.width, edge.height);
  }
  if (perf && st.slipSides) r[0].sides = agreeingSides(readEdges(edge, st.geometry, st.reference, use, radius)[0], edge.width);
  if (st.checkClippedPerforations && !r[1].pairedPerforations)
    checkClippedPerforationReading(r[1], readEdges(edge, st.geometry, st.reference, use, radius)[1], edge.height);
  if (perf && st.lines.found) {
    const auto fl = alignedFrameLines(st, r[0]);
    useFrameLines(r[1], readLinesNearHoles(edge, raw, st, fl, radius, r[1].value));
  }
  return r;
}

// Correct Frame Size. The height of the frame between the two followed horizontal edges: the top
// and bottom frame edges, or the two frame lines on perforated film. NaN when one edge is followed.
inline double pairedHeight(const Setup& st) {
  if (st.track == kTrackEdges && st.reference.edge[kTop].ok() && st.reference.edge[kBottom].ok())
    return st.reference.edge[kBottom].position - st.reference.edge[kTop].position;
  if (st.track == kTrackPerforations && st.lines.found && st.lines.choice == 0) return st.lines.separation();
  return kNaN;
}
// The middle of that pair on the reference frame, the row the frame is scaled about.
inline double pairedMiddle(const Setup& st) {
  if (st.track == kTrackEdges) return 0.5 * (st.reference.edge[kTop].position + st.reference.edge[kBottom].position);
  return 0.5 * (st.lines.center[0] + st.lines.center[1]);
}
// A frame's height against the reference frame's, from the two estimates of its vertical reading.
// NaN unless both edges were read and differ by no more than two frame lines followed by their
// middle may: a misread line (a splice, a flake in the border) fakes a large change of height.
inline double heightRatio(const Setup& st, const Reading& r, int height) {
  const double h = pairedHeight(st);
  if (!std::isfinite(h) || !r.inRange || !std::isfinite(r.a) || !std::isfinite(r.b)) return kNaN;
  if (std::abs(r.a - r.b) > 0.012 * height) return kNaN;
  return 1 + (r.a - r.b) / h;
}
// Setup::typicalHeight from the sample frames, so frames are brought to the height the shot mostly
// has rather than the reference frame's, and the picture keeps its size on average.
template <class G>
void measureTypicalHeight(Setup& st, const std::vector<const G*>& raw, const std::vector<const G*>& edges, const bool use[4], int radius) {
  st.typicalHeight = kNaN;
  if (!std::isfinite(pairedHeight(st)) || raw.size() != edges.size()) return;
  std::vector<double> ratios;
  for (size_t i = 0; i < raw.size(); ++i) {
    const Reading r = readFrame(*raw[i], *edges[i], st, use, radius)[1];
    const double q = std::isfinite(r.value) ? heightRatio(st, r, raw[i]->height) : kNaN;
    if (std::isfinite(q)) ratios.push_back(q);
  }
  if (!ratios.empty()) st.typicalHeight = median(ratios);
}
// Source rows per output row for frame `t` (Correct Frame Size): its own height when its vertical
// reading is followed as measured (`own`), else the median of the frames around read with both
// edges, else 1. `reading(when)` is a frame's vertical reading, outsideClip() beyond the clip.
// At most 2% either way: film shrinks or warps by less.
template <class ReadingAt>
double frameSizeScale(const Setup& st, ReadingAt reading, long t, int K, bool own, int height) {
  if (!std::isfinite(st.typicalHeight)) return 1;
  double q = own ? heightRatio(st, reading(t), height) : kNaN;
  if (!std::isfinite(q)) {
    std::vector<double> around;
    for (int j = -K; j <= K; ++j) {
      if (!j) continue;
      const Reading r = reading(t + j);
      const double v = std::isfinite(r.value) ? heightRatio(st, r, height) : kNaN;
      if (std::isfinite(v)) around.push_back(v);
    }
    if (around.empty()) return 1;
    q = median(around);
  }
  return std::max(0.98, std::min(1.02, q / st.typicalHeight));
}

// The sample frames for an automatic reference: the middle of the clip first, where a splice is
// least likely, then frames around it. Frames stay close to the middle (the same shot, even when
// a host's clip range covers a whole reel) and spread out evenly on a short clip.
inline std::vector<long> automaticSampleTimes(long first, long last) {
  const long middle = first + (last - first) / 2, reach = std::min(48L, (last - first) / 2);
  std::vector<long> t{middle};
  for (double f : {-0.25, 0.25, -0.625, 0.625, -1.0, 1.0}) {
    const long s = middle + std::lround(f * double(reach));
    if (s >= first && s <= last && std::find(t.begin(), t.end(), s) == t.end()) t.push_back(s);
  }
  return t;
}

// Never infer a soft aperture from a single line in the picture. Require
// at least three sides with the same uniform surround, a stable size,
// and consistent motion on the two opposite sides across the samples.
// An axis is only newly trusted when the samples show it moving.
template <class G>
void considerBroadAperture(Setup& chosen, const std::vector<const G*>& edges, const bool use[4], int radius) {
  if (edges.size() < 4 || chosen.track != kTrackEdges || radius < 20) return;
  const auto& image = *edges[size_t(chosen.profileSample)];
  Geometry geo;
  geo.width = image.width; geo.height = image.height;
  if (std::min(geo.width, geo.height) < 640) return;
  double low = kNaN, high = kNaN;
  int sides = 0;
  bool checkMotion[4] = {};
  // Confirmed lines between exposures above and below the picture already hold
  // the vertical axis. The soft search can still find the two side edges.
  const auto& lines = chosen.geometry.frameLineWidth;
  const bool linePair = lines[kTop] > 0 && lines[kBottom] > 0 && lines[kLeft] <= 0 && lines[kRight] <= 0;
  for (int s = 0; s < 4; ++s) {
    if (!use[s] || (lines[s] > 0 && !linePair)) return;
    if (linePair && !vertical(s)) continue;
    double base = 0.;
    const Edge e = broadEdge(image, geo, s, radius, &base);
    // Soft, clean film base can look like digital padding when inspected
    // over a few pixels. Only reconsider the same transition, and only
    // when it moves consistently with the rest of the aperture.
    if (std::isfinite(chosen.geometry.padPos[s])) {
      if (!e.ok() || std::abs(e.position - chosen.geometry.padPos[s]) > 6.) return;
      checkMotion[s] = true;
    }
    if (!e.ok()) continue;
    low = sides ? std::min(low, base) : base;
    high = sides ? std::max(high, base) : base;
    ++sides;
    geo.found[s] = geo.broad[s] = true;
    geo.center[s] = e.position;
  }
  if (sides < (linePair ? 2 : 3) || high - low > 0.045) return;
  // A side the soft search misses can still hold a sharp edge that the normal search
  // confirmed on every sample, such as the dark line between the picture and the
  // perforations. Keep it, so one axis isn't left to a single edge.
  for (int s = 0; s < 4; ++s) {
    const Geometry& old = chosen.geometry;
    if (geo.found[s] || !use[s] || !old.found[s] || old.broad[s] || old.margin[s] || std::isfinite(old.padPos[s])) continue;
    geo.found[s] = true;
    geo.bright[s] = old.bright[s];
    geo.center[s] = old.center[s];
    geo.frameLineWidth[s] = old.frameLineWidth[s];
  }
  geo.useFrameLineCenters = linePair && chosen.geometry.useFrameLineCenters;
  const EdgeSet ref = measureEdges(image, geo, use, radius);
  int count = 0;
  double minShift[4] = {}, maxShift[4] = {};
  int moved[4] = {};
  // An axis the normal search could not trust is only taken from the soft edges when the
  // picture moves on it across the samples. Otherwise soft-edge noise would be followed on an
  // axis that holds still.
  double axisLow[2] = {}, axisHigh[2] = {};
  int axisMoved[2] = {};
  for (const auto* f : edges) {
    EdgeSet measured;
    const auto r = readEdges(*f, geo, ref, use, radius, &measured);
    if (!std::isfinite(r[0].value) || !std::isfinite(r[1].value)) continue;
    if (!r[0].supported() && !r[1].supported()) continue;
    ++count;
    for (int a = 0; a < 2; ++a) {
      axisLow[a] = std::min(axisLow[a], r[a].value);
      axisHigh[a] = std::max(axisHigh[a], r[a].value);
      axisMoved[a] += std::abs(r[a].value) >= 1.5;
    }
    for (int s = 0; s < 4; ++s) {
      if (!checkMotion[s]) continue;
      const auto& e = measured.edge[s];
      if (!e.ok() || e.cover < 0.5 || !ref.edge[s].ok()) return;
      const double shift = ref.edge[s].position - e.position;
      if (std::abs(shift - r[s / 2].value) > 1.) return;
      minShift[s] = std::min(minShift[s], shift);
      maxShift[s] = std::max(maxShift[s], shift);
      moved[s] += std::abs(shift) >= 1.5;
    }
  }
  if (count < int(edges.size()) - 1) return;
  for (int s = 0; s < 4; ++s)
    if (checkMotion[s] && (moved[s] < 2 || maxShift[s] - minShift[s] < 3.)) return;
  bool trust[2];
  for (int a : {0,1}) trust[a] = chosen.trusted[a] || (axisMoved[a] >= 2 && axisHigh[a] - axisLow[a] >= 3.);
  if (!trust[0] && !trust[1]) return;
  chosen.geometry = std::move(geo);
  chosen.reference = ref;
  for (int a : {0,1}) {
    chosen.cover[a] = trust[a] ? double(count)/double(edges.size()) : 0.;
    chosen.trusted[a] = trust[a];
  }
}

// For a scan cropped through both sides, only try the narrow margins
// after confirming a frame at the top and bottom. Require a moving edge
// on every setup sample. A static crop boundary is not a film reference.
template <class G>
void considerMargins(Setup& st, const std::vector<const G*>& frames, const bool use[4], int radius) {
  auto& geo = st.geometry;
  if (st.track != kTrackEdges || st.trusted[0] || !st.trusted[1] || (geo.found[kLeft] && geo.found[kRight]) ||
      !geo.found[kTop] || !geo.found[kBottom] || !use[kTop] || !use[kBottom] ||
      !(geo.center[kTop] <= 0.07 * geo.height && geo.center[kBottom] >= 0.93 * geo.height)) return;
  // A narrow edge may survive the reference line fit but disappear on
  // other samples. In that case only recheck that same boundary.
  const bool retry = geo.found[kLeft] || geo.found[kRight];
  for (int side : {kLeft, kRight}) {
    if (!use[side] || std::isfinite(geo.padPos[side])) continue;
    if (retry && (!geo.found[side] || geo.bright[side])) continue;
    const Edge ref = marginEdge(*frames[size_t(st.profileSample)], geo, side, radius);
    if (!ref.ok() || (retry && std::abs(ref.position - geo.center[side]) > 2.)) continue;
    double low = ref.position, high = ref.position;
    bool valid = true;
    for (auto* frame : frames) {
      const Edge e = marginEdge(*frame, geo, side, radius);
      if (!e.ok() || e.strength < 0.4 * ref.strength || (retry && e.cover < 0.6)) { valid = false; break; }
      low = std::min(low, e.position);
      high = std::max(high, e.position);
    }
    if (!valid || high - low < std::max(3., geo.width * 0.002)) continue;
    geo.found[side] = geo.margin[side] = true;
    geo.center[side] = ref.position;
    st.reference.edge[side] = ref;
    st.trusted[0] = true;
    st.cover[0] = 1.;
  }
}

// Trust a pair of dark margins only if the usual edge fit identified
// both picture boundaries and all the samples show both outer walls.
template <class G>
void considerSideBands(Setup& st, const std::vector<const G*>& frames, const bool use[4], int radius) {
  const auto& g = st.geometry;
  if (st.track != kTrackEdges || !st.trusted[0] || !st.trusted[1] ||
      !g.found[kTop] || !g.found[kBottom] || frames.size() < 3) return;
  Geometry trial = g;
  for (int side : {kLeft, kRight}) {
    const double d = side == kLeft ? g.center[side] : g.width - g.center[side];
    if (!use[side] || !g.found[side] || g.bright[side] || g.broad[side] || g.margin[side] ||
        g.frameLineWidth[side] || std::isfinite(g.padPos[side]) || d < .025*g.width || d > .15*g.width) return;
    const G& ref = *frames[size_t(st.profileSample)];
    trial.band[side] = sideBand(ref, g, side, radius);
    if (!trial.band[side].outer.ok()) return;
    const auto matched = sideBand(ref, trial, side, radius);
    if (!matched.inner.ok() || std::abs(matched.inner.position - trial.band[side].inner.position) > 1) return;
    trial.band[side] = matched;
    double low = matched.outer.position, high = low;
    for (auto* frame : frames) {
      const auto b = sideBand(*frame, trial, side, radius);
      if (!b.inner.ok()) return;
      low = std::min(low, b.outer.position);
      high = std::max(high, b.outer.position);
    }
    if (high - low < 1.) return;
  }
  for (int side : {kLeft, kRight}) st.geometry.band[side] = trial.band[side];
}

// Two large holes cut by the same border are more distinctive than a
// row-profile match. Require matching geometry and pitch on every sample
// before bypassing the general search. A splice or a weak sample goes
// through the regular multi-reference selection.
template <class G>
Setup croppedSetup(const std::vector<const G*>& raw, const std::vector<const G*>& edges, int side, int radius,
                   bool useSides = false) {
  Setup st;
  const int w = raw.front()->width, h = raw.front()->height;
  Strip& strip = st.strip;
  strip.pair = croppedHoles(*raw.front(), side);
  if (!strip.pair[0].width) return {};
  strip.cropped = true;
  strip.side = side;
  strip.found = true;
  strip.x0 = strip.hole0 = side == kLeft ? 0 : w - w/4;
  strip.x1 = strip.hole1 = side == kLeft ? w/4 : w;
  strip.y1 = h;
  strip.radius = radius;
  const auto& top = strip.pair[0];
  const auto& bottom = strip.pair[1];
  strip.pitch = int(std::lround(bottom.y - top.y + std::max(top.height, bottom.height)));
  for (size_t i = 1; i < raw.size(); ++i) {
    const auto r = readStrip(*raw[i], strip, radius);
    if (!r[0].supported() || !r[1].supported()) return {};
  }
  st.geometry.width = w;
  st.geometry.height = h;
  st.track = kTrackPerforations;
  st.side = side;
  st.automatic = true;
  st.lines = detectFrameLines(edges, raw, strip, radius);
  if (useSides && st.lines.found && st.lines.dark) {
    strip.gate = croppedGate(*raw.front(), side, strip.pair);
    for (size_t i = 1; strip.gate.found() && i < raw.size(); ++i) {
      const auto pair = croppedHoles(*raw[i], side);
      const auto gate = croppedGate(*raw[i], side, pair);
      if (!std::isfinite(croppedShift(strip, gate, w, top.x - pair[0].x, bottom.x - pair[1].x)))
        strip.gate = {};
    }
  }
  for (int a : {0, 1}) { st.trusted[a] = true; st.cover[a] = 1.; }
  return st;
}

// The setup for an automatic reference. Any single frame can mislead: at a splice, or where a
// line in the picture (a door frame, a railing) looks like a frame edge. So the film is set up
// from each sample frame in turn, and all the sample frames are read with each setup. The best
// one follows what most setups follow (perforations or frame edges), reads the most frames and
// measures the same movement as the other setups do. The first
// sample (the middle of the clip) is kept unless another is clearly better.
// Setup::profileSample is the sample frame whose position is held.
template <class G>
Setup setupAutomatic(const std::vector<const G*>& raw, const std::vector<const G*>& edges, int track, int side, const bool use[4], int radius) {
  const size_t n = raw.size();
  if (n < 4 || edges.size() != n) return setupTracking(raw, edges, track, side, use, radius);
  if (track == kTrackAutomatic && side > kRight) {
    for (int s : {kLeft, kRight}) {
      Setup st = croppedSetup(raw, edges, s, radius, use[kLeft] && use[kRight]);
      if (st.strip.found) return st;
    }
  }
  StripScores<G> scores(raw);
  struct Trial { Setup setup; std::vector<std::array<double, 2>> at; double cover[2] = {0, 0}, score = 0; };
  const auto run = [&](size_t c) {
    std::vector<const G*> r{raw[c]}, e{edges[c]};
    std::vector<size_t> order{c};
    for (size_t k = 0; k < n; ++k) if (k != c) { r.push_back(raw[k]); e.push_back(edges[k]); order.push_back(k); }
    Trial t;
    t.setup = setupTracking(r, e, track, side, use, radius, &scores);
    t.setup.profileSample = int(order[size_t(t.setup.profileSample)]);
    for (size_t k = 0; k < n; ++k) {
      const auto m = readFrame(*raw[k], *edges[k], t.setup, use, radius);
      std::array<double, 2> v{kNaN, kNaN};
      for (size_t a = 0; a < 2; ++a)
        if (t.setup.trusted[a] && !m[a].disagree && std::isfinite(m[a].value)) { v[a] = m[a].value; t.cover[a] += 1.0 / double(n); }
      t.at.push_back(v);
    }
    return t;
  };
  std::vector<std::future<Trial>> jobs;
  for (size_t c = 0; c < n; ++c) jobs.push_back(std::async(std::launch::async, run, c));
  std::vector<Trial> trials;
  for (auto& j : jobs) trials.push_back(j.get());
  // Two setups agree on an axis (1) when their positions differ by a constant; -1 when they
  // don't, 0 when too few frames read with both to tell.
  const auto agree = [&](const Trial& x, const Trial& y, size_t a) {
    std::vector<double> d;
    for (size_t k = 0; k < n; ++k) if (std::isfinite(x.at[k][a]) && std::isfinite(y.at[k][a])) d.push_back(x.at[k][a] - y.at[k][a]);
    if (d.size() * 2 <= n) return 0;
    const double m = median(d);
    for (double& v : d) v = std::abs(v - m);
    std::sort(d.begin(), d.end());
    return d[(d.size() - 1) * 4 / 5] <= std::max(1.0, 0.0012 * raw.front()->width) ? 1 : -1;
  };
  // Where the picture moves against the holes, some sample frames show it and others don't. Two
  // that do are enough to prefer holding the picture.
  const auto holdsPicture = [](const Trial& t) { return t.setup.edgeAxis[1] || t.setup.lines.found; };
  size_t followHoles = 0, holdPicture = 0;
  for (const Trial& t : trials) {
    followHoles += t.setup.track == kTrackPerforations;
    holdPicture += t.setup.track == kTrackPerforations && holdsPicture(t);
  }
  size_t best = 0;
  for (size_t c = 0; c < n; ++c) {
    Trial& t = trials[c];
    if ((t.setup.track == kTrackPerforations ? followHoles : n - followHoles) * 2 < n) { t.score = -1; continue; }
    for (size_t a = 0; a < 2; ++a) {
      double votes = 0;
      size_t yes = 1;
      for (size_t o = 0; o < n; ++o) {
        if (o == c) continue;
        const int v = agree(t, trials[o], a);
        votes += v;
        yes += v > 0;
      }
      // Movement that only a few setups see is more likely a line in the picture than the film.
      t.score += t.cover[a] * (yes * 2 >= n ? 0.5 + 0.5 * votes / double(n - 1) : 0.0);
    }
    if (t.setup.track == kTrackPerforations && holdPicture >= 2 && holdsPicture(t)) t.score += 0.2;
    // Two opposite frame edges confirm each other, and hold the frame by its middle when its
    // height varies (one edge alone puts the whole change on the other). Between setups that
    // otherwise score alike, prefer one that found both.
    if (t.setup.track == kTrackEdges && t.setup.trusted[1] && use[kTop] && use[kBottom] &&
        t.setup.reference.edge[kTop].ok() && t.setup.reference.edge[kBottom].ok()) t.score += 0.15;
    FGS_LOG("trial sample %zu: track %d side %d, cover %.2f %.2f trusted %d%d, score %.3f\n", c, t.setup.track, t.setup.side, t.cover[0], t.cover[1], t.setup.trusted[0], t.setup.trusted[1], t.score);
    if (t.score > trials[best].score + (best == 0 ? 0.1 : 0.0)) best = c;
  }
  // If neither axis has a reliable edge, an outer film boundary may have
  // hidden a whole row of perforations from the normal aperture search.
  // Require a matching pitch on the opposite margin and stable dimensions
  // across the sample frames before looking inward past that boundary.
  Setup& chosen = trials[best].setup;
  if (track == kTrackAutomatic && side > kRight && chosen.track == kTrackEdges &&
      !chosen.trusted[0] && !chosen.trusted[1] && !blackBars(raw)) {
    const int w = raw.front()->width, h = raw.front()->height;
    for (int s : {kLeft, kRight}) {
      Strip strip;
      strip.pair = largeHoles(*raw[best], s);
      if (!strip.pair[0].width) continue;
      const double pitch = strip.pair[1].y - strip.pair[0].y;
      Geometry outer = chosen.geometry;
      outer.found[1-s] = false;
      const Strip opposite = detectStripSafe(raw, outer, 1-s, radius);
      if (!opposite.found || std::abs(opposite.pitch - pitch) > 0.05*pitch) continue;
      strip.found = true;
      strip.side = s;
      strip.radius = wideSearch(radius, w);
      strip.pitch = int(std::lround(pitch));
      strip.x0 = strip.hole0 = s == kLeft ? 0 : w - w/4;
      strip.x1 = strip.hole1 = s == kLeft ? w/4 : w;
      strip.y1 = h;
      const auto coverage = stripCover(raw, strip, radius);
      if (std::min(coverage[0],coverage[1]) < 0.8) continue;
      chosen.track = kTrackPerforations;
      chosen.profileSample = int(best);
      chosen.strip = std::move(strip);
      chosen.side = s;
      chosen.wideRadius = 0;
      for (int a : {0,1}) { chosen.trusted[a] = true; chosen.cover[a] = coverage[a]; }
      break;
    }
  }
  if (track == kTrackAutomatic) {
    considerBroadAperture(chosen, edges, use, radius);
    considerMargins(chosen, edges, use, radius);
    considerSideBands(chosen, edges, use, radius);
  }
  return std::move(trials[best].setup);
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
