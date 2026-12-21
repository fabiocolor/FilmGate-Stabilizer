// GateLock core for the OFX plugin: sidecar reading, the frame probe, frame matching and the
// windowed-sinc shift. Host independent, so the test host drives exactly this code.
#pragma once
#include <algorithm>
#include <atomic>
#include <future>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <set>
#include <thread>
#include <vector>

namespace gatelock {

constexpr double kPi = 3.14159265358979323846;
const double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kContentGrid = 8, kContentSamples = kContentGrid*kContentGrid+128, kContentValues = kContentSamples*3;
constexpr double kContentTolerance = 1e-4;

struct Frame {
  int frame = 0;        // analysis frame number (gatelock.py --first)
  long source = -1;     // number in the source file name, -1 if none
  double dx = 0, dy = 0;  // correction: right and down, pixels
  bool valid = false;
  double probe[4] = {kNaN, kNaN, kNaN, kNaN};  // left, right, top, bottom
  std::vector<float> content;
  double inverseA = 1, inverseB = 0;  // reference-to-source similarity about the mark midpoint
  // Output-to-source linear map about the pivot, row by row: a rotation and scale (version 3,
  // from inverseA and inverseB) or any affine map (version 4, SceneLock's film-curl unwarp).
  double affine[4] = {1, 0, 0, 1};
  bool transforms() const { return affine[0] != 1 || affine[1] != 0 || affine[2] != 0 || affine[3] != 1; }
};

struct Analysis {
  int width = 0, height = 0;
  bool bright[4] = {false, false, false, false};  // left, right, top, bottom
  int gate[4] = {0, 0, 0, 0};  // left, top, right, bottom
  double centers[4] = {0, 0, 0, 0};
  int radius = 24;
  bool hasSimilarity = false;  // version 3 or 4: a map per frame about `pivot`
  bool hasAffine = false;      // version 4
  double pivot[2] = {0, 0};
  std::vector<Frame> frames;
};

inline double parseNumber(const std::string& s) {
  if (s == "nan") return kNaN;
  size_t used = 0;
  double v = std::stod(s, &used);
  if (used != s.size()) throw std::runtime_error("bad number '" + s + "'");
  return v;
}

// FilmGateStabilizer.ofx.txt (also accepts legacy GateLock.ofx.txt), written by export_ofx().
inline Analysis readAnalysis(std::istream& in, const std::string& path) {
  Analysis a;
  std::string line, key;
  std::getline(in, line);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  const bool content = line == "film-gate-stabilizer-ofx 2" || line == "gatelock-ofx 2";
  const bool affine = line == "film-gate-stabilizer-ofx 4";
  const bool similarity = affine || line == "film-gate-stabilizer-ofx 3" || line == "gatelock-ofx 3";
  a.hasSimilarity = similarity;
  a.hasAffine = affine;
  const bool legacyV1 = line == "film-gate-stabilizer-ofx 1" || line == "gatelock-ofx 1";
  if (!content && !similarity && !legacyV1) throw std::runtime_error(path + " is not a FilmGate Stabilizer tracking file");
  size_t expected = 0;
  bool header = true;
  std::set<std::string> headers;
  std::set<int> numbers;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::istringstream s(line);
    if (header && !std::isdigit(static_cast<unsigned char>(line[0])) && line[0] != '-') {
      s >> key;
      const std::string canonicalKey = (key == "border_tone") ? "polarity" : key;
      if (!headers.insert(canonicalKey).second) throw std::runtime_error("duplicate header: " + key);
      if (canonicalKey == "size") s >> a.width >> a.height;
      else if (canonicalKey == "polarity") {
        std::vector<std::string> tones;
        std::string p;
        while (s >> p) tones.push_back(p);
        if (tones.size() != 1 && tones.size() != 4) throw std::runtime_error("invalid polarity");
        for (const auto& t : tones)
          if (t != "dark" && t != "bright") throw std::runtime_error("invalid polarity");
        if (tones.size() == 1) {
          for (int k = 0; k < 4; ++k) a.bright[k] = (tones[0] == "bright");
        } else {
          for (int k = 0; k < 4; ++k) a.bright[k] = (tones[size_t(k)] == "bright");
        }
        continue;
      }
      else if (canonicalKey == "gate") s >> a.gate[0] >> a.gate[1] >> a.gate[2] >> a.gate[3];
      else if (canonicalKey == "centers") s >> a.centers[0] >> a.centers[1] >> a.centers[2] >> a.centers[3];
      else if (canonicalKey == "probe_radius") s >> a.radius;
      else if (canonicalKey == "frames") s >> expected;
      else if (similarity && canonicalKey == "pivot") s >> a.pivot[0] >> a.pivot[1];
      else throw std::runtime_error("unknown header: " + key);
      if (!s) throw std::runtime_error("bad header line: " + line);
      std::string extra;
      if (s >> extra) throw std::runtime_error("extra header value: " + line);
      continue;
    }
    header = false;
    std::string f[9];
    for (auto& v : f) s >> v;
    if (!s) throw std::runtime_error("bad frame line: " + line);
    Frame fr;
    size_t used = 0;
    fr.frame = std::stoi(f[0], &used);
    if (used != f[0].size() || !numbers.insert(fr.frame).second) throw std::runtime_error("invalid or duplicate frame number");
    fr.source = std::stol(f[1], &used);
    if (used != f[1].size()) throw std::runtime_error("invalid source number");
    fr.dx = parseNumber(f[2]);
    fr.dy = parseNumber(f[3]);
    fr.valid = f[4] == "1";
    if (f[4] != "0" && f[4] != "1") throw std::runtime_error("invalid valid flag");
    for (int k = 0; k < 4; ++k) {
      fr.probe[k] = parseNumber(f[5 + k]);
      if (!std::isfinite(fr.probe[k]) && f[5+k] != "nan") throw std::runtime_error("invalid probe value");
    }
    if (content) for (int k = 0; k < kContentValues; ++k) {
      std::string value;
      if (!(s >> value)) throw std::runtime_error("incomplete content signature");
      double v = parseNumber(value);
      if (!std::isfinite(v)) throw std::runtime_error("non-finite content sample");
      fr.content.push_back(float(v));
    }
    if (affine) {
      // Rotation up to about 7 degrees, strain up to 12%: a picture lock, not a new framing.
      for (double& v : fr.affine) if (!(s >> v) || !std::isfinite(v)) throw std::runtime_error("invalid affine coefficients");
      const double identity[4] = {1, 0, 0, 1};
      for (int k = 0; k < 4; ++k)
        if (std::abs(fr.affine[k] - identity[k]) > .12) throw std::runtime_error("affine map too far from identity");
      if (fr.affine[0] * fr.affine[3] - fr.affine[1] * fr.affine[2] <= 0) throw std::runtime_error("invalid affine coefficients");
      fr.inverseA = fr.affine[0];
      fr.inverseB = fr.affine[2];
    } else if (similarity) {
      if (!(s >> fr.inverseA >> fr.inverseB) ||
          !std::isfinite(fr.inverseA) || !std::isfinite(fr.inverseB) ||
          std::hypot(fr.inverseA-1, fr.inverseB) > .100000001)
        throw std::runtime_error("invalid rotate-and-scale coefficients");
      fr.affine[0] = fr.inverseA; fr.affine[1] = -fr.inverseB;
      fr.affine[2] = fr.inverseB; fr.affine[3] = fr.inverseA;
    }
    std::string extra;
    if (s >> extra) throw std::runtime_error("extra frame value: " + line);
    if (!std::isfinite(fr.dx) || !std::isfinite(fr.dy)) throw std::runtime_error("non-finite shift: " + line);
    if (std::abs(fr.dx) > a.width || std::abs(fr.dy) > a.height) throw std::runtime_error("shift exceeds image dimensions");
    a.frames.push_back(fr);
  }
  if (a.width <= 0 || a.height <= 0 || a.frames.empty() || a.frames.size() != expected)
    throw std::runtime_error(path + ": incomplete FilmGate Stabilizer tracking file");
  for (const char* k : {"size", "polarity", "gate", "centers", "probe_radius", "frames"})
    if (!headers.count(k)) throw std::runtime_error(std::string("missing header: ") + k);
  if (a.radius < 2 || a.radius > 4096 || a.gate[0] < 0 || a.gate[1] < 0 || a.gate[2] > a.width ||
      a.gate[3] > a.height || a.gate[0] >= a.gate[2] || a.gate[1] >= a.gate[3])
    throw std::runtime_error("invalid probe geometry");
  for (double v : a.centers) if (!std::isfinite(v)) throw std::runtime_error("invalid probe center");
  if (similarity && (!headers.count("pivot") ||
      !(a.pivot[0] >= 0 && a.pivot[0] < a.width && a.pivot[1] >= 0 && a.pivot[1] < a.height)))
    throw std::runtime_error("invalid rotate-and-scale pivot");
  return a;
}

