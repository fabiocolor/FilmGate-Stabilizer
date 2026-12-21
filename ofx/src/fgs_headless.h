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
  int track = fgs::kTrackAutomatic;
  int perfSide = 2;  // Left, Right, Automatic
  int referenceMode = 0, correctRotation = 0, frameLine = 0, frameSize = 0;
  int regionMode[2] = {0, 0};
  double regionX[2] = {50, 50}, regionY[2] = {92, 8}, regionSize[2] = {6, 6};
  int axes = 0;         // "axes": 0 Horizontal and Vertical, 1 Horizontal Only, 2 Vertical Only
  double search = 2.5;  // "search": Search Range (%), 0.1-15
  long reference = 0;   // "reference": Reference Frame; outside the clip means the first frame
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
// ------------------------------------------------------------ live settings (liveSettings)
struct LiveSettings {
  int track = fgs::kTrackAutomatic, perfSide = 2, axes = 0, fillGaps = 3, radius = 16, frameLine = 0;
  bool automaticReference = true, correctRotation = false, frameSize = false;
  fgs::RegionSpec regions[2];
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
  ls.correctRotation = p.correctRotation != 0;
  ls.frameSize = p.frameSize != 0;
  ls.frameLine = p.frameLine;
  for (int k = 0; k < 2; ++k) {
    auto& region = ls.regions[k];
    region.enabled = k == 0 || p.regionMode[k] > 0;
    region.cx = p.regionX[k] / 100.0;
    region.cy = p.regionY[k] / 100.0;
    region.sizePct = p.regionSize[k];
    region.axisMode = k == 0 ? p.regionMode[k] : std::max(0, p.regionMode[k] - 1);
  }
  const int ref = int(p.reference);  // the plugin's parameter is an int
  ls.range[0] = clip.range[0]; ls.range[1] = clip.range[1];
  ls.reference = ref;
  if (ref < ls.range[0] || ref > ls.range[1]) ls.reference = std::lround(ls.range[0] > -1e8 ? ls.range[0] : time);
  ls.automaticReference = p.referenceMode == 0 && ref == 0 && ls.range[0] > -1e8 && ls.range[1] < 1e8 && ls.range[1] >= ls.range[0];
  if (ls.automaticReference) ls.reference = fgs::automaticSampleTimes(std::lround(ls.range[0]), std::lround(ls.range[1])).front();
  ls.radius = std::max(4, int(std::lround(width * std::max(0.1, std::min(15.0, p.search)) / 100.0)));
  ls.fillGaps = std::max(0, std::min(12, ls.fillGaps));
  return ls;
}
// sampleTimes: the reference frame and frames close to it, used to find the edges.
inline std::vector<long> sampleTimes(const LiveSettings& ls) {
  if (ls.automaticReference) return fgs::automaticSampleTimes(std::lround(ls.range[0]), std::lround(ls.range[1]));
  std::vector<long> t{ls.reference};
  for (int d : {-12, 12, -30, 30, -48, 48}) {
    const long s = ls.reference + d;
    if (s < ls.range[0] || s > ls.range[1] || std::find(t.begin(), t.end(), s) != t.end()) continue;
    t.push_back(s);
    if (t.size() == 5) break;
  }
  return t;
}

struct LiveState : fgs::Setup {
  std::vector<long> samples;
  int width = 0, height = 0, blackBars = 0;
};

inline fgs::Gray edgeLuma(const fgs::Gray& raw) {
  auto edge = raw;
  for (float& v : edge.v) v = fgs::perceptual(v);
  return edge;
}

inline std::shared_ptr<LiveState> prepareLive(const LiveSettings& ls, const Clip& clip, const Picture& current, double time) {
  auto state = std::make_shared<LiveState>();
  state->width = current.width; state->height = current.height;
  std::vector<fgs::Gray> frames, edges;
  for (long t : sampleTimes(ls)) {
    auto sample = [&](const Picture& im) {
      if (im.width != current.width || im.height != current.height) return;
      frames.push_back(lumaRect(im, 0, 0, im.width, im.height));
      edges.push_back(edgeLuma(frames.back()));
      state->samples.push_back(t);
    };
    if (std::abs(double(t) - time) < 1e-6) sample(current);
    else clip.get(t, sample);
    if (t == ls.reference && frames.empty())
      throw std::runtime_error("cannot read the reference frame " + std::to_string(ls.reference));
  }
  std::vector<const fgs::Gray*> views, edgeViews;
  for (const auto& f : frames) views.push_back(&f);
  for (const auto& f : edges) edgeViews.push_back(&f);
  static_cast<fgs::Setup&>(*state) = ls.track == fgs::kTrackCustom
      ? fgs::setupCustomTracking(edgeViews, ls.regions, ls.edge, ls.radius)
      : ls.automaticReference
            ? fgs::setupAutomatic(views, edgeViews, ls.track, ls.perfSide, ls.edge, ls.radius)
            : fgs::setupTracking(views, edgeViews, ls.track, ls.perfSide, ls.edge, ls.radius);
  if (state->lines.found) state->lines.choice = ls.frameLine;
  state->blackBars = fgs::blackBars(views);
  fgs::measureTypicalHeight(static_cast<fgs::Setup&>(*state), views, edgeViews, ls.edge, ls.radius);
  return state;
}

