// CUDA path for hosts that pass GPU images (Resolve in CUDA mode). Loads the NVIDIA driver at
// run time (libcuda / nvcuda.dll) and runs the PTX kernels from gatelock_ptx.h: no CUDA toolkit
// or runtime is needed, and without an NVIDIA driver the plugin simply renders on the CPU.
#pragma once
#include "gatelock_similarity.h"
#include "gatelock_ptx.h"
#include <map>
#include <mutex>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define GL_CUDA_API __stdcall
#else
#include <dlfcn.h>
#define GL_CUDA_API
#endif

namespace gatelock {
namespace cuda {

typedef int CUresult;
typedef unsigned long long CUdeviceptr;
typedef struct CUctx_st* CUcontext;
typedef struct CUmod_st* CUmodule;
typedef struct CUfunc_st* CUfunction;
typedef struct CUstream_st* CUstream;
struct Memcpy2D {
  size_t srcXInBytes, srcY;
  int srcMemoryType;
  const void* srcHost;
  CUdeviceptr srcDevice;
  void* srcArray;
  size_t srcPitch;
  size_t dstXInBytes, dstY;
  int dstMemoryType;
  void* dstHost;
  CUdeviceptr dstDevice;
  void* dstArray;
  size_t dstPitch;
  size_t WidthInBytes, Height;
};
constexpr int kHost = 1, kDevice = 2, kPointerContext = 1;

struct Driver {
  bool ok = false;
  std::string error;
  CUresult(GL_CUDA_API* Init)(unsigned) = nullptr;
  CUresult(GL_CUDA_API* CtxGetCurrent)(CUcontext*) = nullptr;
  CUresult(GL_CUDA_API* CtxPushCurrent)(CUcontext) = nullptr;
  CUresult(GL_CUDA_API* CtxPopCurrent)(CUcontext*) = nullptr;
  CUresult(GL_CUDA_API* PointerGetAttribute)(void*, int, CUdeviceptr) = nullptr;
  CUresult(GL_CUDA_API* ModuleLoadData)(CUmodule*, const void*) = nullptr;
  CUresult(GL_CUDA_API* ModuleGetFunction)(CUfunction*, CUmodule, const char*) = nullptr;
  CUresult(GL_CUDA_API* LaunchKernel)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUstream, void**, void**) = nullptr;
  CUresult(GL_CUDA_API* MemAlloc)(CUdeviceptr*, size_t) = nullptr;
  CUresult(GL_CUDA_API* MemFree)(CUdeviceptr) = nullptr;
  CUresult(GL_CUDA_API* MemAllocAsync)(CUdeviceptr*, size_t, CUstream) = nullptr;
  CUresult(GL_CUDA_API* MemFreeAsync)(CUdeviceptr, CUstream) = nullptr;
  CUresult(GL_CUDA_API* Memcpy2DAsync)(const Memcpy2D*, CUstream) = nullptr;
  CUresult(GL_CUDA_API* StreamSynchronize)(CUstream) = nullptr;
  CUresult(GL_CUDA_API* GetErrorString)(CUresult, const char**) = nullptr;
};

inline Driver& driver() {
  static Driver d;
  static std::once_flag once;
  std::call_once(once, [] {
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("nvcuda.dll");
    auto sym = [&](const char* n) { return lib ? reinterpret_cast<void*>(GetProcAddress(lib, n)) : nullptr; };
#else
    void* lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    auto sym = [&](const char* n) { return lib ? dlsym(lib, n) : nullptr; };
#endif
    if (!lib) { d.error = "no NVIDIA driver library"; return; }
#define GL_LOAD(field, name) d.field = reinterpret_cast<decltype(d.field)>(sym(name))
    GL_LOAD(Init, "cuInit"); GL_LOAD(CtxGetCurrent, "cuCtxGetCurrent"); GL_LOAD(CtxPushCurrent, "cuCtxPushCurrent_v2");
    GL_LOAD(CtxPopCurrent, "cuCtxPopCurrent_v2"); GL_LOAD(PointerGetAttribute, "cuPointerGetAttribute");
    GL_LOAD(ModuleLoadData, "cuModuleLoadData"); GL_LOAD(ModuleGetFunction, "cuModuleGetFunction"); GL_LOAD(LaunchKernel, "cuLaunchKernel");
    GL_LOAD(MemAlloc, "cuMemAlloc_v2"); GL_LOAD(MemFree, "cuMemFree_v2"); GL_LOAD(MemAllocAsync, "cuMemAllocAsync");
    GL_LOAD(MemFreeAsync, "cuMemFreeAsync"); GL_LOAD(Memcpy2DAsync, "cuMemcpy2DAsync_v2"); GL_LOAD(StreamSynchronize, "cuStreamSynchronize");
    GL_LOAD(GetErrorString, "cuGetErrorString");
#undef GL_LOAD
    if (!d.Init || !d.CtxGetCurrent || !d.CtxPushCurrent || !d.CtxPopCurrent || !d.PointerGetAttribute || !d.ModuleLoadData ||
        !d.ModuleGetFunction || !d.LaunchKernel || !d.MemAlloc || !d.MemFree || !d.Memcpy2DAsync || !d.StreamSynchronize) {
      d.error = "NVIDIA driver lacks required functions";
      return;
    }
    if (d.Init(0) != 0) { d.error = "cuInit failed"; return; }
    d.ok = true;
  });
  return d;
}

inline void check(CUresult r, const char* what) {
  if (r == 0) return;
  const char* text = nullptr;
  if (driver().GetErrorString) driver().GetErrorString(r, &text);
  throw std::runtime_error(std::string("CUDA ") + what + ": " + (text ? text : std::to_string(r)));
}

// Makes the context that owns `pointer` current for the scope (hosts normally have it current).
struct ContextScope {
  bool pushed = false;
  explicit ContextScope(const void* pointer) {
    Driver& d = driver();
    CUcontext current = nullptr, owner = nullptr;
    d.CtxGetCurrent(&current);
    check(d.PointerGetAttribute(&owner, kPointerContext, CUdeviceptr(pointer)), "pointer context");
    if (owner && owner != current) { check(d.CtxPushCurrent(owner), "push context"); pushed = true; }
  }
  ~ContextScope() {
    if (pushed) { CUcontext c; driver().CtxPopCurrent(&c); }
  }
};

struct Kernels { CUfunction h = nullptr, v = nullptr, init = nullptr, simY = nullptr, simX = nullptr; };
inline Kernels kernels() {
  static std::mutex m;
  static std::map<CUcontext, Kernels> loaded;
  CUcontext ctx = nullptr;
  driver().CtxGetCurrent(&ctx);
  std::lock_guard<std::mutex> lock(m);
  auto it = loaded.find(ctx);
  if (it != loaded.end()) return it->second;
  CUmodule module;
  check(driver().ModuleLoadData(&module, kGateLockPtx), "load PTX");
  Kernels k;
  check(driver().ModuleGetFunction(&k.h, module, "gatelock_h"), "kernel gatelock_h");
  check(driver().ModuleGetFunction(&k.v, module, "gatelock_v"), "kernel gatelock_v");
  check(driver().ModuleGetFunction(&k.init,module,"gatelock_init_opaque"),"kernel opacity initialization");
  check(driver().ModuleGetFunction(&k.simY, module, "fgs_similarity_y"), "kernel fgs_similarity_y");
  check(driver().ModuleGetFunction(&k.simX, module, "fgs_similarity_x"), "kernel fgs_similarity_x");
  loaded[ctx] = k;
  return k;
}

struct TapBlock { float k[64]; };

// src/dst: RGBA float device buffers, rows bottom-up, strides in bytes.
inline void shift(const void* src, void* dst, int w, int h, int srcStride, int dstStride, double dx, double dy, int lobes, void* streamPtr, bool opaqueBorder = true, const Similarity* map = nullptr) {
  Driver& d = driver();
  ContextScope scope(src);
  const Kernels k = kernels();
  CUstream stream = static_cast<CUstream>(streamPtr);
  const int L = lobes, n = 2 * lobes;
  const int ix = int(std::floor(dx)), iy = int(std::floor(dy));
  const auto kx = taps(dx - ix, L), ky = taps(dy - iy, L);
  TapBlock tx{}, ty{};
  std::copy(kx.begin(), kx.end(), tx.k);
  std::copy(ky.begin(), ky.end(), ty.k);
  CUdeviceptr mid = 0;
  const size_t pixelBytes = size_t(w + (map ? n : 0)) * h * 16;
  const size_t tableBytes = map ? similarityTaps(L).size() * sizeof(float) : 0;
  const size_t bytes = pixelBytes + tableBytes + sizeof(int);
  const bool async = d.MemAllocAsync && d.MemFreeAsync && d.MemAllocAsync(&mid, bytes, stream) == 0;
  if (!async) check(d.MemAlloc(&mid, bytes), "allocate");
  CUdeviceptr s = CUdeviceptr(src), o = CUdeviceptr(dst);
  int sStride = srcStride / 4, dStride = dstStride / 4;
  const unsigned threads = 256, blocks = unsigned((w + 255) / 256);
  CUdeviceptr opacity = mid + pixelBytes + tableBytes;
  void* initArgs[]={&opacity};
  int border=opaqueBorder ? 1 : 0;
  void* hArgs[] = {&s, &mid, &w, &h, &sStride, &tx, const_cast<int*>(&n), const_cast<int*>(&L), &opacity};
  int ixv = ix, iyv = iy;
  void* vArgs[] = {&mid, &o, &w, &h, &dStride, &ty, const_cast<int*>(&n), const_cast<int*>(&L), &ixv, &iyv, &opacity, &border};
  try {
    check(d.LaunchKernel(k.init,1,1,1,1,1,1,0,stream,initArgs,nullptr),"initialize opacity");
    if (map) {
      // The tap table lives for the lifetime of the plugin. Upload it on the
      // host's stream into this render's allocation, after the wider scratch rows.
      CUdeviceptr table = mid + pixelBytes;
      Memcpy2D c{};
      c.srcMemoryType = kHost;
      c.srcHost = similarityTaps(L).data();
      c.dstMemoryType = kDevice;
      c.dstDevice = table;
      c.srcPitch = c.dstPitch = c.WidthInBytes = tableBytes;
      c.Height = 1;
      check(d.Memcpy2DAsync(&c, stream), "upload rotation taps");
      struct Params {
        int width, height, srcStride, dstStride, lobes, border, phases;
        Similarity transform;
      } params{w, h, sStride, dStride, L, border, kSimilarityPhases, *map};
      static_assert(sizeof(Params) == 13 * 4, "CUDA rotation parameters");
      void* yArgs[] = {&s, &mid, &params, &opacity, &table};
      void* xArgs[] = {&mid, &o, &params, &opacity, &table};
      check(d.LaunchKernel(k.simY, unsigned((w + n + 255) / 256), unsigned(h), 1, threads, 1, 1, 0, stream, yArgs, nullptr), "launch rotation Y");
      check(d.LaunchKernel(k.simX, blocks, unsigned(h), 1, threads, 1, 1, 0, stream, xArgs, nullptr), "launch rotation X");
    } else {
      check(d.LaunchKernel(k.h, blocks, unsigned(h), 1, threads, 1, 1, 0, stream, hArgs, nullptr), "launch horizontal");
      check(d.LaunchKernel(k.v, blocks, unsigned(h), 1, threads, 1, 1, 0, stream, vArgs, nullptr), "launch vertical");
    }
  } catch (...) {
    if (async) d.MemFreeAsync(mid, stream); else { d.StreamSynchronize(stream); d.MemFree(mid); }
    throw;
  }
  if (async) check(d.MemFreeAsync(mid, stream), "free");
  else { check(d.StreamSynchronize(stream), "synchronize"); check(d.MemFree(mid), "free"); }
}

// Copy a top-down rectangle of an RGBA device image (rows bottom-up) to the host, top-down.
inline void readRect(const void* src, int h, int stride, int x0, int y0, int rw, int rh, float* out, void* streamPtr) {
  Driver& d = driver();
  ContextScope scope(src);
  CUstream stream = static_cast<CUstream>(streamPtr);
  std::vector<float> rows(size_t(rw) * rh * 4);
  Memcpy2D c{};
  c.srcMemoryType = kDevice;
  c.srcDevice = CUdeviceptr(src);
  c.srcPitch = size_t(stride);
  c.srcXInBytes = size_t(x0) * 16;
  c.srcY = size_t(h - (y0 + rh));  // bottom-up buffer row of the rectangle's last top-down row
  c.dstMemoryType = kHost;
  c.dstHost = rows.data();
  c.dstPitch = size_t(rw) * 16;
  c.WidthInBytes = size_t(rw) * 16;
  c.Height = size_t(rh);
  check(d.Memcpy2DAsync(&c, stream), "copy probe strip");
  check(d.StreamSynchronize(stream), "synchronize probe strip");
  for (int r = 0; r < rh; ++r)  // flip to top-down
    std::copy(rows.begin() + size_t(rh - 1 - r) * rw * 4, rows.begin() + size_t(rh - r) * rw * 4, out + size_t(r) * rw * 4);
}

// Device-to-device copy of a whole RGBA image (for frames passed through unchanged).
inline void copy(const void* src, void* dst, int w, int h, int srcStride, int dstStride, void* streamPtr) {
  Driver& d = driver();
  ContextScope scope(src);
  Memcpy2D c{};
  c.srcMemoryType = kDevice;
  c.srcDevice = CUdeviceptr(src);
  c.srcPitch = size_t(srcStride);
  c.dstMemoryType = kDevice;
  c.dstDevice = CUdeviceptr(dst);
  c.dstPitch = size_t(dstStride);
  c.WidthInBytes = size_t(w) * 16;
  c.Height = size_t(h);
  check(d.Memcpy2DAsync(&c, static_cast<CUstream>(streamPtr)), "copy image");
}

}  // namespace cuda
}  // namespace gatelock