inline Analysis readAnalysis(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  return readAnalysis(in, path);
}

inline int contentCoordinate(int lo, int hi, int i) {
  return int(std::floor(lo + (hi-lo)*(.2 + .6*i/(kContentGrid-1)) + .5));
}

inline std::vector<std::array<int, 2>> contentPoints(const Analysis& a) {
  std::vector<std::array<int,2>> points;
  for (int y=0; y<kContentGrid; ++y) for (int x=0; x<kContentGrid; ++x)
    points.push_back({contentCoordinate(a.gate[0],a.gate[2],x),contentCoordinate(a.gate[1],a.gate[3],y)});
  for (int side=0; side<4; ++side) for (int delta=-16; delta<16; ++delta) {
    int x = side<2 ? a.gate[side == 0 ? 0 : 2]+delta : (a.gate[0]+a.gate[2])/2;
    int y = side<2 ? (a.gate[1]+a.gate[3])/2 : a.gate[side == 2 ? 1 : 3]+delta;
    points.push_back({std::max(0,std::min(a.width-1,x)),std::max(0,std::min(a.height-1,y))});
  }
  return points;
}

// Compare actual picture content, allowing a positive gain/offset and a single
// monotonic power curve per RGB channel. This does not infer a new motion vector.
// The tolerance is relative to channel contrast; an exact source is much closer.
inline double contentError(const std::vector<float>& reference, const std::vector<float>& current) {
  if (reference.size() != kContentValues || current.size() != reference.size()) return 1e30;
  double worst = 0;
  for (int c = 0; c < 3; ++c) {
    double mean = 0, variance = 0, exact = 0;
    for (int i = c; i < kContentValues; i += 3) {
      if (!std::isfinite(current[i])) return 1e30;
      mean += current[i]; exact += std::pow(double(current[i])-reference[i], 2);
    }
    mean /= kContentSamples;
    for (int i = c; i < kContentValues; i += 3) variance += std::pow(current[i]-mean, 2);
    const double divisor = std::max(variance, kContentSamples*.0001);
    if (std::sqrt(exact/divisor) < 1e-4) continue;
    auto error = [&](double gamma) {
      double mx = 0, xx = 0, xy = 0, yy = 0;
      double q[kContentSamples];
      for (int i = 0; i < kContentSamples; ++i) {
        double v = reference[3*i+c];
        q[i] = gamma == 1 ? v : std::pow(std::max(v, 1e-9), gamma);
        mx += q[i];
      }
      mx /= kContentSamples;
      for (int i = 0; i < kContentSamples; ++i) {
        const double x = q[i]-mx, y = current[3*i+c]-mean;
        xx += x*x; xy += x*y; yy += y*y;
      }
      if (xx < 1e-16) return std::sqrt(yy/divisor);
      if (xy <= 0) return 1e30;
      return std::sqrt(std::max(0., yy-xy*xy/xx)/divisor);
    };
    double best = error(1);
    if (best > kContentTolerance) {
      double lo = .2, hi = 3.;
      for (int j = 0; j < 28; ++j) {
        const double u = lo+(hi-lo)*.382, v = lo+(hi-lo)*.618;
        if (error(u) < error(v)) hi = v; else lo = u;
      }
      best = std::min(best, error((lo+hi)/2));
    }
    worst = std::max(worst, best);
  }
  return worst;
}

