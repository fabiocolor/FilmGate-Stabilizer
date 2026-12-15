// Runs the plugin's live tracking (fgs_live.h) on decoded frames, the way the plugin does.
//   ffmpeg -i clip.mov -f rawvideo -pix_fmt grayf32le - | live_cli W H N edges|perf|auto left|right|auto REF|auto SEARCH_PCT [FILL]
// Prints one line per frame: index, horizontal and vertical correction (right, down, px), or nan.
#include "fgs_live.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main(int argc, char** argv) {
  if (argc < 8) { std::fprintf(stderr, "usage: live_cli W H N edges|perf|auto left|right|auto REF|auto SEARCH_PCT [FILL]\n"); return 2; }
  const int w = std::atoi(argv[1]), h = std::atoi(argv[2]), n = std::atoi(argv[3]);
  const std::string trackArg = argv[4], sideArg = argv[5];
  const int track = trackArg == "perf" ? fgs::kTrackPerforations : trackArg == "auto" ? fgs::kTrackAutomatic : fgs::kTrackEdges;
  const int sideIn = sideArg == "right" ? fgs::kRight : sideArg == "auto" ? 2 : fgs::kLeft;
  const bool automaticReference = std::string(argv[6]) == "auto";
  const int ref = automaticReference ? (n > 0 ? (n - 1) / 2 : 0) : std::atoi(argv[6]);
  const double pct = std::atof(argv[7]);
  const int fill = argc > 8 ? std::atoi(argv[8]) : 3;
  const bool autoAxes = argc > 9 ? std::atoi(argv[9]) != 0 : false;
  if (w < 1 || h < 1 || n < 1 || ref < 0 || ref >= n || !std::isfinite(pct) || pct < 0.1 || pct > 15 ||
      fill < 0 || fill > 12 || (trackArg != "edges" && trackArg != "perf" && trackArg != "auto") ||
      (sideArg != "left" && sideArg != "right" && sideArg != "auto")) return 2;
#ifdef _WIN32
  if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 1;