// The command line uses whole images for the same measurements the host reads in strips.
inline std::array<fgs::Reading, 2> measureLive(const LiveState& st, const LiveSettings& ls, const Picture& im) {
  const auto raw = lumaRect(im, 0, 0, im.width, im.height);
  return fgs::readFrame(raw, edgeLuma(raw), st, ls.edge, ls.radius);
}

// What the plugin decides for one frame, with the intermediate values for the summary.
struct Correction {
  double theta = 0;  // applied counterclockwise rotation in radians
  double dx = 0, dy = 0;                         // applied shift (right, down), pixels
  double scaleY = 1, pivotY = 0;                 // Correct Frame Size: source rows per output row, about this source row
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
    if (im) m = measureLive(st, ls, *im);
    else clip.get(when, [&](const Picture& other) {
      if (other.width == current.width && other.height == current.height) m = measureLive(st, ls, other);
    });
    cache.measured[when] = m;
    return m;
  };
  auto inClip = [&](long when) { return when >= ls.range[0] && when <= ls.range[1]; };
  constexpr int K = 6;
  Correction c;
  auto reading = [&](long when, int axis) {
    return inClip(when) ? lookup(when, when == t ? &current : nullptr)[size_t(axis)] : fgs::outsideClip();
  };
  auto resolved = [&](long when, int axis) {
    const int index = axis == 2 ? 0 : axis;
    const auto here = reading(when, index);
    if (axis != 2 && (!here.fromLines || here.stableLinePair()) && !here.needsLines && !here.disagree &&
        !(here.wide && here.hasNormal) && (here.supported() || (!std::isfinite(here.value) && !std::isfinite(here.weak)))) return here.value;
    std::vector<fgs::Reading> win;
    win.reserve(2 * K + 1);
    for (int j = -K; j <= K; ++j) win.push_back(j ? reading(when + j, index) : here);
    if (axis == 2) return fgs::resolveAngle(win, K);
    return fgs::resolveReading(win, K, fgs::spikeThreshold(axis ? current.height : current.width));
  };
  // The angle is independent of which translation axes the user enabled.
  for (int axis = 0; axis < (ls.correctRotation ? 3 : 2); ++axis) {
    if (axis < 2 && (!st.trusted[axis] || (axis == 0 ? ls.axes == 2 : ls.axes == 1))) continue;
    double v = resolved(t, axis);
    if (axis == 0 && std::isfinite(v) && st.slipSides && st.track == fgs::kTrackPerforations) {
      std::vector<fgs::Reading> win;
      for (int j = -2 * K + 1; j <= K - 1; ++j) win.push_back(reading(t + j, 0));
      v += fgs::followSlip(win, K, fgs::slipThreshold(current.width));
    }
    if (axis == 1 && !std::isfinite(v) && ls.track == fgs::kTrackAutomatic) {
      const auto gate = reading(t, 1);
      const bool isEnd = t == ls.range[0] || t == ls.range[1];
      const bool canConfirm = gate.disagree || (std::isfinite(gate.value) && gate.quality >= 0.7);
      const bool canRecover = st.track == fgs::kTrackEdges;
      if (canConfirm || canRecover) {
        const int w = current.width, h = current.height;
        auto crop = [&](const Picture& im) { return lumaRect(im, w / 4, h / 4, w / 2, h / 2); };
        const double valPrev = inClip(t - 1) ? resolved(t - 1, 1) : fgs::kNaN;
        const double valNext = inClip(t + 1) ? resolved(t + 1, 1) : fgs::kNaN;
        if (std::isfinite(valPrev) || std::isfinite(valNext)) {
          fgs::Gray prevCrop, nextCrop;
          bool hasPrev = false, hasNext = false;
          if (std::isfinite(valPrev)) clip.get(t - 1, [&](const Picture& other) {
            if (other.width == w && other.height == h) { prevCrop = crop(other); hasPrev = true; }
          });
          if (std::isfinite(valNext)) clip.get(t + 1, [&](const Picture& other) {
            if (other.width == w && other.height == h) { nextCrop = crop(other); hasNext = true; }
          });
          if (hasPrev || hasNext) {
            const auto hereCrop = crop(current);
            if (canConfirm)
              v = fgs::confirmVerticalSlip(hereCrop, hasPrev ? &prevCrop : nullptr, valPrev,
                                           hasNext ? &nextCrop : nullptr, valNext,
                                           gate, ls.radius, st.wideRadius, h, isEnd);
            if (!std::isfinite(v) && canRecover) {
              const double pred = fgs::predictRigidVerticalShift(hereCrop, hasPrev ? &prevCrop : nullptr, valPrev,
                                                                 hasNext ? &nextCrop : nullptr, valNext,
                                                                 ls.radius, st.wideRadius, h);
              if (std::isfinite(pred))
                v = fgs::recoverSoftVerticalEdge(edgeLuma(lumaRect(current, 0, 0, w, h)), st.geometry, st.reference, ls.edge, pred, h);
            }
          }
        }
      }
    }
    if (axis < 2) {
      c.measured[axis] = reading(t, axis).value;
      c.resolved[axis] = v;
      c.rejected[axis] = std::isfinite(c.measured[axis]) && !std::isfinite(v);
    }
    if (!std::isfinite(v) && ls.fillGaps > 0) {
      const int n = ls.fillGaps;
      std::vector<double> window(size_t(2 * n + 1), fgs::kNaN);
      for (int j = -n; j <= n; ++j)
        if (j != 0 && inClip(t + j)) window[size_t(j + n)] = resolved(t + j, axis);
      v = fgs::bridge(window, n);
      if (axis < 2) c.filled[axis] = std::isfinite(v);
    }
    if (axis < 2) c.value[axis] = v;
    else if (std::isfinite(v) && std::abs(v * ls.strength) > 1e-6) c.theta = v * ls.strength;
  }
  if (!std::isfinite(c.value[0]) && !std::isfinite(c.value[1]) && !c.theta)
    c.note = "this frame could not be measured and is left as it is";
  c.dx = fgs::appliedShift(st, 0, c.value[0], ls.strength, c.theta);
  c.dy = fgs::appliedShift(st, 1, c.value[1], ls.strength, c.theta);
  if (ls.frameSize && ls.axes != 1 && st.trusted[1] && std::isfinite(c.value[1])) {
    const bool own = std::isfinite(c.measured[1]) && c.resolved[1] == c.measured[1];
    const double k = fgs::frameSizeScale(st, [&](long when) { return reading(when, 1); }, t, K, own, current.height);
    c.scaleY = 1 + ls.strength * (k - 1);
    c.pivotY = fgs::pairedMiddle(st) - c.dy;
  }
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
  if (st.track == fgs::kTrackCustom) {
    s.usable = st.regions[0].found || st.regions[1].found;
    s.status = s.usable ? "Following custom region" : "Nothing to follow in region";
    if (!s.usable) s.warning = "move Region 1 onto a visible border, corner or perforation.";
  } else if (st.track == fgs::kTrackEdges) {
    std::string missing, followed, brief;
    int usable = 0;
    for (int k = 0; k < 4; ++k) if (ls.edge[k]) { if (st.geometry.found[k]) ++usable; else missing += std::string(missing.empty() ? "" : ", ") + names[k]; }
    if (!usable) {
      s.usable = false;
      s.status = "No frame edge found";
      s.warning = "no frame edge found. Turn on more edges, choose another reference frame, or track the perforations.";
      if (st.blackBars) {
        s.status = "Black bars detected";
        s.warning = "Crop black bars before tracking.";
      }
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
    s.status = std::string("No perforations found (") + (ls.perfSide == 2 ? "either side)" : ls.perfSide ? "right)" : "left)");
    s.warning = "no perforations found. Check the selected side and the reference frame.";
  } else {
    s.status = std::string("Following ") + (st.otherStrip.found ? "both" : st.side ? "right" : "left") + " perforations";
    if (st.lines.found) s.status += " + frame lines";
  }
  if (s.usable && st.track != fgs::kTrackCustom) {
    const bool x = ls.axes != 2 && st.trusted[0], y = ls.axes != 1 && st.trusted[1];
    if (!x && !y) s.status = "Nothing reliable to follow";
    else if (ls.axes != 2 && !x) s.status = "Correcting vertical only";
    else if (ls.axes != 1 && !y) s.status = "Correcting horizontal only";
    if ((ls.axes != 2 && !x) || (ls.axes != 1 && !y))
      s.warning = "Movement on an unreliable axis is left unchanged. Check the film edges or choose another reference.";
  }
  if (st.blackBars) {
    s.status = "Black bars detected";
    s.warning += std::string(s.warning.empty() ? "" : " ") + "Crop black bars before tracking.";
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