// Gray image, top-down rows, for probing (the tests' and Python's reference form).
struct Gray {
  int width = 0, height = 0;
  std::vector<float> v;
  float at(int x, int y) const { return v[size_t(y) * width + x]; }
};

// Same definition as gatelock.py probe(). Positions are in the coordinates of `g`; centers,
// gate and radius are given in those coordinates too (scaled by the caller if needed).
// `g` needs width, height and at(x, y): luma at a top-down pixel. Only the probe strips are read.
template <class G>
void probe(const G& g, const int gate[4], const double centers[4], const bool bright[4], int radius, double out[4]) {
  const int l = gate[0], t = gate[1], r = gate[2], b = gate[3];
  for (int side = 0; side < 4; ++side) {
    out[side] = kNaN;
    const bool vertical = side < 2;
    const int c = int(std::lround(centers[side]));
    const int start = vertical ? t : l, end = vertical ? b : r;
    const int step = std::max(1, (end - start) / 200);
    const int a = start + (end - start) / 5, z = end - (end - start) / 5;
    const int limit = vertical ? g.width : g.height;
    const int crossLimit = vertical ? g.height : g.width;
    if (c - radius < 0 || c + radius + 5 > limit || z <= a || a < 0 || z > crossLimit) continue;
    const int n = 2 * radius + 5;
    std::vector<double> profile(n, 0.0);
    int lines = 0;
    for (int q = a; q < z; q += step) {
      for (int k = 0; k < n; ++k) profile[k] += vertical ? g.at(c - radius + k, q) : g.at(q, c - radius + k);
      ++lines;
    }
    for (auto& p : profile) p /= lines;
    std::vector<double> d(n - 4);
    const double sign = (side == 0 || side == 2 ? 1.0 : -1.0) * (bright[side] ? -1.0 : 1.0);
    for (int k = 0; k < n - 4; ++k) d[k] = sign * (profile[k + 4] - profile[k]);
    int best = 1;
    for (int k = 2; k < int(d.size()) - 1; ++k)
      if (d[k] > d[best]) best = k;
    if (d[best] <= 0) continue;
    const double curve = d[best - 1] - 2 * d[best] + d[best + 1];
    out[side] = c - radius + best + 2 + (curve < 0 ? (d[best - 1] - d[best + 1]) / (2 * curve) : 0.0);
  }
}