#endif
  const int radius = std::max(4, int(std::lround(w * pct / 100.0)));
  // Frames as sent (perforations) and on the perceptual scale (frame edges), as the plugin does.
  std::vector<fgs::Gray> frames, edgeFrames;
  frames.resize(size_t(n)); edgeFrames.resize(size_t(n));
  for (int i = 0; i < n; ++i) {
    frames[size_t(i)].width = w; frames[size_t(i)].height = h; frames[size_t(i)].v.resize(size_t(w) * h);
    if (std::fread(frames[size_t(i)].v.data(), 4, size_t(w) * h, stdin) != size_t(w) * h) { std::fprintf(stderr, "short input at %d\n", i); return 1; }
    edgeFrames[size_t(i)] = frames[size_t(i)];
    for (float& v : edgeFrames[size_t(i)].v) v = fgs::perceptual(v);
  }
  std::vector<long> times = automaticReference ? fgs::automaticSampleTimes(0, n - 1) : std::vector<long>{ref};
  if (!automaticReference) {
    for (int d : {-12, 12, -30, 30, -48, 48}) {
      if (ref + d < 0 || ref + d >= n || times.size() == 5) continue;
      times.push_back(ref + d);
    }
  }
  std::vector<const fgs::Gray*> samples, edgeSamples;
  for (const auto t : times) {
    samples.push_back(&frames[size_t(t)]);
    edgeSamples.push_back(&edgeFrames[size_t(t)]);
  }
  const bool use[4] = {true, true, true, true};
  const auto st = automaticReference ? fgs::setupAutomatic(samples, edgeSamples, track, sideIn, use, radius)
                                     : fgs::setupTracking(samples, edgeSamples, track, sideIn, use, radius);
  std::fprintf(stderr, "black bars %d\n", fgs::blackBars(samples));
  const fgs::Geometry& geo = st.geometry;
  const bool perf = st.track == fgs::kTrackPerforations;
  std::fprintf(stderr, "radius %d; edges L %.2f R %.2f T %.2f B %.2f found %d%d%d%d bright %d%d%d%d\n", radius, geo.center[0], geo.center[1],
               geo.center[2], geo.center[3], geo.found[0], geo.found[1], geo.found[2], geo.found[3], geo.bright[0], geo.bright[1], geo.bright[2], geo.bright[3]);
  std::fprintf(stderr, "tracking %s%s%s, cover %.2f %.2f\n", perf ? "perforations " : "frame edges", perf ? (st.side == fgs::kRight ? "right" : "left") : "",
               st.automatic ? " (automatic)" : "", st.cover[0], st.cover[1]);
  if (perf) std::fprintf(stderr, "perforations %s, hole columns %d-%d, pitch %d, search %d/%d px\n", st.strip.found ? "found" : "NOT found", st.strip.hole0, st.strip.hole1, st.strip.pitch, st.strip.radius, st.strip.radiusX);
  std::fprintf(stderr, "wider search for lost frames: %d px\n", st.wideRadius);
  if (st.profileSample > 0) std::fprintf(stderr, "profiles from frame %ld\n", times.at(size_t(st.profileSample)));
  if (st.lines.found) std::fprintf(stderr, "frame lines %.1f %.1f (%s), followed vertically\n", st.lines.center[0], st.lines.center[1], st.lines.dark ? "dark" : "light");
  for (int a = 0; a < 2; ++a)
    if (st.frameMoves[a]) std::fprintf(stderr, "%s: frame moves against the perforations; %s\n", a ? "vertical" : "horizontal", st.edgeAxis[a] ? "following the frame edges" : "suggest Track: Frame Edges");
  std::vector<double> cx(size_t(n), fgs::kNaN), cy(size_t(n), fgs::kNaN);
  std::vector<fgs::Reading> rx, ry;
  for (int i = 0; i < n; ++i) {
    const auto r = fgs::readFrame(frames[size_t(i)], edgeFrames[size_t(i)], st, use, radius);
    cx[size_t(i)] = r[0].value; cy[size_t(i)] = r[1].value; rx.push_back(r[0]); ry.push_back(r[1]);
  }
  // Optional motion diagnostic for the first 24 frames after the reference.
  bool keep[2] = {st.trusted[0], st.trusted[1]};
  for (int a = 0; a < 2; ++a) if (!keep[a]) std::fprintf(stderr, "%s: nothing reliable to follow, left as it is\n", a ? "vertical" : "horizontal");
  if (autoAxes) {
    for (int a = 0; a < 2; ++a) {
      const auto& series = a ? ry : rx;
      std::vector<fgs::Reading> win(series.begin() + ref, series.begin() + std::min(n, ref + 24));
      double mv = 0, nz = 0;
      keep[a] = keep[a] && fgs::axisWorthCorrecting(win, w, &mv, &nz);
      std::fprintf(stderr, "auto %s: movement %.3f noise %.3f -> %s\n", a ? "vertical" : "horizontal", mv, nz, keep[a] ? "corrected" : "left alone");
    }
  }
  // Same frame-to-frame decisions as the plugin: a window of 6 frames each side.
  for (int a = 0; a < 2; ++a) {
    auto& c = a ? cy : cx;
    const auto& series = a ? ry : rx;
    for (int i = 0; i < n; ++i) {
      std::vector<fgs::Reading> win;
      for (int j = -6; j <= 6; ++j) win.push_back(i + j >= 0 && i + j < n ? series[size_t(i + j)] : fgs::outsideClip());
      const double v = fgs::resolveReading(win, 6, fgs::spikeThreshold(a ? h : w));
      if (std::isfinite(series[size_t(i)].value) && !std::isfinite(v)) std::fprintf(stderr, "frame %d %s: misread rejected (reading %.2f, quality %.2f)\n", i, a ? "y" : "x", series[size_t(i)].value, series[size_t(i)].quality);
      c[size_t(i)] = v;
    }
  }
  for (int i = 0; i < n; ++i) {
    double out[2];
    for (int a = 0; a < 2; ++a) {
      const auto& c = a ? cy : cx;
      std::vector<double> v(size_t(2 * fill + 1), fgs::kNaN);
      for (int j = -fill; j <= fill; ++j) if (i + j >= 0 && i + j < n) v[size_t(j + fill)] = c[size_t(i + j)];
      out[a] = !keep[a] ? 0.0 : fill ? fgs::bridge(v, fill) : c[size_t(i)];
    }
    std::printf("%d %.4f %.4f %d %d\n", i, out[0], out[1], std::isfinite(cx[size_t(i)]), std::isfinite(cy[size_t(i)]));
  }
  return 0;
}
