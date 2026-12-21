#pragma once
#include "gatelock_core.h"
#include <mutex>

namespace gatelock {

// Two one-dimensional samples implement the inverse map about the mark midpoint.
// First sample source Y as a function of source X and output Y, then sample the
// intermediate image horizontally. Coordinates are top-down pixel centres.
struct Similarity {
  float xx, xy, xOffset, yx, yy, yOffset;
  Similarity(const Frame& f, const Analysis& a, double scale) {
    const double px = (a.pivot[0]+.5)*scale-.5, py = (a.pivot[1]+.5)*scale-.5;
    // Source = A (out - pivot) + pivot - (dx, dy); a rotation and scale is the special case.
    const double a11 = f.affine[0], a12 = f.affine[1], a21 = f.affine[2], a22 = f.affine[3];
    const double c = px-a11*px-a12*py-f.dx*scale, d = py-a21*px-a22*py-f.dy*scale;
    xx = float(a11);
    xy = float(a12);
    xOffset = float(c);
    yx = float(a21/a11);
    yy = float(a22-a21*a12/a11);
    yOffset = float(d-a21*c/a11);
  }
  // Rigid shift (dx, dy) + rotation correction `theta` (radians, positive CCW) about pivot (px, py).
  static Similarity fromShiftRotation(double dx, double dy, double theta, double px, double py) {
    Similarity s;
    const double u = std::cos(theta), v = -std::sin(theta);
    const double c = (1 - u) * px + v * py - dx, d = (1 - u) * py - v * px - dy;
    s.xx = float(u);
    s.xy = float(-v);
    s.xOffset = float(c);
    s.yx = float(v / u);
    s.yy = float(u + v * v / u);
    s.yOffset = float(d - v * c / u);
    return s;
  }
  // The same, then a vertical stretch of `sy` source rows per output row about source row `cy`
  // (Correct Frame Size). The map stays affine, so the same two passes sample it.
  static Similarity fromShiftRotationScale(double dx, double dy, double theta, double px, double py, double sy, double cy) {
    const double u = std::cos(theta), v = -std::sin(theta);
    const double c = (1 - u) * px + v * py - dx, d = (1 - u) * py - v * px - dy;
    // Source x = u x - v y + c; source y = sy (v x + u y + d) + (1 - sy) cy.
    const double a21 = sy * v, a22 = sy * u, t2 = sy * d + (sy == 1 ? 0.0 : (1 - sy) * cy);
    Similarity s;
    s.xx = float(u);
    s.xy = float(-v);
    s.xOffset = float(c);
    s.yx = float(a21 / u);
    s.yy = float(a22 + a21 * v / u);
    s.yOffset = float(t2 - a21 * c / u);
    return s;
  }
private:
  Similarity() = default;
};

constexpr int kSimilarityPhases = 2048;

static inline const std::vector<float>& similarityTaps(int lobes) {
  static struct {
    std::mutex mutex;
    std::array<std::vector<float>, 33> tables;
  } cache;
  std::lock_guard<std::mutex> lock(cache.mutex);
  auto& table = cache.tables[lobes];
  if (table.empty()) {
    std::vector<float> weightsByPhase;
    weightsByPhase.reserve(size_t(kSimilarityPhases+1)*2*lobes);
    for (int i=0; i<=kSimilarityPhases; ++i) {
      const auto weights = taps(double(i)/kSimilarityPhases, lobes);
      weightsByPhase.insert(weightsByPhase.end(), weights.begin(), weights.end());
    }
    table.swap(weightsByPhase);
  }
  return table;
}

inline const float* similarityWeights(const float* table, float sample, int center, int lobes) {
  const int phase = int((center-sample)*kSimilarityPhases+.5f);
  return table + size_t(phase)*2*lobes;
}

template <class SrcRow, class DstRow>
void similarityInto(SrcRow srcRow, DstRow dstRow, int w, int h, int channels, bool opaque,
                    const Similarity& m, int lobes, bool opaqueBorder) {
  const int span = w+2*lobes;
  const auto* table = similarityTaps(lobes).data();
  std::vector<float> middle(size_t(span)*h*channels);
  parallel(h, [&](int start, int end) {
    for (int y=start; y<end; ++y) {
      float* row = middle.data()+size_t(y)*span*channels;
      for (int j=0; j<span; ++j) {
        const int x = j-lobes, srcX = reflect101(x,w);
        const float sy = m.yx*x+m.yy*y+m.yOffset;
        const int center = int(std::ceil(sy));
        const float* weights = similarityWeights(table, sy, center, lobes);
        float* out = row+size_t(j)*channels;
        for (int k=0; k<2*lobes; ++k) {
          const float* in = srcRow(reflect101(center-lobes+k,h))+size_t(srcX)*channels;
          for (int c=0; c<channels; ++c) out[c] += weights[k]*in[c];
        }
      }
    }
  });
  parallel(h, [&](int start, int end) {
    for (int y=start; y<end; ++y) {
      const float* row = middle.data()+size_t(y)*span*channels;
      for (int x=0; x<w; ++x) {
        float* out = dstRow(y)+size_t(x)*channels;
        std::fill_n(out, channels, 0.f);
        const float sx = m.xx*x+m.xy*y+m.xOffset, sy = m.yx*sx+m.yy*y+m.yOffset;
        const bool covered = sx>=-.5f && sx<w-.5f && sy>=-.5f && sy<h-.5f;
        if (covered) {
          const int center = int(std::ceil(sx));
          const float* weights = similarityWeights(table, sx, center, lobes);
          for (int k=0; k<2*lobes; ++k) {
            const float* in = row+size_t(center+k)*channels;
            for (int c=0; c<channels; ++c) out[c] += weights[k]*in[c];
          }
        }
        if (opaque) out[3] = covered || opaqueBorder ? 1.f : 0.f;
      }
    }
  });
}

}  // namespace gatelock