template <class G>
void probe(const G& g, const int gate[4], const double centers[4], bool bright, int radius, double out[4]) {
  const bool perSide[4] = {bright, bright, bright, bright};
  probe(g, gate, centers, perSide, radius, out);
}

// Frame matching. `probes[j]` were measured on host frames time0+j (NaN where unavailable).
// For a candidate offset o, host frame time maps to analysis index time + o. The residual is
// the RMS, over sides and frames, of host probe minus analysis probe after removing each
// side's median difference (a constant framing or grading bias). The right offset leaves only
// probe noise; a wrong one leaves the difference in weave between frames.
struct Match {
  bool found = false;
  long offset = 0;      // analysis index = host time + offset
  double rms = kNaN, runnerUp = kNaN;
  int samples = 0;
  double bias[4] = {0, 0, 0, 0};
  std::string reason;
};

inline double residual(const Analysis& a, const std::vector<std::array<double, 4>>& probes, long time0, long offset,
                       int& samples, double bias[4]) {
  std::vector<double> all;
  samples = 0;
  for (int side = 0; side < 4; ++side) {
    std::vector<double> diffs;
    for (size_t j = 0; j < probes.size(); ++j) {
      const long index = time0 + long(j) + offset;
      if (index < 0 || index >= long(a.frames.size())) continue;
      const double h = probes[j][side], s = a.frames[size_t(index)].probe[side];
      if (std::isfinite(h) && std::isfinite(s)) diffs.push_back(h - s);
    }
    bias[side] = 0;
    if (diffs.size() < 3) continue;
    std::vector<double> sorted = diffs;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    bias[side] = sorted[sorted.size() / 2];
    for (double d : diffs) all.push_back(d - bias[side]);
  }
  samples = int(all.size());
  if (samples < 12) return kNaN;
  double sum = 0;
  for (double v : all) sum += v * v;
  return std::sqrt(sum / samples);
}

