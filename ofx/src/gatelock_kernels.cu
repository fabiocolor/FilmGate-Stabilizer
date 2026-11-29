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
