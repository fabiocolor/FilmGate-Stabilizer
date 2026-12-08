// Headless FilmGate Stabilizer: the plugin's render path (GateLockOFX.cpp) without an OFX host.
//
// The measurements and the resampling are the plugin's own code (fgs_live.h, gatelock_core.h,
// gatelock_similarity.h). This file repeats only the plugin's glue around them: which frames are
// read, how a frame's luma is taken, how each reading is decided from the frames around it, gap
// filling, strength and axes, and the CPU shift. Each function names the plugin function it
// mirrors; keep them in step. ofx/tests/parity_host.cpp renders the same frames through the built
// plugin binary and the parity check compares the two outputs bit for bit.
#pragma once
#include "fgs_live.h"
#include "gatelock_core.h"
#include "gatelock_similarity.h"
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fgsh {

// Plugin parameters, with the plugin's names, defaults and ranges (defineParams).
struct Params {
  int track = 0;        // "track": 0 Frame Edges, 1 Perforations
  int perfSide = 0;     // "perf_side": 0 Left, 1 Right
  int axes = 0;         // "axes": 0 Horizontal and Vertical, 1 Horizontal Only, 2 Vertical Only
  double search = 2.5;  // "search": Search Range (%), 0.1-15
  long reference = 0;   // "reference": Reference Frame; outside the clip means the first frame
  bool hasReference = false;
  bool edge[4] = {true, true, true, true};  // "edge_left", "edge_right", "edge_top", "edge_bottom"
  double strength = 1;  // "strength": 0-1
  int fillGaps = 3;     // "fill_gaps": 0-12
  bool opaqueBorder = true;  // "opaque_border": Fill Exposed Edges
  int lobes = 32;       // "lobes": Resampling Lobes, 2-32
  std::string analysis;  // "analysis": Tracking File (empty: measure live)
  int matching = 0;     // "matching": 0 Match by Image, 1 Use Frame Numbers
  int offset = 0;       // "offset": Tracking Frame Offset
};

// A float image as the plugin sees a host image: interleaved, top-down rows here (the plugin's
// Image::row(topdown) gives the same addressing).
struct Picture {
  int width = 0, height = 0, channels = 3;
  const float* data = nullptr;
  const float* row(int y) const { return data + size_t(y) * size_t(width) * size_t(channels); }
};

// Frame source: the clip. `get` returns false when the frame cannot be read (the plugin's
// clipGetImage failing); `range` is the clip's frame range.
struct Clip {
  double range[2] = {0, 0};
  std::function<bool(long, std::function<void(const Picture&)>)> get;
};

// ------------------------------------------------------------ luma (GateLockOFX.cpp lumaRect)
struct Patches {
  int x0 = 0, y0 = 0, width = 0, height = 0;
  std::vector<fgs::Gray> rects;
  float at(int x, int y) const {
    for (const auto& r : rects) if (r.contains(x, y)) return r.at(x, y);
    return 0.f;
  }
};
inline fgs::Gray lumaRect(const Picture& im, int x0, int y0, int w, int h, bool perceptual = false) {
  fgs::Gray g;
  x0 = std::max(0, x0); y0 = std::max(0, y0);
  w = std::min(w, im.width - x0); h = std::min(h, im.height - y0);
  g.x0 = x0; g.y0 = y0; g.width = std::max(0, w); g.height = std::max(0, h);
  if (g.width == 0 || g.height == 0) return g;
  g.v.resize(size_t(g.width) * g.height);
  for (int y = 0; y < g.height; ++y) {
    const float* r = im.row(y0 + y) + size_t(x0) * im.channels;
    for (int x = 0; x < g.width; ++x, r += im.channels) g.v[size_t(y) * g.width + x] = 0.2126f * r[0] + 0.7152f * r[1] + 0.0722f * r[2];
  }
  if (perceptual) for (float& v : g.v) v = fgs::perceptual(v);
  return g;
}
inline Patches wholeLuma(const Picture& im, bool perceptual) {
  Patches p; p.width = im.width; p.height = im.height;
  p.rects.push_back(lumaRect(im, 0, 0, im.width, im.height, perceptual));
  return p;
}

// ------------------------------------------------------------ live settings (liveSettings)
struct LiveSettings {
  int track = 0, perfSide = 0, axes = 0, fillGaps = 3, radius = 16;
  bool edge[4] = {true, true, true, true};
  double strength = 1;
  long reference = 0;
  double range[2] = {0, 0};
};
inline LiveSettings liveSettings(const Params& p, const Clip& clip, double time, int width) {
  LiveSettings ls;
  ls.track = p.track; ls.perfSide = p.perfSide; ls.axes = p.axes; ls.fillGaps = p.fillGaps;
  for (int k = 0; k < 4; ++k) ls.edge[k] = p.edge[k];
  ls.strength = p.strength;
  const int ref = int(p.reference);  // the plugin's parameter is an int
  ls.range[0] = clip.range[0]; ls.range[1] = clip.range[1];
  ls.reference = ref;
  if (ref < ls.range[0] || ref > ls.range[1]) ls.reference = std::lround(ls.range[0] > -1e8 ? ls.range[0] : time);
  ls.radius = std::max(4, int(std::lround(width * std::max(0.1, std::min(15.0, p.search)) / 100.0)));
  ls.fillGaps = std::max(0, std::min(12, ls.fillGaps));
  return ls;
}
// sampleTimes: the reference frame and frames close to it, used to find the edges.
inline std::vector<long> sampleTimes(const LiveSettings& ls) {
  std::vector<long> t{ls.reference};
  for (int d : {-12, 12, -30, 30, -48, 48}) {
    const long s = ls.reference + d;
    if (s < ls.range[0] || s > ls.range[1] || std::find(t.begin(), t.end(), s) != t.end()) continue;
    t.push_back(s);
    if (t.size() == 5) break;
  }
  return t;
}

struct LiveState {
  fgs::Geometry geometry;
  fgs::EdgeSet reference;
  fgs::Strip strip;
  std::vector<long> samples;  // frames actually used to find the edges
  int width = 0, height = 0;
};

// prepareLive: geometry from the reference and sample frames. `current` is the frame being
// rendered (the plugin uses it directly when it is one of the samples).
inline std::shared_ptr<LiveState> prepareLive(const LiveSettings& ls, const Clip& clip, const Picture& current, double time) {
  auto state = std::make_shared<LiveState>();
  state->width = current.width; state->height = current.height;
  std::vector<Patches> frames;
  for (long t : sampleTimes(ls)) {
    if (std::abs(double(t) - time) < 1e-6) { frames.push_back(wholeLuma(current, ls.track == 0)); state->samples.push_back(t); continue; }
    clip.get(t, [&](const Picture& im) {
      if (im.width == current.width && im.height == current.height) { frames.push_back(wholeLuma(im, ls.track == 0)); state->samples.push_back(t); }
    });
  }
  if (frames.empty()) throw std::runtime_error("cannot read the reference frame " + std::to_string(ls.reference));
  std::vector<const Patches*> views;
  for (const auto& f : frames) views.push_back(&f);
  state->geometry = fgs::detectGeometry(views, ls.radius);
  state->reference = fgs::measureEdges(frames.front(), state->geometry, ls.edge, ls.radius);
  if (ls.track == 1) state->strip = fgs::detectStrip(views, state->geometry, ls.perfSide == 0 ? fgs::kLeft : fgs::kRight, ls.radius);
  return state;
}

// measureLive: one frame's readings from the rectangles the plugin reads.
inline std::array<fgs::Reading, 2> measureLive(const LiveState& st, const LiveSettings& ls, const Picture& im) {
  Patches view; view.width = im.width; view.height = im.height;
  if (ls.track == 1) {
    if (!st.strip.found) return {};
    const auto& s = st.strip;
    view.rects.push_back(lumaRect(im, s.x0, s.y0 - ls.radius, s.x1 - s.x0, s.y1 - s.y0 + 2 * ls.radius));
    return fgs::readStrip(view, s, ls.radius);
  }
  const auto& g = st.geometry;
  for (int side = 0; side < 4; ++side) {
    if (!ls.edge[side] || !g.found[side]) continue;
    const int c = int(std::lround(g.center[side])), r = ls.radius + 4;
    if (fgs::vertical(side)) view.rects.push_back(lumaRect(im, c - r, g.lo(side), 2 * r + 1, g.hi(side) - g.lo(side), true));
    else view.rects.push_back(lumaRect(im, g.lo(side), c - r, g.hi(side) - g.lo(side), 2 * r + 1, true));
  }
  return fgs::readEdges(view, g, st.reference, ls.edge, ls.radius);
}

// What the plugin decides for one frame, with the intermediate values for the summary.
struct Correction {
  double dx = 0, dy = 0;                         // applied shift (right, down), pixels
  double measured[2] = {fgs::kNaN, fgs::kNaN};   // raw reading of this frame
  double resolved[2] = {fgs::kNaN, fgs::kNaN};   // after the frames-around decision
  double value[2] = {fgs::kNaN, fgs::kNaN};      // after gap filling
  bool filled[2] = {false, false}, rejected[2] = {false, false};
  std::string note;
};

// Readings cache shared across frames (the plugin's LiveState::measured).
struct ReadingCache {
  std::map<long, std::array<fgs::Reading, 2>> measured;
};

// liveCorrection: the window of 6 frames each side, misread rejection, and gap filling.
inline Correction liveCorrection(const LiveState& st, const LiveSettings& ls, const Clip& clip, const Picture& current, double time,
                                 ReadingCache& cache) {
  const long t = std::lround(time);
  auto lookup = [&](long when, const Picture* im) -> std::array<fgs::Reading, 2> {
    auto it = cache.measured.find(when);
    if (it != cache.measured.end()) return it->second;
    std::array<fgs::Reading, 2> m{};
    try {
      if (im) m = measureLive(st, ls, *im);
      else clip.get(when, [&](const Picture& other) {
        if (other.width == current.width && other.height == current.height) m = measureLive(st, ls, other);
      });
    } catch (const std::exception&) {
    }
    cache.measured[when] = m;
    return m;
  };
  auto inClip = [&](long when) { return when >= ls.range[0] && when <= ls.range[1]; };
  constexpr int K = 6;
  Correction c;
  auto resolved = [&](long when, int axis) {
    std::vector<fgs::Reading> win;
    for (int j = -K; j <= K; ++j) win.push_back(inClip(when + j) ? lookup(when + j, when + j == t ? &current : nullptr)[size_t(axis)] : fgs::Reading{});
    const double v = fgs::resolveReading(win, K, fgs::spikeThreshold(axis ? current.height : current.width));
    if (when == t) {
      c.measured[axis] = win[K].value;
      c.rejected[axis] = std::isfinite(win[K].value) && !std::isfinite(v);
    }
    return v;
  };
  std::array<double, 2> out{fgs::kNaN, fgs::kNaN};
  for (int axis = 0; axis < 2; ++axis) {
    out[size_t(axis)] = resolved(t, axis);
    c.resolved[axis] = out[size_t(axis)];
    if (std::isfinite(out[size_t(axis)]) || ls.fillGaps == 0) continue;
    const int n = ls.fillGaps;
    std::vector<double> v(size_t(2 * n + 1), fgs::kNaN);
    for (int j = -n; j <= n; ++j)
      if (j != 0 && inClip(t + j)) v[size_t(j + n)] = resolved(t + j, axis);
    out[size_t(axis)] = fgs::bridge(v, n);
    c.filled[axis] = std::isfinite(out[size_t(axis)]);
  }
  if (!std::isfinite(out[0]) && !std::isfinite(out[1])) c.note = "this frame could not be measured; it is left as it is";
  c.value[0] = out[0]; c.value[1] = out[1];
  // renderPixels: axes and strength.
  c.dx = ls.axes == 2 || !std::isfinite(out[0]) ? 0.0 : out[0] * ls.strength;
  c.dy = ls.axes == 1 || !std::isfinite(out[1]) ? 0.0 : out[1] * ls.strength;
  return c;
}

// ------------------------------------------------------------ pixels (applyShift, CPU path)
inline void copyThrough(const Picture& src, float* dst) {
  std::copy(src.data, src.data + size_t(src.width) * src.height * src.channels, dst);
}
inline void applyShift(const Picture& src, float* dst, double dx, double dy, int lobes, bool opaqueBorder, const gatelock::Similarity* similarity) {
  // An opaque source keeps an opaque picture: alpha only marks what the shift uncovers.
  bool opaque = src.channels == 4;
  for (int y = 0; opaque && y < src.height; ++y) {
    const float* r = src.row(y);
    for (int x = 0; x < src.width; ++x)
      if (r[size_t(x) * 4 + 3] != 1.f) { opaque = false; break; }
  }
  const size_t stride = size_t(src.width) * src.channels;
  auto srcRow = [&](int y) { return src.row(y); };
  auto dstRow = [&](int y) { return dst + size_t(y) * stride; };
  if (similarity)
    gatelock::similarityInto(srcRow, dstRow, src.width, src.height, src.channels, opaque, *similarity, lobes, opaqueBorder);
  else
    gatelock::shiftInto(srcRow, dstRow, src.width, src.height, src.channels, 3, opaque, dx, dy, lobes, opaqueBorder);
}

// ------------------------------------------------------------ live status (renderPixels)
// The plugin's Status line and warning for live tracking; `usable` false means the plugin passes
// the clip through unchanged.
struct LiveStatus {
  bool usable = true;
  std::string status, warning;
};
inline LiveStatus liveStatus(const LiveState& st, const LiveSettings& ls) {
  LiveStatus s;
  static const char* names[4] = {"left", "right", "top", "bottom"};
  if (ls.track == 0) {
    std::string missing, followed, brief;
    int usable = 0;
    for (int k = 0; k < 4; ++k) if (ls.edge[k]) { if (st.geometry.found[k]) ++usable; else missing += std::string(missing.empty() ? "" : ", ") + names[k]; }
    if (!usable) {
      s.usable = false;
      s.status = "No frame edge found";
      s.warning = "no frame edge found. Turn on more edges, choose another reference frame, or track the perforations.";
      return s;
    }
    for (int k = 0; k < 4; ++k)
      if (ls.edge[k] && st.geometry.found[k]) {
        followed += std::string(followed.empty() ? "" : ", ") + names[k];
        brief += std::string(brief.empty() ? "" : "+") + names[k];
      }
    s.status = usable == 4 ? "Following all 4 edges" : "Following " + brief + (usable > 1 ? " edges" : " edge");
    if (!missing.empty()) s.warning = "no " + missing + " frame edge found; following the " + followed + " edge" + (usable > 1 ? "s." : ".");
  } else if (!st.strip.found) {
    s.usable = false;
    s.status = std::string("No perforations found (") + (ls.perfSide ? "right)" : "left)");
    s.warning = std::string("no perforations found on the ") + (ls.perfSide ? "right" : "left") + " side.";
  } else {
    s.status = std::string("Following ") + (ls.perfSide ? "right" : "left") + " perforations";
  }
  return s;
}

// ------------------------------------------------------------ tracking file (resolveIndex)
// The plugin's sequential match lock, kept across frames rendered in order.
struct Lock {
  bool locked = false;
  long offset = 0;
  double bias[4] = {0, 0, 0, 0};
};

struct LumaView {
  const Picture& im;
  int width, height;
  explicit LumaView(const Picture& i) : im(i), width(i.width), height(i.height) {}
  float at(int x, int y) const {
    const float* p = im.row(y) + size_t(x) * im.channels;
    return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
  }
};

inline std::array<double, 4> probeImage(const Picture& im, const gatelock::Analysis& a, double s) {
  int gate[4], radius;
  double centers[4];
  for (int k = 0; k < 4; ++k) { gate[k] = int(std::lround(a.gate[k] * s)); centers[k] = a.centers[k] * s; }
  radius = std::max(4, int(std::lround(a.radius * s)));
  std::array<double, 4> out;
  gatelock::probe(LumaView(im), gate, centers, a.bright, radius, out.data());
  for (auto& v : out) v /= s;
  return out;
}

inline std::vector<float> contentImage(const Picture& im, const gatelock::Analysis& a, double scale, double dx, double dy) {
  if (std::abs(dx - std::round(dx)) < .1) dx = std::round(dx);
  if (std::abs(dy - std::round(dy)) < .1) dy = std::round(dy);
  std::vector<float> samples;
  for (const auto& point : gatelock::contentPoints(a)) {
    const double x = (point[0] + .5 + dx) * scale - .5, y = (point[1] + .5 + dy) * scale - .5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    if (x0 < 0 || y0 < 0 || x0 >= im.width || y0 >= im.height) return {};
    const int x1 = std::min(x0 + 1, im.width - 1), y1 = std::min(y0 + 1, im.height - 1);
    auto pixel = [&](int px, int py, int c) { return im.row(py)[size_t(px) * im.channels + c]; };
    const double fx = x - x0, fy = y - y0;
    for (int c = 0; c < 3; ++c)
      samples.push_back(float((1 - fy) * ((1 - fx) * pixel(x0, y0, c) + fx * pixel(x1, y0, c)) +
                              fy * ((1 - fx) * pixel(x0, y1, c) + fx * pixel(x1, y1, c))));
  }
  return samples;
}

// Which analysis frame `time` is, or -1 (the frame passes through). Mirrors resolveIndex.
inline long resolveIndex(const Params& p, Lock& lock, const gatelock::Analysis& a, const Clip& clip, double time, const Picture& current, double s,
                         std::string& note) {
  const long t = std::lround(time);
  if (p.matching == 1) {
    for (size_t i = 0; i < a.frames.size(); ++i)
      if (a.frames[i].frame == t + p.offset) return long(i);
    note = "no analysis frame " + std::to_string(t + p.offset) + " (host frame " + std::to_string(t) + " + offset)";
    return -1;
  }
  if (a.frames.front().content.empty()) {
    note = a.hasSimilarity ? "select Use Frame Numbers for exterior-mark rotate-and-scale tracking" :
                            "automatic matching needs a version-2 analysis with picture-content samples; regenerate the analysis";
    return -1;
  }
  const Lock held = lock;
  const auto here = probeImage(current, a, s);
  auto photoError = [&](long index) {
    double bias[2] = {0, 0};
    for (int axis = 0; axis < 2; ++axis) {
      int count = 0;
      for (int k = axis * 2; k < axis * 2 + 2; ++k)
        if (std::isfinite(here[k]) && std::isfinite(a.frames[size_t(index)].probe[k])) { bias[axis] += here[k] - a.frames[size_t(index)].probe[k]; ++count; }
      if (count) bias[axis] /= count;
    }
    double error = gatelock::contentError(a.frames[size_t(index)].content, contentImage(current, a, s, bias[0], bias[1]));
    if (error > gatelock::kContentTolerance && std::abs(bias[0]) < .75 && std::abs(bias[1]) < .75)
      error = std::min(error, gatelock::contentError(a.frames[size_t(index)].content, contentImage(current, a, s, 0, 0)));
    return error;
  };
  auto verified = [&](long index) {
    if (photoError(index) <= gatelock::kContentTolerance) return true;
    note = "picture content does not verify the gate-edge match (possibly blended or foreign input)";
    return false;
  };
  int readable = 0;
  for (double v : here) readable += std::isfinite(v);
  if (readable < 2) { note = "the current picture has fewer than two readable gate edges"; return -1; }
  long direct = gatelock::identify(a, here);
  if (direct < 0) {
    double best = 1e30, second = 1e30;
    long candidate = -1;
    for (size_t i = 0; i < a.frames.size(); ++i) {
      int sides = 0; double edgeError = 0;
      for (int k = 0; k < 4; ++k) if (std::isfinite(here[k]) && std::isfinite(a.frames[i].probe[k])) {
        ++sides; edgeError = std::max(edgeError, std::abs(here[k] - a.frames[i].probe[k]));
      }
      if (sides < 3 || edgeError > .03) continue;
      const double error = photoError(long(i));
      if (error < best) { second = best; best = error; candidate = long(i); }
      else second = std::min(second, error);
    }
    if (candidate >= 0 && best <= gatelock::kContentTolerance && second >= std::max(2 * gatelock::kContentTolerance, best + gatelock::kContentTolerance)) direct = candidate;
  }
  if (direct >= 0) {
    if (!verified(direct)) return -1;
    lock.locked = true; lock.offset = direct - t;
    std::fill(lock.bias, lock.bias + 4, 0.0);
    return direct;
  }
  if (held.locked) {
    const long index = t + held.offset;
    if (index >= 0 && index < long(a.frames.size())) {
      int checked = 0, off = 0;
      for (int k = 0; k < 4; ++k) {
        const double d = here[k] - a.frames[size_t(index)].probe[k] - held.bias[k];
        if (std::isfinite(d)) { ++checked; if (std::abs(d) > 0.02) ++off; }
      }
      if (checked >= 3 && off == 0) return verified(index) ? index : -1;
    }
  }
  double range[2] = {clip.range[0], clip.range[1]};
  if (t < range[0] || t > range[1]) { range[0] = -1e9; range[1] = 1e9; }
  const int half = 4;
  std::vector<std::array<double, 4>> probes(2 * half + 1);
  for (int j = -half; j <= half; ++j) {
    auto& pr = probes[size_t(j + half)];
    pr.fill(fgs::kNaN);
    if (j == 0) { pr = here; continue; }
    const double when = double(t + j);
    if (when < range[0] || when > range[1]) continue;
    clip.get(t + j, [&](const Picture& neighbour) {
      if (neighbour.width == current.width && neighbour.height == current.height) pr = probeImage(neighbour, a, s);
    });
  }
  std::vector<long> priors;
  for (size_t i = 0; i < a.frames.size(); ++i)
    if (a.frames[i].source == t || a.frames[i].frame == t) priors.push_back(long(i) - t);
  const gatelock::Match m = gatelock::match(a, probes, t - half, priors);
  if (!m.found) { note = "cannot match this frame to the analysis (" + m.reason + ")"; return -1; }
  if (!verified(t + m.offset)) return -1;
  lock.locked = true; lock.offset = m.offset;
  std::copy(m.bias, m.bias + 4, lock.bias);
  return t + m.offset;
}

}  // namespace fgsh
