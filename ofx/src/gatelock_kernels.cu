// GateLock CUDA kernels: the same separable windowed-sinc shift as gatelock_core.h shiftInto(),
// on RGBA float buffers with rows bottom-up (OFX order). Compiled to PTX by tools/build_ptx.py
// and loaded through the driver at run time, so neither the build nor the user needs a CUDA
// toolkit.
struct Taps { float k[64]; };

__device__ __forceinline__ int reflect101(int i, int n) {
  if (n == 1) return 0;
  const int period = 2 * n - 2;
  i %= period;
  if (i < 0) i += period;
  return i < n ? i : period-i;
}

extern "C" __global__ void gatelock_init_opaque(int* opaque) { *opaque=1; }

// Horizontal: mid(x, r) = sum_k taps[k] * src(reflect(x - L + k), r), in source columns.
extern "C" __global__ void gatelock_h(const float* src, float* mid, int w, int h, int srcStride, Taps t, int n, int L, int* opaque) {
  const int x = blockIdx.x * blockDim.x + threadIdx.x, r = blockIdx.y;
  if (x >= w || r >= h) return;
  const float* row = src + (size_t)r * srcStride;
  if(row[x*4+3]!=1.f) atomicExch(opaque,0);
  float4 a = make_float4(0.f, 0.f, 0.f, 0.f);
  for (int k = 0; k < n; ++k) {
    const float* p = row + 4*reflect101(x - L + k, w);
    const float4 v = make_float4(p[0], p[1], p[2], p[3]);
    const float c = t.k[k];
    a.x += c * v.x; a.y += c * v.y; a.z += c * v.z; a.w += c * v.w;
  }
  reinterpret_cast<float4*>(mid)[(size_t)r * w + x] = a;
}

// Vertical, then the whole-pixel move. y is the top-down row; uncovered pixels are black.
extern "C" __global__ void gatelock_v(const float* mid, float* dst, int w, int h, int dstStride, Taps t, int n, int L, int ix, int iy, const int* opaque, int opaqueBorder) {
  const int x = blockIdx.x * blockDim.x + threadIdx.x, r = blockIdx.y;
  if (x >= w || r >= h) return;
  const int y = h - 1 - r, sx = x - ix, sy = y - iy;
  float* out = dst + (size_t)r * dstStride + x*4;
  if (sx < 0 || sx >= w || sy < 0 || sy >= h) { out[0]=out[1]=out[2]=0.f; out[3]=opaqueBorder && *opaque ? 1.f : 0.f; return; }
  const float4* m = reinterpret_cast<const float4*>(mid);
  float4 a = make_float4(0.f, 0.f, 0.f, 0.f);
  for (int k = 0; k < n; ++k) {
    const int ty = reflect101(sy - L + k, h);
    const float4 v = m[(size_t)(h - 1 - ty) * w + sx];
    const float c = t.k[k];
    a.x += c * v.x; a.y += c * v.y; a.z += c * v.z; a.w += c * v.w;
  }
  out[0]=a.x; out[1]=a.y; out[2]=a.z; out[3]=*opaque ? 1.f : a.w;
}

// Inverse rotation and scale, decomposed into two one-dimensional filters.
// x and y are top-down pixel centres. The host's RGBA rows are bottom-up.
struct SimilarityParams {
  int w, h, srcStride, dstStride, lobes, border, phases;
  float xx, xy, xOffset, yx, yy, yOffset;
};

extern "C" __global__ void fgs_similarity_y(const float* src, float4* mid, SimilarityParams p,
                                            int* opaque, const float* table) {
  const int j = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y;
  const int n = 2 * p.lobes, span = p.w + n;
  if (j >= span || y >= p.h) return;
  const int x = j - p.lobes, srcX = reflect101(x, p.w);
  if (x >= 0 && x < p.w && src[(size_t)y * p.srcStride + 4*x + 3] != 1.f) atomicExch(opaque, 0);
  const float sy = p.yx*x + p.yy*y + p.yOffset;
  const int center = int(ceilf(sy)), phase = int((center - sy) * p.phases + .5f);
  const float* weights = table + phase * n;
  float4 a = make_float4(0.f, 0.f, 0.f, 0.f);
  for (int k = 0; k < n; ++k) {
    const int row = p.h - 1 - reflect101(center - p.lobes + k, p.h);
    const float* v = src + (size_t)row * p.srcStride + 4*srcX;
    const float c = weights[k];
    a.x += c*v[0]; a.y += c*v[1]; a.z += c*v[2]; a.w += c*v[3];
  }
  mid[(size_t)y * span + j] = a;
}

extern "C" __global__ void fgs_similarity_x(const float4* mid, float* dst, SimilarityParams p,
                                            const int* opaque, const float* table) {
  const int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y;
  if (x >= p.w || y >= p.h) return;
  const int n = 2 * p.lobes;
  const float sx = p.xx*x + p.xy*y + p.xOffset, sy = p.yx*sx + p.yy*y + p.yOffset;
  const bool covered = sx >= -.5f && sx < p.w - .5f && sy >= -.5f && sy < p.h - .5f;
  float4 a = make_float4(0.f, 0.f, 0.f, 0.f);
  if (covered) {
    const int center = int(ceilf(sx)), phase = int((center - sx) * p.phases + .5f);
    const float* weights = table + phase * n;
    const float4* row = mid + (size_t)y * (p.w + n) + center;
    for (int k = 0; k < n; ++k) {
      const float4 v = row[k];
      const float c = weights[k];
      a.x += c*v.x; a.y += c*v.y; a.z += c*v.z; a.w += c*v.w;
    }
  }
  if (*opaque) a.w = covered || p.border ? 1.f : 0.f;
  float* out = dst + (size_t)(p.h - 1 - y) * p.dstStride + 4*x;
  out[0] = a.x; out[1] = a.y; out[2] = a.z; out[3] = a.w;
}