// `priors` are offsets suggested by frame numbering (source file numbers, analysis numbers),
// used only when the weave cannot tell offsets apart.
inline Match match(const Analysis& a, const std::vector<std::array<double, 4>>& probes, long time0,
                   const std::vector<long>& priors, double accept = 0.2) {
  Match m;
  // A host that returns the same picture for every frame asked (no temporal access) gives no
  // weave to match; refuse rather than guess.
  {
    int sides = 0, flat = 0;
    for (int side = 0; side < 4; ++side) {
      double lo = 1e300, hi = -1e300;
      int count = 0;
      for (const auto& p : probes)
        if (std::isfinite(p[side])) { lo = std::min(lo, p[side]); hi = std::max(hi, p[side]); ++count; }
      if (count >= 3) { ++sides; if (hi - lo < 1e-6) ++flat; }
    }
    if (sides > 0 && flat == sides) { m.reason = "the host returned the same picture for neighbouring frames"; return m; }
  }
  const long n = long(a.frames.size()), window = long(probes.size());
  double best = kNaN, second = kNaN;
  long bestOffset = 0;
  // Compare only offsets that overlap (nearly) as many readable frames as the best-covered one:
  // a short overlap at the ends of the analysis is less telling and could look as good.
  std::vector<std::pair<long, std::pair<double, int>>> scored;
  int most = 0;
  for (long offset = -time0 - window + 3; offset <= n - time0 - 3; ++offset) {
    int samples;
    double bias[4];
    const double r = residual(a, probes, time0, offset, samples, bias);
    if (!std::isfinite(r)) continue;
    scored.push_back({offset, {r, samples}});
    most = std::max(most, samples);
  }
  for (const auto& c : scored) {
    const long offset = c.first;
    const double r = c.second.first;
    if (c.second.second * 4 < most * 3) continue;
    if (!std::isfinite(best) || r < best) { second = best; best = r; bestOffset = offset; }
    else if (!std::isfinite(second) || r < second) second = r;
  }
  if (!std::isfinite(best)) { m.reason = "no frame with readable gate edges overlaps the analysis"; return m; }
  m.rms = best;
  m.runnerUp = second;
  auto take = [&](long offset) {
    m.found = true;
    m.offset = offset;
    m.rms = residual(a, probes, time0, offset, m.samples, m.bias);
  };
  const bool clear = best <= accept && (!std::isfinite(second) || second >= std::max(2.0 * best, best + 0.3));
  if (clear) { take(bestOffset); return m; }
  for (long p : priors) {
    int samples;
    double bias[4];
    const double r = residual(a, probes, time0, p, samples, bias);
    if (std::isfinite(r) && r <= accept && r <= best + 0.1) { take(p); m.reason = "matched by frame number; weave alone was ambiguous"; return m; }
  }
  char text[200];
  std::snprintf(text, sizeof text, "no clear match: best residual %.3f px, next %.3f px", best, second);
  m.reason = text;
  return m;
}

// One-frame identification for hosts that show the analysed picture unaltered: the probe values
// themselves then match one analysis frame to within rounding (no bias to remove). Returns the
// analysis index, or -1 if no frame matches within `tolerance` on every readable side or a second
// frame comes within `margin` (repeated frames, or a graded or resized picture).
inline long identify(const Analysis& a, const std::array<double, 4>& p, double tolerance = 0.02, double margin = 0.1) {
  long best = -1;
  double d1 = 1e300, d2 = 1e300;
  for (size_t i = 0; i < a.frames.size(); ++i) {
    double worst = 0;
    int sides = 0;
    for (int k = 0; k < 4; ++k)
      if (std::isfinite(p[k]) && std::isfinite(a.frames[i].probe[k])) {
        worst = std::max(worst, std::abs(p[k] - a.frames[i].probe[k]));
        ++sides;
      }
    if (sides < 3) continue;
    if (worst < d1) { d2 = d1; d1 = worst; best = long(i); }
    else if (worst < d2) d2 = worst;
  }
  return best >= 0 && d1 <= tolerance && d2 >= margin ? best : -1;
}

// Normalized Lanczos taps for offsets -lobes..lobes-1 at a fraction in [0, 1), as render.py.
inline std::vector<float> taps(double fraction, int lobes) {
  std::vector<double> k(size_t(2 * lobes));
  double total = 0;
  for (int i = 0; i < 2 * lobes; ++i) {
    const double t = (i - lobes) + fraction;
    double v;
    if (std::abs(t) < 1e-12) v = 1;
    else if (std::abs(t) >= lobes) v = 0;
    else v = std::sin(kPi * t) * std::sin(kPi * t / lobes) / (kPi * kPi * t * t / lobes);
    k[size_t(i)] = v;
    total += v;
  }
  std::vector<float> out(k.size());
  for (size_t i = 0; i < k.size(); ++i) out[i] = float(k[i] / total);
  return out;
}

