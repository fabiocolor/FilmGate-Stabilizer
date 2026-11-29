// Time the 4K shift: bench [width height channels]
#include "../src/gatelock_core.h"
#include <chrono>
#include <iostream>
int main(int argc, char** argv) {
  const int w = argc > 1 ? std::atoi(argv[1]) : 4096, h = argc > 2 ? std::atoi(argv[2]) : 3072, c = argc > 3 ? std::atoi(argv[3]) : 4;
  std::vector<float> src(size_t(w) * h * c), dst(src.size());
  for (size_t i = 0; i < src.size(); ++i) src[i] = float((i * 2654435761u) % 1000) / 1000.f;
  auto row = [&](std::vector<float>& v) { return [&v, w, c](int y) { return v.data() + size_t(y) * w * c; }; };
  double best = 1e9;
  for (int k = 0; k < 5; ++k) {
    auto t = std::chrono::steady_clock::now();
    gatelock::shiftInto(row(src), row(dst), w, h, c, 3, c == 4, 0.3, -1.6, 32);
    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count());
  }
  std::cout << w << "x" << h << "x" << c << " shift: " << best << " s/frame (best of 5)\n";
}