inline int reflect101(int i, int n) {
  if (n == 1) return 0;
  while (i < 0 || i >= n) i = i < 0 ? -i : 2 * n - 2 - i;
  return i;
}

// Some hosts already have one render thread per frame. Let those threads
// participate and cap additional helpers across all instances. A render never
// waits for a slot, and all work finishes before returning to the host.
inline std::atomic<int> activeWorkers{0};
struct WorkerSlots {
  int count = 1;
  explicit WorkerSlots(int limit) {
    int busy = activeWorkers.load(std::memory_order_relaxed);
    do {
      count = std::max(1, limit - busy);
    } while (!activeWorkers.compare_exchange_weak(busy, busy + count, std::memory_order_relaxed));
  }
  ~WorkerSlots() { activeWorkers.fetch_sub(count, std::memory_order_relaxed); }
};

template <class F> void parallel(int count, F f, int minimum = 64) {
  if (count < minimum) { f(0, count); return; }
  static const int limit = std::clamp(int(std::thread::hardware_concurrency()), 1, 32);
  WorkerSlots slots(std::min(limit, count));
  if (slots.count == 1) { f(0, count); return; }
  std::vector<std::future<void>> jobs;
  const int chunk = (count + slots.count - 1) / slots.count;
  int start = 0;
  for (; start + chunk < count; start += chunk) {
    try {
      jobs.push_back(std::async(std::launch::async, f, start, start + chunk));
    } catch (const std::system_error&) {
      break;  // A host thread can finish any unassigned rows.
    }
  }
  f(start, count);
  for (auto& job : jobs) job.get();
}

// Keep a block of sums in registers through all taps. Interleaving several
// independent accumulations preserves the exact order of every pixel's sum.
#if !defined(FGS_DISABLE_SIMD) && (defined(_M_X64) || defined(__x86_64__))
#if defined(_MSC_VER)
inline bool canFilterAVX2() {
  static const bool supported = [] {
    int regs[4];
    __cpuid(regs, 1);
    if ((regs[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(regs, 7, 0);
    return (regs[1] & (1 << 5)) != 0;
  }();
  return supported;
}
#define FGS_AVX2 __declspec(noinline)
#else
// Check OS support for saving the YMM registers as well as the CPU flag.
// No compiler runtime CPU dispatch symbols are needed in the shared module.
__attribute__((target("xsave"))) inline bool hasYmmState() { return (_xgetbv(0) & 6) == 6; }
inline bool canFilterAVX2() {
  static const bool supported = [] {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & 0x18000000u) != 0x18000000u || !hasYmmState()) return false;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_AVX2) != 0;
  }();
  return supported;
}
#define FGS_AVX2 __attribute__((target("avx2"), noinline))
#endif

template <bool Horizontal>
FGS_AVX2 inline int filterBlocks(const float* const* rows, const float* k, int count, int n, float* out) {
  int x = 0;
  for (; x + 64 <= n; x += 64) {
    __m256 sum[8]{};
    for (int j = 0; j < count; ++j) {
      const __m256 wk = _mm256_set1_ps(k[j]);
      const float* p = (Horizontal ? rows[0] + j : rows[j]) + x;
      for (int b = 0; b < 8; ++b)
        sum[b] = _mm256_add_ps(sum[b], _mm256_mul_ps(wk, _mm256_loadu_ps(p + 8 * b)));
    }
    for (int b = 0; b < 8; ++b) _mm256_storeu_ps(out + x + 8 * b, sum[b]);
  }
  return x;
}
#undef FGS_AVX2
#else
inline bool canFilterAVX2() { return false; }
template <bool>
inline int filterBlocks(const float* const*, const float*, int, int, float*) { return 0; }
#endif

// out[x] = sum_k taps[k] * in[x + k], for x in [0, n).
inline void filterRow(const float* in, const float* k, int count, int n, float* out) {
  const int first = canFilterAVX2() ? filterBlocks<true>(&in, k, count, n, out) : 0;
  if (first == n) return;
  for (int x = first; x < n; ++x) out[x] = 0.f;
  for (int j = 0; j < count; ++j) {
    const float wk = k[j];
    const float* p = in + j;
    for (int x = first; x < n; ++x) out[x] += wk * p[x];
  }
}
// out[x] = sum_k taps[k] * rows[k][x], for x in [0, n).
inline void filterColumns(const float* const* rows, const float* k, int count, int n, float* out) {
  const int first = canFilterAVX2() ? filterBlocks<false>(rows, k, count, n, out) : 0;
  if (first == n) return;
  for (int x = first; x < n; ++x) out[x] = 0.f;
  for (int j = 0; j < count; ++j) {
    const float wk = k[j];
    const float* p = rows[j];
    for (int x = first; x < n; ++x) out[x] += wk * p[x];
  }
}

// Move right by dx and down by dy, exactly as render.py shift_sinc: separable windowed sinc for
// the fraction, whole pixels by copying, mirrored borders, uncovered areas black. Reads and
// writes interleaved float images through srcRow(y)/dstRow(y) (top-down row numbers). The first
// `colour` channels are filtered; with a fourth channel and `coverageAlpha`, alpha is 1 where the
// picture lands and 0 where the shift uncovers it, as for an opaque source.
template <class SrcRow, class DstRow>
void shiftInto(SrcRow srcRow, DstRow dstRow, int w, int h, int channels, int colour, bool coverageAlpha, double dx, double dy, int lobes, bool opaqueBorder = false) {
  const int L = lobes, taps2 = 2 * lobes;
  const long ix = long(std::floor(dx)), iy = long(std::floor(dy));
  const auto kx = taps(dx - double(ix), L), ky = taps(dy - double(iy), L);
  const int planes = colour + (channels == 4 && !coverageAlpha ? 1 : 0);
  // A stripe needs only the rows that overlap the current vertical filter.
  // This also lets horizontal-only and integer shifts skip a complete pass.
  // Keep the full intermediate below when source and destination overlap.
  const auto extent = [&](auto row) {
    const auto a = reinterpret_cast<uintptr_t>(row(0)), b = reinterpret_cast<uintptr_t>(row(h - 1));
    return std::make_pair(std::min(a, b), std::max(a, b) + size_t(w) * channels * sizeof(float));
  };
  if (w <= 0 || h <= 0) return;
  const auto src = extent(srcRow), dst = extent(dstRow);
  if (src.second <= dst.first || dst.second <= src.first) {
    const bool integerX = dx == double(ix), integerY = dy == double(iy);
    const int left = int(std::clamp<long>(ix, 0, w)), right = int(std::clamp<long>(ix + w, 0, w));
    constexpr int stripe = 128;
    const int blocks = (w + stripe - 1) / stripe;
    parallel(blocks, [&](int a, int b) {
      std::vector<float> ring(integerX || integerY ? 0 : size_t(taps2) * stripe * channels);
      std::vector<float> padded(integerX ? 0 : (stripe + taps2) * channels);
      std::vector<const float*> cols(static_cast<size_t>(taps2)), rows(size_t(taps2) * 2);
      for (int block = a; block < b; ++block) {
        const int from = block * stripe, to = std::min(from + stripe, w);
        const int first = std::clamp(left, from, to), end = std::clamp(right, from, to);
        const int n = (end - first) * channels;
        auto horizontal = [&](int y, float* dest) {
          const float* row = srcRow(y);
          const int lo = int(first - ix) - L, hi = lo + end - first + taps2 - 1;
          const float* start;
          if (lo < 0 || hi > w) {
            for (int x = lo; x < hi; ++x)
              std::copy_n(row + size_t(reflect101(x, w)) * channels, channels, padded.data() + (x - lo) * channels);
            start = padded.data();
          } else start = row + size_t(lo) * channels;
          for (int j = 0; j < taps2; ++j) cols[size_t(j)] = start + j * channels;
          filterColumns(cols.data(), kx.data(), taps2, n, dest);
        };
        int head = 0;
        bool primed = false;
        for (int y = 0; y < h; ++y) {
          float* out = dstRow(y);
          const long sy = y - iy;
          const bool inside = n && sy >= 0 && sy < h;
          if (!inside) std::fill(out + from * channels, out + to * channels, 0.f);
          else {
            std::fill(out + from * channels, out + first * channels, 0.f);
            std::fill(out + end * channels, out + to * channels, 0.f);
            float* d = out + first * channels;
            if (integerX) {
              const size_t offset = size_t(first - ix) * channels;
              if (integerY) std::copy_n(srcRow(int(sy)) + offset, n, d);
              else {
                for (int j = 0; j < taps2; ++j)
                  rows[size_t(j)] = srcRow(reflect101(int(sy) - L + j, h)) + offset;
                filterColumns(rows.data(), ky.data(), taps2, n, d);
              }
            } else if (integerY) horizontal(int(sy), d);
            else {
              for (int j = primed ? taps2 - 1 : 0; j < taps2; ++j) {
                const int slot = (head + j) % taps2;
                float* r = ring.data() + size_t(slot) * n;
                horizontal(reflect101(int(sy) - L + j, h), r);
                rows[size_t(slot)] = rows[size_t(slot + taps2)] = r;
              }
              filterColumns(rows.data() + head, ky.data(), taps2, n, d);
              primed = true;
              head = (head + 1) % taps2;
            }
          }
          if (channels == 4 && coverageAlpha)
            for (int x = from; x < to; ++x)
              out[size_t(x) * channels + 3] = opaqueBorder || (inside && x >= first && x < end) ? 1.f : 0.f;
        }
      }
    }, 4);
    return;
  }
  std::vector<float> mid(size_t(planes) * w * h);
  // Horizontal, into planar rows in source column coordinates.
  parallel(h * planes, [&](int a, int b) {
    std::vector<float> padded(size_t(w + taps2));
    for (int job = a; job < b; ++job) {
      const int c = job / h, y = job % h;
      const float* row = srcRow(y);
      for (int j = 0; j < L; ++j) padded[size_t(j)] = row[size_t(reflect101(j - L, w)) * channels + c];
      for (int x = 0; x < w; ++x) padded[size_t(x + L)] = row[size_t(x) * channels + c];
      for (int j = w + L; j < w + taps2; ++j) padded[size_t(j)] = row[size_t(reflect101(j - L, w)) * channels + c];
      filterRow(padded.data(), kx.data(), taps2, w, mid.data() + (size_t(c) * h + y) * w);
    }
  });
  // Vertical in cache-sized column blocks, then the whole-pixel move into the output.
  const int rowsPerJob = 16, block = 1024;
  const int jobs = (h + rowsPerJob - 1) / rowsPerJob;
  parallel(jobs, [&](int a, int b) {
    std::vector<float> acc(static_cast<size_t>(block));
    std::vector<const float*> rows(static_cast<size_t>(taps2));
    for (int job = a; job < b; ++job) {
      for (int y = job * rowsPerJob; y < std::min(h, (job + 1) * rowsPerJob); ++y) {
        float* out = dstRow(y);
        const long sy = y - iy;
        if (sy < 0 || sy >= h) {
          std::fill(out, out + size_t(w) * channels, 0.f);
          if (coverageAlpha && opaqueBorder) for (int x=0;x<w;++x) out[size_t(x)*channels+3]=1.f;
          continue;
        }
        // Uncovered columns.
        for (int x = 0; x < w; ++x)
          if (x - ix < 0 || x - ix >= w)
            for (int c = 0; c < channels; ++c) out[size_t(x) * channels + c] = c==3 && coverageAlpha && opaqueBorder ? 1.f : 0.f;
        for (int c = 0; c < planes; ++c) {
          const float* plane = mid.data() + size_t(c) * h * w;
          for (int x0 = 0; x0 < w; x0 += block) {
            const int n = std::min(block, w - x0);
            for (int k = 0; k < taps2; ++k) rows[size_t(k)] = plane + size_t(reflect101(int(sy) - L + k, h)) * w + x0;
            filterColumns(rows.data(), ky.data(), taps2, n, acc.data());
            for (int s = 0; s < n; ++s) {
              const long x = x0 + s + ix;
              if (x >= 0 && x < w) out[size_t(x) * channels + c] = acc[size_t(s)];
            }
          }
        }
        if (channels == 4 && coverageAlpha)
          for (int x = 0; x < w; ++x)
            if (x - ix >= 0 && x - ix < w) out[size_t(x) * channels + 3] = 1.f;
      }
    }
  });
}

}  // namespace gatelock
