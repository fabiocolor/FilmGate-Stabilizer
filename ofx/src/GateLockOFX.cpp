// FilmGate Stabilizer OFX plugin. It measures gate weave itself, from the frame edges or the
// perforations of each frame compared with a reference frame (fgs_live.h), and removes it with a
// 32-lobe windowed-sinc shift, in any OFX host (Resolve's Edit, Color and Fusion pages, Nuke).
// Optionally it applies a tracking file from the command-line analyzer instead; it then identifies
// which tracking frame each host frame is by matching gate borders and picture content.
#include "ofxImageEffect.h"
#include "ofxMessage.h"
#include "ofxProperty.h"
#include "gatelock_core.h"
#include "gatelock_cuda.h"
#include "gatelock_metal.h"
#include "gatelock_similarity.h"
#include "fgs_live.h"
#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <limits>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <sys/stat.h>

#ifndef GATELOCK_VERSION
#define GATELOCK_VERSION "dev"
#endif

namespace {
using namespace gatelock;

OfxHost* host = nullptr;
OfxImageEffectSuiteV1* fx = nullptr;
OfxPropertySuiteV1* prop = nullptr;
OfxParameterSuiteV1* params = nullptr;
OfxMessageSuiteV2* messages = nullptr;
std::string hostName = "unknown host";

struct Error : std::runtime_error {
  OfxStatus status;
  Error(OfxStatus s, const std::string& m) : std::runtime_error(m), status(s) {}
};
void check(OfxStatus s, const char* what) {
  if (s != kOfxStatOK) throw Error(s, std::string(what) + " (OFX status " + std::to_string(s) + ")");
}
void require(bool ok, const std::string& what) {
  if (!ok) throw Error(kOfxStatErrFormat, what);
}
std::string getString(OfxPropertySetHandle p, const char* k, int i = 0) {
  char* v = nullptr;
  check(prop->propGetString(p, k, i, &v), k);
  return v ? v : "";
}
double getDouble(OfxPropertySetHandle p, const char* k, int i = 0) {
  double v = 0;
  check(prop->propGetDouble(p, k, i, &v), k);
  return v;
}
void setString(OfxPropertySetHandle p, const char* k, const char* v, int i = 0) { check(prop->propSetString(p, k, i, v), k); }
void setInt(OfxPropertySetHandle p, const char* k, int v, int i = 0) { check(prop->propSetInt(p, k, i, v), k); }
OfxPropertySetHandle effectProps(OfxImageEffectHandle e) {
  OfxPropertySetHandle p;
  check(fx->getPropertySet(e, &p), "effect properties");
  return p;
}

// ---------------------------------------------------------------- log
std::mutex logMutex;
std::string logPath() {
  if (const char* v = std::getenv("FGS_OFX_LOG")) return std::strcmp(v, "off") ? v : "";
  if (const char* v = std::getenv("GATELOCK_OFX_LOG")) return std::strcmp(v, "off") ? v : "";
  const char* dir = std::getenv("TMPDIR");
  if (!dir) dir = std::getenv("TEMP");
  if (!dir) dir = "/tmp";
  return std::string(dir) + "/film-gate-stabilizer-ofx.log";
}
void logLine(const char* format, ...) {
  const std::string path = logPath();
  if (path.empty()) return;
  char text[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof text, format, args);
  va_end(args);
  std::lock_guard<std::mutex> lock(logMutex);
  std::time_t now = std::time(nullptr);
  char stamp[32];
  std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", std::localtime(&now));
  if (FILE* f = std::fopen(path.c_str(), "a")) {
    std::fprintf(f, "%s %s\n", stamp, text);
    std::fclose(f);
  }
}

// ---------------------------------------------------------------- analysis cache
struct Cached {
  std::shared_ptr<const Analysis> analysis;
  std::string bytes;
};
std::mutex cacheMutex;
std::map<std::string, Cached> cache;
// Hosts pass file paths as UTF-8. On Windows a narrow path is read in the system code
// page, so a folder such as "Películas" would not open; convert to UTF-16 there.
bool readFile(const std::string& path, std::string& bytes) {
#ifdef _WIN32
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
  std::wstring wide(n > 0 ? size_t(n) : 0, L'\0');
  FILE* f = n > 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, &wide[0], n) > 0
                ? _wfopen(wide.c_str(), L"rb") : nullptr;
  if (!f) f = std::fopen(path.c_str(), "rb");  // a host that passes the system code page
#else
  FILE* f = std::fopen(path.c_str(), "rb");
#endif
  if (!f) return false;
  bytes.clear();
  char buffer[65536];
  for (size_t got; (got = std::fread(buffer, 1, sizeof buffer, f)) > 0;) bytes.append(buffer, got);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  return ok;
}

std::shared_ptr<const Analysis> loadAnalysis(const std::string& path) {
  // CopyFile on Windows can preserve both size and last-write time. Compare the
  // actual bytes so an externally replaced analysis cannot reuse stale shifts.
  std::string bytes;
  require(readFile(path, bytes), "Cannot find the tracking data file " + path);
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(path);
    if (it != cache.end() && it->second.bytes == bytes) return it->second.analysis;
  }
  std::istringstream snapshot(bytes);
  auto a = std::make_shared<const Analysis>(readAnalysis(snapshot, path));
  std::lock_guard<std::mutex> lock(cacheMutex);
  if (cache.size() >= 16 && !cache.count(path)) cache.erase(cache.begin());
  cache[path] = {a, bytes};
  logLine("loaded %s: %zu frames, %dx%d", path.c_str(), a->frames.size(), a->width, a->height);
  return a;
}

// Resolve's GPU render extension (ofxGPURender.h in Resolve's SDK).
#define kGateLockCudaRenderSupported "OfxImageEffectPropCudaRenderSupported"
#define kGateLockCudaEnabled "OfxImageEffectPropCudaEnabled"
#define kGateLockCudaStreamSupported "OfxImageEffectPropCudaStreamSupported"
#define kGateLockCudaStream "OfxImageEffectPropCudaStream"

// Set for the duration of a render on its thread: whether host images are CUDA device buffers.
struct RenderGpu {
  bool cuda = false;
  bool metal = false;
  void* stream = nullptr;
};
thread_local RenderGpu renderGpu;
struct Canvas { bool enabled = false; int bounds[4] = {}; };
thread_local Canvas renderCanvas;

bool isNuke() {
  std::string name=hostName;
  std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return char(std::tolower(c));});
  return name.find("nuke")!=std::string::npos;
}

bool projectRectangle(OfxImageEffectHandle e, double rect[4]) {
  if (!isNuke()) return false;
  double size[2], offset[2] = {0,0};
  auto p = effectProps(e);
  if (prop->propGetDoubleN(p, kOfxImageEffectPropProjectSize, 2, size) != kOfxStatOK) return false;
  prop->propGetDoubleN(p, kOfxImageEffectPropProjectOffset, 2, offset);
  if (!std::isfinite(size[0]) || !std::isfinite(size[1]) || size[0] <= 0 || size[1] <= 0) return false;
  rect[0]=offset[0]; rect[1]=offset[1]; rect[2]=offset[0]+size[0]; rect[3]=offset[1]+size[1];
  return true;
}

bool isDustBuster() {
  return hostName == "Dustbuster";
}

// Resolve does not show an effect's persistent messages, so a read-only Status line in the
// Inspector says what the effect follows, or why it leaves the clip as it is.
bool isResolve() {
  return hostName.find("DaVinciResolve") != std::string::npos || hostName.find("DaVinci Resolve") != std::string::npos;
}

template<class Sample>
void unpackRow(const char* input, float* output, size_t count) {
  constexpr float maxValue = float(std::numeric_limits<Sample>::max());
  for (size_t i = 0; i < count; ++i) {
    Sample sample;
    std::memcpy(&sample, input + i * sizeof(sample), sizeof(sample));
    output[i] = float(sample) / maxValue;
  }
}

template<class Sample>
void packRow(const float* input, char* output, size_t count) {
  constexpr double maxValue = std::numeric_limits<Sample>::max();
  for (size_t i = 0; i < count; ++i) {
    const double value = std::isfinite(input[i]) ? std::clamp(double(input[i]), 0.0, 1.0) : 0.0;
    const Sample sample = static_cast<Sample>(std::lround(value * maxValue));
    std::memcpy(output + i * sizeof(sample), &sample, sizeof(sample));
  }
}

// ---------------------------------------------------------------- images
struct Image {
  OfxPropertySetHandle handle = nullptr;
  char* data = nullptr;
  int bounds[4] = {0, 0, 0, 0};
  int rowBytes = 0, channels = 0;
  bool gpu = false;  // data is a CUDA device pointer (RGBA, rows bottom-up)
  std::vector<float> canvasPixels;
  std::vector<float> unpackedPixels;
  char* packedOutput = nullptr;
  int packedRowBytes = 0, packedSampleBytes = 0;
  Image(OfxImageClipHandle clip, double time, bool output = false) : gpu(renderGpu.cuda || renderGpu.metal) {
    check(fx->clipGetImage(clip, time, nullptr, &handle), "fetch image");
    try {
      require(handle != nullptr, "host returned no image");
      const std::string depth = getString(handle, kOfxImageEffectPropPixelDepth);
      const std::string c = getString(handle, kOfxImageEffectPropComponents);
      channels = c == kOfxImageComponentRGBA ? 4 : c == kOfxImageComponentRGB ? 3 : 0;
      require(channels > 0, "RGB or RGBA images required");
      check(prop->propGetIntN(handle, kOfxImagePropBounds, 4, bounds), "image bounds");
      check(prop->propGetInt(handle, kOfxImagePropRowBytes, 0, &rowBytes), "row bytes");
      void* p = nullptr;
      check(prop->propGetPointer(handle, kOfxImagePropData, 0, &p), "image data");
      data = static_cast<char*>(p);
      require(data && width() > 0 && height() > 0, "empty image");
      if (std::getenv("FGS_OFX_TRACE_IMAGES") || std::getenv("GATELOCK_OFX_TRACE_IMAGES"))
        logLine("%s image %.3f raw bounds %d %d %d %d stride %d (%s, %s)",
                output ? "output" : "source", time, bounds[0], bounds[1], bounds[2], bounds[3], rowBytes, depth.c_str(), c.c_str());
      int sampleBytes = depth == kOfxBitDepthFloat ? sizeof(float) : 0;
      if (isDustBuster() && !gpu) {
        if (depth == kOfxBitDepthByte) sampleBytes = sizeof(uint8_t);
        if (depth == kOfxBitDepthShort) sampleBytes = sizeof(uint16_t);
      }
      require(sampleBytes > 0, "unsupported image depth: " + depth);
      const auto samples = static_cast<long long>(width()) * channels;
      const auto stride = std::abs(static_cast<long long>(rowBytes));
      require(stride >= samples * sampleBytes && rowBytes % sampleBytes == 0, "invalid image stride");
      require(!gpu || channels == 4, "GPU images must be RGBA");
      require(!gpu || rowBytes > 0, "GPU images require a positive stride");
      // Resolve Edit/Color leave the image-field string empty for progressive images.
      // Match Deflicker admission; explicit upper/lower/both image fields remain refused.
      char* field = nullptr;
      if (prop->propGetString(handle, kOfxImagePropField, 0, &field) == kOfxStatOK && field)
        require(!*field || !std::strcmp(field, kOfxImageFieldNone), std::string("fielded input images are unsupported: ")+field);
      if (sampleBytes != sizeof(float)) {
        require(samples * sizeof(float) <= std::numeric_limits<int>::max(), "image row too wide");
        const auto rowSamples = static_cast<size_t>(samples);
        unpackedPixels.resize(rowSamples * height());
        if (output) {
          packedOutput = data;
          packedRowBytes = rowBytes;
          packedSampleBytes = sampleBytes;
        } else {
          for (int y = 0; y < height(); ++y) {
            const char* input = data + static_cast<long long>(y) * rowBytes;
            float* target = unpackedPixels.data() + size_t(y) * rowSamples;
            if (sampleBytes == 1) unpackRow<uint8_t>(input, target, rowSamples);
            else unpackRow<uint16_t>(input, target, rowSamples);
          }
        }
        data = reinterpret_cast<char*>(unpackedPixels.data());
        rowBytes = static_cast<int>(samples * sizeof(float));
      }
      if (renderCanvas.enabled && !gpu && output) {
        // The declared Nuke region includes a guard pixel. Initialize it too.
        for (int y=0; y<height(); ++y) std::fill(row(y),row(y)+size_t(width())*channels,0.f);
      }
      if (renderCanvas.enabled && !gpu && !std::equal(bounds,bounds+4,renderCanvas.bounds)) {
        const int* frame = renderCanvas.bounds;
        const bool contains = bounds[0]<=frame[0] && bounds[1]<=frame[1] && bounds[2]>=frame[2] && bounds[3]>=frame[3];
        if (contains) {
          data += static_cast<long long>(frame[1]-bounds[1])*rowBytes + static_cast<long long>(frame[0]-bounds[0])*channels*4;
        } else {
          require(!output, "Nuke supplied a partial output image for a full-frame render");
          const int w=frame[2]-frame[0], h=frame[3]-frame[1];
          canvasPixels.assign(size_t(w)*h*channels,0.f);
          for (int y=std::max(bounds[1],frame[1]); y<std::min(bounds[3],frame[3]); ++y) {
            const float* source=reinterpret_cast<const float*>(data+static_cast<long long>(y-bounds[1])*rowBytes);
            float* target=canvasPixels.data()+size_t(y-frame[1])*w*channels;
            for (int x=std::max(bounds[0],frame[0]); x<std::min(bounds[2],frame[2]); ++x)
              std::copy(source+size_t(x-bounds[0])*channels,source+size_t(x-bounds[0]+1)*channels,target+size_t(x-frame[0])*channels);
          }
          data=reinterpret_cast<char*>(canvasPixels.data()); rowBytes=w*channels*4;
        }
        std::copy(frame,frame+4,bounds);
      }
    } catch (...) {
      if (handle) fx->clipReleaseImage(handle);
      throw;
    }
  }
  void storeOutput(const int window[4]) const {
    if (!packedOutput) return;
    const auto stride = static_cast<size_t>(width()) * channels;
    const auto start = size_t(window[0] - bounds[0]) * channels;
    const auto count = size_t(window[2] - window[0]) * channels;
    for (int y = window[1] - bounds[1]; y < window[3] - bounds[1]; ++y) {
      const float* input = unpackedPixels.data() + size_t(y) * stride + start;
      char* target = packedOutput + static_cast<long long>(y) * packedRowBytes + start * packedSampleBytes;
      if (packedSampleBytes == 1) packRow<uint8_t>(input, target, count);
      else packRow<uint16_t>(input, target, count);
    }
  }
  ~Image() {
    if (handle) fx->clipReleaseImage(handle);
  }
  Image(const Image&) = delete;
  Image& operator=(const Image&) = delete;
  int width() const { return bounds[2] - bounds[0]; }
  int height() const { return bounds[3] - bounds[1]; }
  // OFX rows run bottom-up; `row` takes a top-down row number.
  float* row(int topdown) const { return reinterpret_cast<float*>(data + (long long)(height() - 1 - topdown) * rowBytes); }
};

// Luma at top-down pixels of a host image, read on demand (the probe reads only a few strips).
struct LumaView {
  const Image& im;
  int width, height;
  explicit LumaView(const Image& i) : im(i), width(i.width()), height(i.height()) {}
  float at(int x, int y) const {
    const float* p = im.row(y) + size_t(x) * im.channels;
    return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
  }
};

// ---------------------------------------------------------------- instances
struct Lock {
  bool locked = false;
  long offset = 0;
  double bias[4] = {0, 0, 0, 0};
  std::string path;
  std::shared_ptr<const Analysis> analysis;
};
// Live tracking state: the frame edges or perforation strip found on the reference frame, and
// the measured correction of every frame seen so far (NaN where an axis could not be measured).
struct LiveKey {
  long reference = 0; int track = 0, perfSide = 0, edges = 0, radius = 0, width = 0, height = 0;
  bool operator==(const LiveKey& o) const {
    return reference == o.reference && track == o.track && perfSide == o.perfSide && edges == o.edges && radius == o.radius &&
           width == o.width && height == o.height;
  }
};
struct LiveState {
  bool ready = false;
  LiveKey key;
  fgs::Geometry geometry;
  fgs::EdgeSet reference;
  fgs::Strip strip;
  mutable std::map<long, std::array<fgs::Reading, 2>> measured;  // guarded by Instance::mutex
};
struct Instance {
  OfxImageClipHandle source = nullptr, output = nullptr;
  OfxParamHandle analysis = nullptr, matching = nullptr, offset = nullptr, lobes = nullptr, opaqueBorder = nullptr;
  OfxParamHandle track = nullptr, perfSide = nullptr, edge[4] = {nullptr, nullptr, nullptr, nullptr}, axes = nullptr,
                 reference = nullptr, search = nullptr, strength = nullptr, fillGaps = nullptr, status = nullptr;
  std::string lastStatus, lastMessage;  // guarded by mutex
  std::shared_ptr<LiveState> live;  // replaced, never edited in place, so renders can share it
  std::mutex mutex;  // guards `lock` only; never held while the host is asked for images
  Lock lock;
  bool needNeighbours = false;  // the picture is altered: matching needs the frames around
  bool loggedFirst = false;
};
Instance& instance(OfxImageEffectHandle e) {
  void* p = nullptr;
  check(prop->propGetPointer(effectProps(e), kOfxPropInstanceData, 0, &p), "instance data");
  require(p != nullptr, "missing instance data");
  return *static_cast<Instance*>(p);
}

// Thumbnails (Resolve renders 312x176 timeline thumbnails through effects) can see a
// different picture from the viewer; only renders at least this wide update the Status line.
thread_local bool statusFromThisRender = true;
const char* const kStatusDefault = "Shown after a frame is rendered";
// Clip-level state only (what is followed, or why nothing is): never per frame, so a host
// that re-renders after a parameter change does not keep re-rendering.
void status(OfxImageEffectHandle e, const std::string& text) {
  void* p = nullptr;
  if (!params || !params->paramSetValue || prop->propGetPointer(effectProps(e), kOfxPropInstanceData, 0, &p) != kOfxStatOK || !p) return;
  Instance& in = *static_cast<Instance*>(p);
  if (!in.status || !statusFromThisRender) return;
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    if (in.lastStatus == text) return;
    in.lastStatus = text;
  }
  params->paramSetValue(in.status, text.c_str());
}
// `brief` (about 30 characters, what fits the Inspector) replaces the Status line; empty
// leaves it, for messages about one frame.
void message(OfxImageEffectHandle e, const char* type, const std::string& text, const std::string& brief) {
  if (messages && messages->setPersistentMessage) messages->setPersistentMessage(e, type, "", "%s", text.c_str());
  void* p = nullptr;
  bool changed = true;
  if (prop->propGetPointer(effectProps(e), kOfxPropInstanceData, 0, &p) == kOfxStatOK && p) {
    Instance& in = *static_cast<Instance*>(p);
    std::lock_guard<std::mutex> guard(in.mutex);
    changed = in.lastMessage != text;
    in.lastMessage = text;
  }
  if (changed) logLine("message: %s", text.c_str());
  if (!brief.empty()) status(e, brief);
}
void clearMessage(OfxImageEffectHandle e) {
  if (messages && messages->clearPersistentMessage) messages->clearPersistentMessage(e);
}

void scaledGeometry(const Analysis& a, double s, int gate[4], double centers[4], int& radius) {
  for (int k = 0; k < 4; ++k) {
    gate[k] = int(std::lround(a.gate[k] * s));
    centers[k] = a.centers[k] * s;
  }
  radius = std::max(4, int(std::lround(a.radius * s)));
}

// Luma from host-side copies of the probe strips of a GPU image.
struct StripsView {
  struct Rect { int x0, y0, w, h; std::vector<float> rgba; };
  std::vector<Rect> rects;
  int width, height;
  float at(int x, int y) const {
    for (const auto& r : rects)
      if (x >= r.x0 && x < r.x0 + r.w && y >= r.y0 && y < r.y0 + r.h) {
        const float* p = &r.rgba[(size_t(y - r.y0) * r.w + (x - r.x0)) * 4];
        return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
      }
    return 0.f;  // never reached: the strips cover every pixel the probe reads
  }
};

std::array<double, 4> probeImage(const Image& im, const Analysis& a, double s) {
  int gate[4], radius;
  double centers[4];
  scaledGeometry(a, s, gate, centers, radius);
  std::array<double, 4> out;
  if (!im.gpu) {
    probe(LumaView(im), gate, centers, a.bright, radius, out.data());
  } else {
    // Copy only the rectangles probe() reads (same geometry as in gatelock_core.h).
    StripsView view{{}, im.width(), im.height()};
    for (int side = 0; side < 4; ++side) {
      const bool vertical = side < 2;
      const int c = int(std::lround(centers[side]));
      const int start = vertical ? gate[1] : gate[0], end = vertical ? gate[3] : gate[2];
      const int lo = start + (end - start) / 5, hi = end - (end - start) / 5;
      const int limit = vertical ? im.width() : im.height(), cross = vertical ? im.height() : im.width();
      if (c - radius < 0 || c + radius + 5 > limit || hi <= lo || lo < 0 || hi > cross) continue;
      StripsView::Rect r{vertical ? c - radius : lo, vertical ? lo : c - radius, vertical ? 2 * radius + 5 : hi - lo,
                         vertical ? hi - lo : 2 * radius + 5, {}};
      r.rgba.resize(size_t(r.w) * r.h * 4);
      (renderGpu.metal ? metal::readRect : cuda::readRect)(im.data, im.height(), im.rowBytes, r.x0, r.y0, r.w, r.h, r.rgba.data(), renderGpu.stream);
      view.rects.push_back(std::move(r));
    }
    probe(view, gate, centers, a.bright, radius, out.data());
  }
  for (auto& v : out) v /= s;  // compare in analysis pixels
  return out;
}

std::vector<float> contentImage(const Image& im, const Analysis& a, double scale, double dx, double dy) {
  // Probe bias is only a location for checking content; it never changes the
  // correction. Snap near-integer bias to avoid a grade's small edge-profile bias.
  if (std::abs(dx-std::round(dx)) < .1) dx = std::round(dx);
  if (std::abs(dy-std::round(dy)) < .1) dy = std::round(dy);
  std::vector<float> samples;
  std::map<int, std::vector<float>> bands;
  for (const auto& point : contentPoints(a)) {
    const double x = (point[0]+.5+dx)*scale-.5, y = (point[1]+.5+dy)*scale-.5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    if (x0 < 0 || y0 < 0 || x0 >= im.width() || y0 >= im.height()) return {};
    const int x1 = std::min(x0+1, im.width()-1), y1 = std::min(y0+1, im.height()-1);
    if (im.gpu && !bands.count(y0)) {
      auto& band = bands[y0]; band.resize(size_t(im.width())*(y1-y0+1)*4);
      (renderGpu.metal ? metal::readRect : cuda::readRect)(im.data, im.height(), im.rowBytes, 0, y0, im.width(), y1-y0+1, band.data(), renderGpu.stream);
    }
    auto pixel = [&](int px, int py, int c) {
      return im.gpu ? bands[y0][(size_t(py-y0)*im.width()+px)*4+c] : im.row(py)[size_t(px)*im.channels+c];
    };
    const double fx=x-x0, fy=y-y0;
    for (int c=0; c<3; ++c)
      samples.push_back(float((1-fy)*((1-fx)*pixel(x0,y0,c)+fx*pixel(x1,y0,c))+
                                  fy*((1-fx)*pixel(x0,y1,c)+fx*pixel(x1,y1,c))));
  }
  return samples;
}

void copyThrough(const Image& src, const Image& dst) {
  if (src.gpu) {
    (renderGpu.metal ? metal::copy : cuda::copy)(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, renderGpu.stream);
    return;
  }
  const int w = std::min(src.width(), dst.width()), h = std::min(src.height(), dst.height());
  const int c = std::min(src.channels, dst.channels);
  parallel(h, [&](int a, int b) {
    for (int y = a; y < b; ++y) {
      const float* s = src.row(y);
      float* d = dst.row(y);
      for (int x = 0; x < w; ++x)
        for (int k = 0; k < dst.channels; ++k) d[size_t(x) * dst.channels + k] = k < c ? s[size_t(x) * src.channels + k] : 1.f;
    }
  });
}

// Which analysis frame `time` is. Returns -1 when it cannot be matched (the frame passes through).
long resolveIndex(OfxImageEffectHandle, Instance& in, const std::shared_ptr<const Analysis>& analysis, const std::string& path, double time,
                  const Image& current, double s, std::string& note) {
  const Analysis& a = *analysis;
  int mode = 0, offset = 0;
  check(params->paramGetValueAtTime(in.matching, time, &mode), "matching");
  check(params->paramGetValueAtTime(in.offset, time, &offset), "offset");
  const long t = std::lround(time);
  if (mode == 1) {  // Frame offset: analysis frame number = host frame + offset
    for (size_t i = 0; i < a.frames.size(); ++i)
      if (a.frames[i].frame == t + offset) return long(i);
    note = "no analysis frame " + std::to_string(t + offset) + " (host frame " + std::to_string(t) + " + offset)";
    return -1;
  }
  if (a.frames.front().content.empty()) {
    note = a.hasSimilarity ? "select Use Frame Numbers for exterior-mark rotate-and-scale tracking" :
                            "automatic matching needs a version-2 analysis with picture-content samples; regenerate the analysis";
    return -1;
  }
  Lock lock;
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    lock = in.lock;
  }
  const auto here = probeImage(current, a, s);
  auto photoError = [&](long index) {
    double bias[2] = {0,0};
    for (int axis = 0; axis < 2; ++axis) {
      int count = 0;
      for (int k = axis*2; k < axis*2+2; ++k)
        if (std::isfinite(here[k]) && std::isfinite(a.frames[size_t(index)].probe[k])) {
          bias[axis] += here[k]-a.frames[size_t(index)].probe[k]; ++count;
        }
      if (count) bias[axis] /= count;
    }
    double error = contentError(a.frames[size_t(index)].content, contentImage(current, a, s, bias[0], bias[1]));
    if (error > kContentTolerance && std::abs(bias[0]) < .75 && std::abs(bias[1]) < .75)
      error = std::min(error, contentError(a.frames[size_t(index)].content, contentImage(current, a, s, 0, 0)));
    return error;
  };
  auto verified = [&](long index) {
    const double error = photoError(index);
    if (error <= kContentTolerance) return true;
    note = "picture content does not verify the gate-edge match (possibly blended or foreign input)";
    logLine("frame %ld refused analysis frame %d: content residual %.6f", t, a.frames[size_t(index)].frame, error);
    return false;
  };
  int readable = 0;
  for (double v : here) readable += std::isfinite(v);
  if (readable < 2) {
    note = "the current picture has fewer than two readable gate edges";
    return -1;
  }
  // A reverse, freeze, cut or retime can change mapping on every frame. Test the
  // current picture before considering a cached sequential offset.
  long direct = identify(a, here);
  if (direct < 0) {
    // Resolve edge-probe collisions with independent picture samples. Frame
    // numbers and a cached sequential offset cannot break an identity tie.
    double best = 1e30, second = 1e30;
    long candidate = -1;
    for (size_t i = 0; i < a.frames.size(); ++i) {
      int sides = 0; double edgeError = 0;
      for (int k = 0; k < 4; ++k) if (std::isfinite(here[k]) && std::isfinite(a.frames[i].probe[k])) {
        ++sides; edgeError = std::max(edgeError, std::abs(here[k]-a.frames[i].probe[k]));
      }
      if (sides < 3 || edgeError > .03) continue;
      const double error = photoError(long(i));
      if (error < best) { second = best; best = error; candidate = long(i); }
      else second = std::min(second, error);
    }
    if (candidate >= 0 && best <= kContentTolerance && second >= std::max(2*kContentTolerance, best+kContentTolerance)) direct = candidate;
  }
  if (direct >= 0) {
    if (!verified(direct)) return -1;
    std::lock_guard<std::mutex> guard(in.mutex);
    in.lock.locked = true;
    in.lock.offset = direct - t;
    in.lock.path = path;
    in.lock.analysis = analysis;
    std::fill(in.lock.bias, in.lock.bias + 4, 0.0);
    logLine("frame %ld identified as analysis frame %d from its own gate edges", t, a.frames[size_t(direct)].frame);
    return direct;
  }
  if (lock.locked && lock.path == path && lock.analysis == analysis) {
    const long index = t + lock.offset;
    if (index >= 0 && index < long(a.frames.size())) {
      int checked = 0, off = 0;
      for (int k = 0; k < 4; ++k) {
        const double d = here[k] - a.frames[size_t(index)].probe[k] - lock.bias[k];
        if (std::isfinite(d)) {
          ++checked;
          if (std::abs(d) > 0.02) ++off;
        }
      }
      if (checked >= 3 && off == 0) return verified(index) ? index : -1;
      logLine("frame %ld no longer matches analysis frame %d (%d of %d sides off); matching again", t, a.frames[size_t(index)].frame, off, checked);
    }
  }
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    in.needNeighbours = true;
  }
  // Otherwise match the weave of frames t-4..t+4 against the analysis.
  double range[2] = {-1e9, 1e9};
  OfxPropertySetHandle clipProps;
  if (fx->clipGetPropertySet(in.source, &clipProps) == kOfxStatOK)
    prop->propGetDoubleN(clipProps, kOfxImageEffectPropFrameRange, 2, range);
  if (t < range[0] || t > range[1]) {  // a host whose clip range does not contain this frame: do not trust it
    range[0] = -1e9;
    range[1] = 1e9;
  }
  const int half = 4;
  std::vector<std::array<double, 4>> probes(2 * half + 1);
  for (int j = -half; j <= half; ++j) {
    auto& p = probes[size_t(j + half)];
    p.fill(kNaN);
    if (j == 0) { p = here; continue; }
    const double when = double(t + j);
    if (when < range[0] || when > range[1]) continue;
    try {
      Image neighbour(in.source, when);
      if (neighbour.width() == current.width() && neighbour.height() == current.height()) p = probeImage(neighbour, a, s);
    } catch (const std::exception&) {
    }
  }
  std::vector<long> priors;
  for (size_t i = 0; i < a.frames.size(); ++i)
    if (a.frames[i].source == t || a.frames[i].frame == t) priors.push_back(long(i) - t);
  const Match m = match(a, probes, t - half, priors);
  if (!m.found) {
    logLine("frame %ld: %s", t, m.reason.c_str());
    note = "cannot match this frame to the analysis (" + m.reason + ")";
    return -1;
  }
  if (!verified(t+m.offset)) return -1;
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    in.lock.locked = true;
    in.lock.offset = m.offset;
    in.lock.path = path;
    in.lock.analysis = analysis;
    std::copy(m.bias, m.bias + 4, in.lock.bias);
  }
  logLine("frame %ld matched: analysis index = host frame %+ld (analysis frame %d), residual %.3f px over %d samples, next best %.3f px%s%s",
          t, m.offset, a.frames[size_t(t + m.offset)].frame, m.rms, m.samples, m.runnerUp, m.reason.empty() ? "" : "; ", m.reason.c_str());
  return t + m.offset;
}


// ---------------------------------------------------------------- live tracking
// Luma of rectangles of a host image (top-down coordinates), read from the CPU buffer or
// copied from the GPU. Pixels outside every rectangle read as 0; callers only read inside.
struct Patches {
  int x0 = 0, y0 = 0, width = 0, height = 0;  // a view of the whole picture
  std::vector<fgs::Gray> rects;
  float at(int x, int y) const {
    for (const auto& r : rects) if (r.contains(x, y)) return r.at(x, y);
    return 0.f;
  }
};
fgs::Gray lumaRect(const Image& im, int x0, int y0, int w, int h, bool perceptual = false) {
  fgs::Gray g;
  x0 = std::max(0, x0); y0 = std::max(0, y0);
  w = std::min(w, im.width() - x0); h = std::min(h, im.height() - y0);
  g.x0 = x0; g.y0 = y0; g.width = std::max(0, w); g.height = std::max(0, h);
  if (g.width == 0 || g.height == 0) return g;
  g.v.resize(size_t(g.width) * g.height);
  if (im.gpu) {
    std::vector<float> rgba(size_t(g.width) * g.height * 4);
    (renderGpu.metal ? metal::readRect : cuda::readRect)(im.data, im.height(), im.rowBytes, x0, y0, g.width, g.height, rgba.data(), renderGpu.stream);
    for (size_t i = 0; i < g.v.size(); ++i) g.v[i] = 0.2126f * rgba[i * 4] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];
  } else {
    for (int y = 0; y < g.height; ++y) {
      const float* r = im.row(y0 + y) + size_t(x0) * im.channels;
      for (int x = 0; x < g.width; ++x, r += im.channels) g.v[size_t(y) * g.width + x] = 0.2126f * r[0] + 0.7152f * r[1] + 0.0722f * r[2];
    }
  }
  if (perceptual) for (float& v : g.v) v = fgs::perceptual(v);
  return g;
}
Patches wholeLuma(const Image& im, bool perceptual) {
  Patches p; p.width = im.width(); p.height = im.height();
  p.rects.push_back(lumaRect(im, 0, 0, im.width(), im.height(), perceptual));
  return p;
}

struct LiveSettings {
  int track = 0, perfSide = 0, axes = 0, fillGaps = 3, radius = 16;
  bool edge[4] = {true, true, true, true};
  double strength = 1;
  long reference = 0;
  double range[2] = {0, 0};
  int edgeMask() const { return edge[0] | edge[1] << 1 | edge[2] << 2 | edge[3] << 3; }
};
void clipRange(Instance& in, double range[2]) {
  range[0] = -1e9; range[1] = 1e9;
  OfxPropertySetHandle cp;
  if (fx->clipGetPropertySet(in.source, &cp) == kOfxStatOK) prop->propGetDoubleN(cp, kOfxImageEffectPropFrameRange, 2, range);
}
LiveSettings liveSettings(Instance& in, double time, int width) {
  LiveSettings ls;
  check(params->paramGetValueAtTime(in.track, time, &ls.track), "track");
  check(params->paramGetValueAtTime(in.perfSide, time, &ls.perfSide), "perforation side");
  check(params->paramGetValueAtTime(in.axes, time, &ls.axes), "axes");
  check(params->paramGetValueAtTime(in.fillGaps, time, &ls.fillGaps), "fill gaps");
  for (int k = 0; k < 4; ++k) { int v = 1; check(params->paramGetValueAtTime(in.edge[k], time, &v), "edge"); ls.edge[k] = v != 0; }
  double search = 2.5;
  check(params->paramGetValueAtTime(in.search, time, &search), "search");
  check(params->paramGetValueAtTime(in.strength, time, &ls.strength), "strength");
  int ref = 0;
  check(params->paramGetValueAtTime(in.reference, time, &ref), "reference");
  clipRange(in, ls.range);
  ls.reference = ref;
  if (ref < ls.range[0] || ref > ls.range[1]) ls.reference = std::lround(ls.range[0] > -1e8 ? ls.range[0] : time);
  ls.radius = std::max(4, int(std::lround(width * std::max(0.1, std::min(15.0, search)) / 100.0)));
  ls.fillGaps = std::max(0, std::min(12, ls.fillGaps));
  return ls;
}
// The reference frame and frames close to it, used to find the edges. Nearby frames belong to
// the same shot; a host's clip range can cover the whole media file (Resolve's Fusion page).
std::vector<long> sampleTimes(const LiveSettings& ls) {
  std::vector<long> t{ls.reference};
  for (int d : {-12, 12, -30, 30, -48, 48}) {
    const long s = ls.reference + d;
    if (s < ls.range[0] || s > ls.range[1] || std::find(t.begin(), t.end(), s) != t.end()) continue;
    t.push_back(s);
    if (t.size() == 5) break;
  }
  return t;
}

std::shared_ptr<LiveState> prepareLive(Instance& in, const LiveSettings& ls, const Image& current, double time) {
  LiveKey key{ls.reference, ls.track, ls.perfSide, ls.edgeMask(), ls.radius, current.width(), current.height()};
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    if (in.live && in.live->ready && in.live->key == key) return in.live;
  }
  auto state = std::make_shared<LiveState>();
  state->key = key;
  std::vector<Patches> frames;
  for (long t : sampleTimes(ls)) {
    try {
      if (std::abs(double(t) - time) < 1e-6) { frames.push_back(wholeLuma(current, ls.track == 0)); continue; }
      Image im(in.source, double(t));
      if (im.width() == current.width() && im.height() == current.height()) frames.push_back(wholeLuma(im, ls.track == 0));
    } catch (const std::exception& x) {
      logLine("live: cannot read sample frame %ld: %s", t, x.what());
    }
  }
  require(!frames.empty(), "cannot read the reference frame " + std::to_string(ls.reference));
  std::vector<const Patches*> views;
  for (const auto& f : frames) views.push_back(&f);
  state->geometry = fgs::detectGeometry(views, ls.radius);
  state->reference = fgs::measureEdges(frames.front(), state->geometry, ls.edge, ls.radius);
  if (ls.track == 1) state->strip = fgs::detectStrip(views, state->geometry, ls.perfSide == 0 ? fgs::kLeft : fgs::kRight, ls.radius);
  state->ready = true;
  const auto& g = state->geometry;
  logLine("live: reference frame %ld, %dx%d, search %d px; edges L %.2f R %.2f T %.2f B %.2f (found %d%d%d%d, bright %d%d%d%d); perforations %s cols %d-%d",
          ls.reference, key.width, key.height, ls.radius, g.center[0], g.center[1], g.center[2], g.center[3], g.found[0], g.found[1], g.found[2],
          g.found[3], g.bright[0], g.bright[1], g.bright[2], g.bright[3], state->strip.found ? "found" : "not used", state->strip.hole0, state->strip.hole1);
  std::lock_guard<std::mutex> guard(in.mutex);
  in.live = state;
  return state;
}

// Correction (right, down) of one frame in its own pixels, NaN per axis where it cannot be
// measured, with the two independent estimates when there are two (opposite edges).
std::array<fgs::Reading, 2> measureLive(const LiveState& st, const LiveSettings& ls, const Image& im) {
  Patches view; view.width = im.width(); view.height = im.height();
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

std::array<double, 2> liveCorrection(Instance& in, const LiveState& st, const LiveSettings& ls, const Image& current, double time, std::string& note) {
  const long t = std::lround(time);
  auto lookup = [&](long when, const Image* im) -> std::array<fgs::Reading, 2> {
    {
      std::lock_guard<std::mutex> guard(in.mutex);
      auto it = st.measured.find(when);
      if (it != st.measured.end()) return it->second;
    }
    std::array<fgs::Reading, 2> m{};
    try {
      if (im) m = measureLive(st, ls, *im);
      else {
        Image other(in.source, double(when));
        if (other.width() == current.width() && other.height() == current.height()) m = measureLive(st, ls, other);
      }
    } catch (const std::exception& x) {
      logLine("live: cannot measure frame %ld: %s", when, x.what());
    }
    std::lock_guard<std::mutex> guard(in.mutex);
    if (st.measured.size() > 4096) st.measured.clear();
    st.measured[when] = m;
    return m;
  };
  auto inClip = [&](long when) { return when >= ls.range[0] && when <= ls.range[1]; };
  // Each frame's reading is decided from the frames around it (fgs::resolveReading).
  constexpr int K = 6;
  auto resolved = [&](long when, int axis) {
    std::vector<fgs::Reading> win;
    for (int j = -K; j <= K; ++j) win.push_back(inClip(when + j) ? lookup(when + j, when + j == t ? &current : nullptr)[size_t(axis)] : fgs::Reading{});
    const double v = fgs::resolveReading(win, K, fgs::spikeThreshold(axis ? current.height() : current.width()));
    if (std::isfinite(win[K].value) && !std::isfinite(v))
      logLine("live: frame %ld %s reading %.2f px rejected as a misread", when, axis ? "vertical" : "horizontal", win[K].value);
    return v;
  };
  std::array<double, 2> out{fgs::kNaN, fgs::kNaN};
  for (int axis = 0; axis < 2; ++axis) {
    out[size_t(axis)] = resolved(t, axis);
    if (std::isfinite(out[size_t(axis)]) || ls.fillGaps == 0) continue;
    const int n = ls.fillGaps;
    std::vector<double> v(size_t(2 * n + 1), fgs::kNaN);
    for (int j = -n; j <= n; ++j)
      if (j != 0 && inClip(t + j)) v[size_t(j + n)] = resolved(t + j, axis);
    out[size_t(axis)] = fgs::bridge(v, n);
    if (std::isfinite(out[size_t(axis)])) logLine("live: frame %ld %s filled from neighbouring frames", t, axis ? "vertical" : "horizontal");
  }
  if (!std::isfinite(out[0]) && !std::isfinite(out[1])) note = "this frame could not be measured; it is left as it is";
  return out;
}

void applyShift(const Image& src, const Image& dst, double dx, double dy, int lobes, bool opaqueBorder, const Similarity* similarity, void* stream, double time) {
  const auto started = std::chrono::steady_clock::now();
  const char* metalTransport = "native-buffer";
  if (renderGpu.metal) {
    metal::shift(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, dx, dy, lobes, stream, opaqueBorder, similarity);
  } else if (src.gpu) {
    require(!similarity, "rotate-and-scale requires a Metal or CPU-buffer render");
    cuda::shift(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, dx, dy, lobes, stream, opaqueBorder);
  } else if (metal::available()) {
    metalTransport = metal::shiftHost(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, src.channels, dx, dy, lobes, opaqueBorder, similarity);
  } else {
    // An opaque source keeps an opaque picture: alpha only marks what the shift uncovers.
    bool opaque = src.channels == 4;
    for (int y = 0; opaque && y < src.height(); ++y) {
      const float* r = src.row(y);
      for (int x = 0; x < src.width(); ++x)
        if (r[size_t(x) * 4 + 3] != 1.f) { opaque = false; break; }
    }
    auto srcRow = [&](int y) { return static_cast<const float*>(src.row(y)); };
    auto dstRow = [&](int y) { return dst.row(y); };
    if (similarity)
      similarityInto(srcRow, dstRow, src.width(), src.height(), dst.channels, opaque, *similarity, lobes, opaqueBorder);
    else
      shiftInto(srcRow, dstRow, src.width(), src.height(), dst.channels, 3, opaque, dx, dy, lobes, opaqueBorder);
  }
  if (renderGpu.metal || (!src.gpu && metal::available()))
    logLine("frame %.0f: Metal completed %s, %dx%d, %.3f ms, %s", time, metalTransport, src.width(), src.height(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-started).count(), metal::deviceName());
  if (const char* timing = std::getenv("FGS_OFX_TIMING") ? std::getenv("FGS_OFX_TIMING") : std::getenv("GATELOCK_OFX_TIMING"))
    if (*timing == '1')
      logLine("frame %.0f: shift %.1f ms (%s)", time, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count(), renderGpu.metal ? "Metal, completed" : src.gpu ? "CUDA, enqueued" : metal::available() ? "Metal host-staged, completed" : "CPU");
}


OfxStatus renderPixels(OfxImageEffectHandle e, Instance& in, const Image& src, const Image& dst, double time, void* stream) {
  char* pathValue = nullptr;
  check(params->paramGetValueAtTime(in.analysis, time, &pathValue), "analysis path");
  const std::string path = pathValue ? pathValue : "";
  int lobes = 32;
  check(params->paramGetValueAtTime(in.lobes, time, &lobes), "lobes");
  lobes = std::max(2, std::min(32, lobes));
  int opaqueBorder = 1;
  check(params->paramGetValueAtTime(in.opaqueBorder, time, &opaqueBorder), "opaque black border");
  if (path.empty()) {
    const LiveSettings ls = liveSettings(in, time, src.width());
    std::shared_ptr<LiveState> st;
    try {
      st = prepareLive(in, ls, src, time);
    } catch (const std::exception& x) {
      copyThrough(src, dst);
      message(e, kOfxMessageWarning, std::string("FilmGate Stabilizer: ") + x.what(), "Reference frame unreadable");
      return kOfxStatOK;
    }
    if (ls.track == 0) {
      std::string missing;
      static const char* names[4] = {"left", "right", "top", "bottom"};
      int usable = 0;
      for (int k = 0; k < 4; ++k) if (ls.edge[k]) { if (st->geometry.found[k]) ++usable; else missing += std::string(missing.empty() ? "" : ", ") + names[k]; }
      if (!usable) {
        copyThrough(src, dst);
        message(e, kOfxMessageWarning, "FilmGate Stabilizer: no frame edge found. Turn on more edges, choose another reference frame, or track the perforations.",
                "No frame edge found");
        return kOfxStatOK;
      }
      std::string followed, brief;
      for (int k = 0; k < 4; ++k)
        if (ls.edge[k] && st->geometry.found[k]) {
          followed += std::string(followed.empty() ? "" : ", ") + names[k];
          brief += std::string(brief.empty() ? "" : "+") + names[k];
        }
      brief = usable == 4 ? "Following all 4 edges" : "Following " + brief + (usable > 1 ? " edges" : " edge");
      if (!missing.empty()) message(e, kOfxMessageWarning, "FilmGate Stabilizer: no " + missing + " frame edge found; following the " + followed + " edge" + (usable > 1 ? "s." : "."), brief);
      else { clearMessage(e); status(e, brief); }
    } else if (!st->strip.found) {
      copyThrough(src, dst);
      message(e, kOfxMessageWarning, std::string("FilmGate Stabilizer: no perforations found on the ") + (ls.perfSide ? "right" : "left") + " side.",
              std::string("No perforations found (") + (ls.perfSide ? "right)" : "left)"));
      return kOfxStatOK;
    } else {
      clearMessage(e);
      status(e, std::string("Following ") + (ls.perfSide ? "right" : "left") + " perforations");
    }
    std::string note;
    const auto c = liveCorrection(in, *st, ls, src, time, note);
    const double dx = ls.axes == 2 || !std::isfinite(c[0]) ? 0.0 : c[0] * ls.strength;
    const double dy = ls.axes == 1 || !std::isfinite(c[1]) ? 0.0 : c[1] * ls.strength;
    if (!note.empty()) logLine("live: frame %.0f: %s", time, note.c_str());
    logLine("live: frame %.0f correction %+.3f %+.3f px", time, dx, dy);
    applyShift(src, dst, dx, dy, lobes, opaqueBorder != 0, nullptr, stream, time);
    return kOfxStatOK;
  }
  std::shared_ptr<const Analysis> analysis;
  try {
    analysis = loadAnalysis(path);
  } catch (const std::exception& x) {
    copyThrough(src, dst);
    // This is a successful identity render with a recoverable diagnostic.
    // Nuke treats a persistent Error as a failed node and may block its next
    // evaluation, even after the user corrects the file path.
    message(e, kOfxMessageWarning, std::string("FilmGate Stabilizer: ") + x.what(),
            std::string(x.what()).rfind("Cannot find", 0) == 0 ? "Tracking file not found" : "Tracking file unreadable");
    logLine("cannot load %s: %s", path.c_str(), x.what());
    return kOfxStatOK;
  }
  const Analysis& a = *analysis;
  const double s = double(src.width()) / a.width;
  if (std::abs(double(src.height()) / a.height - s) > 1e-3) {
    copyThrough(src, dst);
    message(e, kOfxMessageWarning, "FilmGate Stabilizer: picture is " + std::to_string(src.width()) + "x" + std::to_string(src.height()) +
                                     ", tracking file is " + std::to_string(a.width) + "x" + std::to_string(a.height) + "; aspect ratios differ.",
            "Tracking file: other size");
    return kOfxStatOK;
  }
  bool logFirst = false;
  {
    std::lock_guard<std::mutex> guard(in.mutex);
    logFirst = !in.loggedFirst;
    in.loggedFirst = true;
  }
  if (logFirst) {
    double range[2] = {0, 0};
    OfxPropertySetHandle cp;
    if (fx->clipGetPropertySet(in.source, &cp) == kOfxStatOK) prop->propGetDoubleN(cp, kOfxImageEffectPropFrameRange, 2, range);
    logLine("first render on %s: host frame %.3f, source clip frames %.0f-%.0f, image %dx%d (bounds %d %d %d %d), %d channels, scale %.4f",
            hostName.c_str(), time, range[0], range[1], src.width(), src.height(), src.bounds[0], src.bounds[1], src.bounds[2],
            src.bounds[3], src.channels, s);
  }
  std::string note;
  const long index = resolveIndex(e, in, analysis, path, time, src, s, note);
  if (index < 0) {
    copyThrough(src, dst);
    message(e, kOfxMessageWarning, "FilmGate Stabilizer: frame left uncorrected: " + note, "Tracking file: no match here");
    return kOfxStatOK;
  }
  clearMessage(e);
  status(e, "Using the tracking file");
  const Frame& f = a.frames[size_t(index)];
  const double dx = f.valid ? f.dx * s : 0.0, dy = f.valid ? f.dy * s : 0.0;
  const Similarity map(f, a, s);
  const Similarity* similarity = f.valid && (f.inverseA != 1 || f.inverseB != 0) ? &map : nullptr;
  applyShift(src, dst, dx, dy, lobes, opaqueBorder != 0, similarity, stream, time);
  return kOfxStatOK;
}
OfxStatus render(OfxImageEffectHandle e, OfxPropertySetHandle args) {
  Instance& in = instance(e);
  const double time = getDouble(args, kOfxPropTime);
  require(std::isfinite(time), "non-finite render time");
  char* field = nullptr;
  if (prop->propGetString(args, kOfxImageEffectPropFieldToRender, 0, &field) == kOfxStatOK && field)
    require(!std::strcmp(field, kOfxImageFieldNone) || !std::strcmp(field, kOfxImageFieldBoth), "progressive frames required; deinterlace before FilmGate Stabilizer");
  if (field && !std::strcmp(field,kOfxImageFieldBoth)) {
    for (auto clip : {in.source,in.output}) {
      OfxPropertySetHandle properties=nullptr;
      check(fx->clipGetPropertySet(clip,&properties),"progressive clip properties");
      char* order=nullptr;
      const auto status=prop->propGetString(properties,kOfxImageClipPropFieldOrder,0,&order);
      require(status==kOfxStatOK && order && !std::strcmp(order,kOfxImageFieldNone),
              "whole-frame field action requires explicitly progressive clips");
    }
  }
  int matchingMode = 0;
  check(params->paramGetValueAtTime(in.matching, time, &matchingMode), "matching");
  require(matchingMode != 1 || std::abs(time-std::round(time)) < 1e-6, "frame-offset mode requires integer frame times");
  int cudaEnabled = 0, metalEnabled = 0;
  prop->propGetInt(args, "OfxImageEffectPropMetalEnabled", 0, &metalEnabled);
  void* stream = nullptr;
  if (prop->propGetInt(args, kGateLockCudaEnabled, 0, &cudaEnabled) != kOfxStatOK) cudaEnabled = 0;
  if (cudaEnabled && prop->propGetPointer(args, kGateLockCudaStream, 0, &stream) != kOfxStatOK) stream = nullptr;
  if (metalEnabled) check(prop->propGetPointer(args, "OfxImageEffectPropMetalCommandQueue", 0, &stream), "Metal command queue");
  require(!(cudaEnabled && metalEnabled), "ambiguous GPU backend");
  require(!metalEnabled || (stream && metal::available()), "host passed Metal images but Metal is unavailable");
  require(!cudaEnabled || cuda::driver().ok, "host passed CUDA images but the NVIDIA driver is unavailable");
  struct GpuScope {
    RenderGpu previousGpu;
    Canvas previousCanvas;
    GpuScope(bool c, bool m, void* s, OfxImageEffectHandle e, OfxPropertySetHandle args)
        : previousGpu(renderGpu), previousCanvas(renderCanvas) {
      Canvas nextCanvas;
      double rect[4], scale[2]={1,1}, par=1;
      if (!c && !m && projectRectangle(e,rect)) {
        prop->propGetDoubleN(args,kOfxImageEffectPropRenderScale,2,scale);
        prop->propGetDouble(effectProps(e),kOfxImageEffectPropProjectPixelAspectRatio,0,&par);
        require(par>0 && std::isfinite(par),"invalid project pixel aspect");
        require(scale[0]>0 && scale[1]>0 && std::isfinite(scale[0]) && std::isfinite(scale[1]),"invalid render scale");
        nextCanvas.enabled=true;
        for (int i=0;i<4;++i) nextCanvas.bounds[i]=int(std::lround(rect[i]*scale[i%2]/(i%2 ? 1 : par)));
      }
      renderGpu = {c,m,s};
      renderCanvas = nextCanvas;
    }
    ~GpuScope() { renderGpu = previousGpu; renderCanvas = previousCanvas; }
  } gpuScope(cudaEnabled != 0, metalEnabled != 0, stream, e, args);
  Image src(in.source, time), dst(in.output, time, true);
  require(src.width() == dst.width() && src.height() == dst.height() && src.channels == dst.channels, "source and output images differ in size or channels");
  require(std::equal(src.bounds, src.bounds+4, dst.bounds), "source and output image origins differ");
  int window[4];
  if (prop->propGetIntN(args, kOfxImageEffectPropRenderWindow, 4, window) == kOfxStatOK) {
    if (std::getenv("FGS_OFX_TRACE_IMAGES"))
      logLine("render window %.3f: %d %d %d %d", time, window[0], window[1], window[2], window[3]);
    if (dst.packedOutput) {
      // DustBuster+ 15 reports the last pixel, rather than the exclusive end,
      // for the full-frame window. The image bounds remain exclusive.
      if (window[0] == dst.bounds[0] && window[1] == dst.bounds[1] &&
          window[2] == dst.bounds[2] - 1 && window[3] == dst.bounds[3] - 1) {
        window[2] = dst.bounds[2];
        window[3] = dst.bounds[3];
      }
      // Measure and shift the complete source, then write only the requested pixels.
      window[0] = std::max(window[0], dst.bounds[0]);
      window[1] = std::max(window[1], dst.bounds[1]);
      window[2] = std::min(window[2], dst.bounds[2]);
      window[3] = std::min(window[3], dst.bounds[3]);
      require(window[0] < window[2] && window[1] < window[3], "empty render window");
    } else {
      require(std::equal(window, window+4, dst.bounds) ||
              (renderCanvas.enabled && window[0]<=dst.bounds[0] && window[1]<=dst.bounds[1] && window[2]>=dst.bounds[2] && window[3]>=dst.bounds[3]),
              "full-frame render windows required; disable host ROI/tile rendering");
    }
  } else std::copy(dst.bounds, dst.bounds + 4, window);
  if (fx->abort && fx->abort(e)) throw Error(kOfxStatFailed, "render aborted");
  struct StatusScope {
    bool previous = statusFromThisRender;
    explicit StatusScope(int width) { statusFromThisRender = width >= 480; }
    ~StatusScope() { statusFromThisRender = previous; }
  } statusScope(src.width());
  const auto status = renderPixels(e, in, src, dst, time, stream);
  if (status == kOfxStatOK) dst.storeOutput(window);
  return status;
}

void defineParams(OfxImageEffectHandle e) {
  OfxParamSetHandle ps;
  check(fx->getParamSet(e, &ps), "parameter set");
  OfxPropertySetHandle p;
  auto choice = [&](const char* name, const char* label, const char* hint, std::initializer_list<const char*> options, int def) {
    check(params->paramDefine(ps, kOfxParamTypeChoice, name, &p), name);
    setString(p, kOfxPropLabel, label);
    setString(p, kOfxParamPropHint, hint);
    int i = 0;
    for (const char* o : options) setString(p, kOfxParamPropChoiceOption, o, i++);
    setInt(p, kOfxParamPropDefault, def);
    setInt(p, kOfxParamPropAnimates, 0);
  };
  auto toggle = [&](const char* name, const char* label, const char* hint, int def) {
    check(params->paramDefine(ps, kOfxParamTypeBoolean, name, &p), name);
    setString(p, kOfxPropLabel, label);
    setString(p, kOfxParamPropHint, hint);
    setInt(p, kOfxParamPropDefault, def);
    setInt(p, kOfxParamPropAnimates, 0);
  };
  if (isResolve()) {
    check(params->paramDefine(ps, kOfxParamTypeString, "status", &p), "define status");
    setString(p, kOfxPropLabel, "Status");
    setString(p, kOfxParamPropHint, "What FilmGate Stabilizer follows on this clip, or why it leaves the clip unchanged.");
    // A disabled single line: Resolve's Edit and Color pages and its Fusion page all show the
    // text (Fusion shows a label-mode string as its name only).
    setString(p, kOfxParamPropStringMode, kOfxParamStringIsSingleLine);
    setInt(p, kOfxParamPropEnabled, 0);
    setString(p, kOfxParamPropDefault, kStatusDefault);
    setInt(p, kOfxParamPropAnimates, 0);
    setInt(p, kOfxParamPropPersistant, 0);
    setInt(p, kOfxParamPropEvaluateOnChange, 0);
    prop->propSetInt(p, kOfxParamPropCanUndo, 0, 0);
  }
  choice("track", "Track", "Frame Edges follows the edges of the exposed frame. Perforations follows the sprocket holes, "
         "which stay visible in dark scenes.", {"Frame Edges", "Perforations"}, 0);
  choice("perf_side", "Perforation Side", "Which side of the frame the perforations are on.", {"Left", "Right"}, 0);
  choice("axes", "Correct", "Which movement to remove.", {"Horizontal and Vertical", "Horizontal Only", "Vertical Only"}, 0);
  check(params->paramDefine(ps, kOfxParamTypeDouble, "search", &p), "define search");
  setString(p, kOfxPropLabel, "Search Range (%)");
  setString(p, kOfxParamPropHint, "How far an edge may move from its position on the reference frame, as a percentage of the frame width. "
                                  "Raise it for prints that jump a lot.");
  prop->propSetDouble(p, kOfxParamPropDefault, 0, 2.5);
  prop->propSetDouble(p, kOfxParamPropMin, 0, 0.1);
  prop->propSetDouble(p, kOfxParamPropMax, 0, 15);
  prop->propSetDouble(p, kOfxParamPropDisplayMin, 0, 0.5);
  prop->propSetDouble(p, kOfxParamPropDisplayMax, 0, 10);
  setInt(p, kOfxParamPropAnimates, 0);
  check(params->paramDefine(ps, kOfxParamTypeInteger, "reference", &p), "define reference");
  setString(p, kOfxPropLabel, "Reference Frame");
  setString(p, kOfxParamPropHint, "The frame whose position is kept. Every other frame is lined up with it. "
                                  "A frame outside the clip means the first frame.");
  setInt(p, kOfxParamPropDefault, 0);
  setInt(p, kOfxParamPropMin, -100000000);
  setInt(p, kOfxParamPropMax, 100000000);
  setInt(p, kOfxParamPropDisplayMin, 0);
  setInt(p, kOfxParamPropDisplayMax, 1000);
  setInt(p, kOfxParamPropAnimates, 0);
  // Rarely needed: turn off an edge that is not a real frame edge.
  check(params->paramDefine(ps, kOfxParamTypeGroup, "edges_group", &p), "define edges_group");
  setString(p, kOfxPropLabel, "Edges");
  setInt(p, kOfxParamPropGroupOpen, 0);
  toggle("edge_left", "Left Edge", "Measure the left edge of the frame.", 1);
  setString(p, kOfxParamPropParent, "edges_group");
  toggle("edge_right", "Right Edge", "Measure the right edge of the frame.", 1);
  setString(p, kOfxParamPropParent, "edges_group");
  toggle("edge_top", "Top Edge", "Measure the top edge of the frame.", 1);
  setString(p, kOfxParamPropParent, "edges_group");
  toggle("edge_bottom", "Bottom Edge", "Measure the bottom edge of the frame.", 1);
  setString(p, kOfxParamPropParent, "edges_group");
  // Rarely needed: defaults suit almost every scan.
  check(params->paramDefine(ps, kOfxParamTypeGroup, "advanced_group", &p), "define advanced_group");
  setString(p, kOfxPropLabel, "Advanced");
  setInt(p, kOfxParamPropGroupOpen, 0);
  check(params->paramDefine(ps, kOfxParamTypeDouble, "strength", &p), "define strength");
  setString(p, kOfxPropLabel, "Strength");
  setString(p, kOfxParamPropHint, "How much of the measured movement is removed. 1 removes all of it.");
  prop->propSetDouble(p, kOfxParamPropDefault, 0, 1.0);
  prop->propSetDouble(p, kOfxParamPropMin, 0, 0);
  prop->propSetDouble(p, kOfxParamPropMax, 0, 1);
  prop->propSetDouble(p, kOfxParamPropDisplayMin, 0, 0);
  prop->propSetDouble(p, kOfxParamPropDisplayMax, 0, 1);
  setInt(p, kOfxParamPropAnimates, 1);
  setString(p, kOfxParamPropParent, "advanced_group");
  check(params->paramDefine(ps, kOfxParamTypeInteger, "fill_gaps", &p), "define fill gaps");
  setString(p, kOfxPropLabel, "Fill Gaps (Frames)");
  setString(p, kOfxParamPropHint, "When an edge cannot be read on a frame (a splice, a dark frame), take its position from the frames "
                                  "up to this many frames away. 0 leaves such frames as they are.");
  setInt(p, kOfxParamPropDefault, 3);
  setInt(p, kOfxParamPropMin, 0);
  setInt(p, kOfxParamPropMax, 12);
  setInt(p, kOfxParamPropDisplayMin, 0);
  setInt(p, kOfxParamPropDisplayMax, 12);
  setInt(p, kOfxParamPropAnimates, 0);
  setString(p, kOfxParamPropParent, "advanced_group");
  check(params->paramDefine(ps,kOfxParamTypeBoolean,"opaque_border",&p),"define opaque border");
  setString(p,kOfxPropLabel,"Fill Exposed Edges");
  setString(p,kOfxParamPropHint,"Keep opaque film scans opaque where stabilization uncovers black edges. Disable for transparent borders. Existing transparency is shifted normally.");
  setInt(p,kOfxParamPropDefault,1);
  setInt(p,kOfxParamPropAnimates,0);
  setString(p, kOfxParamPropParent, "advanced_group");
  check(params->paramDefine(ps, kOfxParamTypeInteger, "lobes", &p), "define lobes");
  setString(p, kOfxPropLabel, "Resampling Lobes");
  setString(p, kOfxParamPropHint, "Length of the windowed-sinc resampling filter (2-32). Larger values retain more detail.");
  setInt(p, kOfxParamPropDefault, 32);
  setInt(p, kOfxParamPropMin, 2);
  setInt(p, kOfxParamPropMax, 32);
  setInt(p, kOfxParamPropDisplayMin, 2);
  setInt(p, kOfxParamPropDisplayMax, 32);
  setInt(p, kOfxParamPropAnimates, 0);
  setString(p, kOfxParamPropParent, "advanced_group");
  // Optional: apply a tracking file written by the command-line analyzer instead.
  check(params->paramDefine(ps, kOfxParamTypeGroup, "tracking_file_group", &p), "define group");
  setString(p, kOfxPropLabel, "Tracking File (Optional)");
  setInt(p, kOfxParamPropGroupOpen, 0);
  check(params->paramDefine(ps, kOfxParamTypeString, "analysis", &p), "define analysis");
  setString(p, kOfxPropLabel, "Tracking File");
  setString(p, kOfxParamPropHint, "Leave empty: the plugin measures every frame itself. Or choose a FilmGateStabilizer.ofx.txt "
                                  "written by the command-line analyzer, which then replaces the settings above.");
  setString(p, kOfxParamPropStringMode, kOfxParamStringIsFilePath);
  setInt(p, kOfxParamPropStringFilePathExists, 1);
  setInt(p, kOfxParamPropAnimates, 0);
  setString(p, kOfxParamPropParent, "tracking_file_group");
  check(params->paramDefine(ps, kOfxParamTypeChoice, "matching", &p), "define matching");
  setString(p, kOfxPropLabel, "Find Tracking Frame");
  setString(p, kOfxParamPropHint, "Match by Image finds the scan frame from its borders and picture. "
                                  "Use Frame Numbers adds the tracking frame offset to the timeline frame.");
  setString(p, kOfxParamPropChoiceOption, "Match by Image", 0);
  setString(p, kOfxParamPropChoiceOption, "Use Frame Numbers", 1);
  setInt(p, kOfxParamPropDefault, 0);
  setInt(p, kOfxParamPropAnimates, 0);
  setString(p, kOfxParamPropParent, "tracking_file_group");
  check(params->paramDefine(ps, kOfxParamTypeInteger, "offset", &p), "define offset");
  setString(p, kOfxPropLabel, "Tracking Frame Offset");
  setString(p, kOfxParamPropHint, "Subtract the timeline frame number from the corresponding analysis frame number.");
  setInt(p, kOfxParamPropDefault, 0);
  setInt(p, kOfxParamPropMin, -100000000);
  setInt(p, kOfxParamPropMax, 100000000);
  setInt(p, kOfxParamPropDisplayMin, -1000);
  setInt(p, kOfxParamPropDisplayMax, 1000);
  setInt(p, kOfxParamPropAnimates, 0);
  setString(p, kOfxParamPropParent, "tracking_file_group");
}

OfxStatus entry(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
  (void)out;
  auto e = (OfxImageEffectHandle)handle;
  try {
    if (!std::strcmp(action, kOfxActionLoad)) {
      require(host != nullptr, "no host");
      fx = (OfxImageEffectSuiteV1*)host->fetchSuite(host->host, kOfxImageEffectSuite, 1);
      prop = (OfxPropertySuiteV1*)host->fetchSuite(host->host, kOfxPropertySuite, 1);
      params = (OfxParameterSuiteV1*)host->fetchSuite(host->host, kOfxParameterSuite, 1);
      messages = (OfxMessageSuiteV2*)host->fetchSuite(host->host, kOfxMessageSuite, 2);
      if (!fx || !prop || !params) return kOfxStatErrMissingHostFeature;
      char* name = nullptr;
      if (prop->propGetString(host->host, kOfxPropName, 0, &name) == kOfxStatOK && name) hostName = name;
      logLine("FilmGate Stabilizer OFX %s loaded by %s", GATELOCK_VERSION, hostName.c_str());
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionUnload)) return kOfxStatOK;
    if (!std::strcmp(action, kOfxActionDescribe)) {
      auto p = effectProps(e);
      setString(p, kOfxPropLabel, "FilmGate Stabilizer");
      setString(p, kOfxImageEffectPluginPropGrouping, "FabioColor");
      prop->propSetString(p, kOfxPropPluginDescription, 0,
                          "Removes gate weave by following the frame edges or perforations of an overscanned film scan.");
      setString(p, kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter, 0);
      setString(p, kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral, 1);
      setString(p, kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat, 0);
      if (isDustBuster()) {
        setString(p, kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthByte, 1);
        setString(p, kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthShort, 2);
      }
      // Fully safe: per-instance state is locked and each render uses its own buffers, so hosts may
      // overlap frames (Resolve then decodes and encodes while another frame is shifted).
      setString(p, kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderFullySafe);
      setInt(p, kOfxImageEffectPluginPropHostFrameThreading, 0);
      setInt(p, kOfxImageEffectPropSupportsTiles, 0);
      setInt(p, kOfxImageEffectPropSupportsMultiResolution, isNuke() ? 1 : 0);
      setInt(p, kOfxImageEffectPropTemporalClipAccess, 1);
      if (!isDustBuster() && cuda::driver().ok) {  // Resolve: take CUDA device images, without copying frames to the CPU
        prop->propSetString(p, kGateLockCudaRenderSupported, 0, "true");
        prop->propSetString(p, kGateLockCudaStreamSupported, 0, "true");
      }
      if (metal::available()) prop->propSetString(p, "OfxImageEffectPropMetalRenderSupported", 0, "true");
      logLine("describe: Metal %s", metal::available() ? metal::deviceName() : "unavailable/CPU selected");
      logLine("describe: CUDA %s", cuda::driver().ok ? "available" : cuda::driver().error.c_str());
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
      for (const char* name : {kOfxImageEffectSimpleSourceClipName, kOfxImageEffectOutputClipName}) {
        OfxPropertySetHandle p;
        check(fx->clipDefine(e, name, &p), "define clip");
        setString(p, kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGBA, 0);
        setString(p, kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGB, 1);
        setInt(p, kOfxImageEffectPropSupportsTiles, 0);
        if (!std::strcmp(name, kOfxImageEffectSimpleSourceClipName)) setInt(p, kOfxImageEffectPropTemporalClipAccess, 1);
      }
      defineParams(e);
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionCreateInstance)) {
      auto* in = new Instance();
      check(fx->clipGetHandle(e, kOfxImageEffectSimpleSourceClipName, &in->source, nullptr), "source clip");
      check(fx->clipGetHandle(e, kOfxImageEffectOutputClipName, &in->output, nullptr), "output clip");
      OfxParamSetHandle ps;
      check(fx->getParamSet(e, &ps), "parameter set");
      check(params->paramGetHandle(ps, "analysis", &in->analysis, nullptr), "analysis param");
      check(params->paramGetHandle(ps, "matching", &in->matching, nullptr), "matching param");
      check(params->paramGetHandle(ps, "offset", &in->offset, nullptr), "offset param");
      check(params->paramGetHandle(ps, "lobes", &in->lobes, nullptr), "lobes param");
      check(params->paramGetHandle(ps,"opaque_border",&in->opaqueBorder,nullptr),"opaque border param");
      check(params->paramGetHandle(ps, "track", &in->track, nullptr), "track param");
      check(params->paramGetHandle(ps, "perf_side", &in->perfSide, nullptr), "perforation side param");
      const char* edgeNames[4] = {"edge_left", "edge_right", "edge_top", "edge_bottom"};
      for (int k = 0; k < 4; ++k) check(params->paramGetHandle(ps, edgeNames[k], &in->edge[k], nullptr), edgeNames[k]);
      check(params->paramGetHandle(ps, "axes", &in->axes, nullptr), "axes param");
      check(params->paramGetHandle(ps, "reference", &in->reference, nullptr), "reference param");
      check(params->paramGetHandle(ps, "search", &in->search, nullptr), "search param");
      check(params->paramGetHandle(ps, "strength", &in->strength, nullptr), "strength param");
      check(params->paramGetHandle(ps, "fill_gaps", &in->fillGaps, nullptr), "fill gaps param");
      if (isResolve() && params->paramGetHandle(ps, "status", &in->status, nullptr) != kOfxStatOK) in->status = nullptr;
      // Resolve saves the Status text with the project; start from the default on every load.
      if (in->status && params->paramSetValue) {
        in->lastStatus = kStatusDefault;
        params->paramSetValue(in->status, kStatusDefault);
      }
      check(prop->propSetPointer(effectProps(e), kOfxPropInstanceData, 0, in), "store instance");
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
      void* p = nullptr;
      prop->propGetPointer(effectProps(e), kOfxPropInstanceData, 0, &p);
      delete static_cast<Instance*>(p);
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionInstanceChanged)) {
      // A new file, matching mode or clip: match again on the next render.
      char* type = nullptr;
      char* name = nullptr;
      prop->propGetString(in, kOfxPropType, 0, &type);
      prop->propGetString(in, kOfxPropName, 0, &name);
      const std::string kind = type ? type : "", changed = name ? name : "";
      if (kind == kOfxTypeClip || changed == "analysis" || changed == "matching" || changed == "offset" || changed == "track" ||
          changed == "perf_side" || changed.rfind("edge_", 0) == 0 || changed == "reference" || changed == "search") {
        // Nuke can stop evaluation on a persistent OFX error before Render is
        // called again. Clear stale diagnostics when its inputs change so a
        // corrected analysis path can actually reach the next render.
        clearMessage(e);
        Instance& i = instance(e);
        std::lock_guard<std::mutex> guard(i.mutex);
        i.lock = Lock();
        i.needNeighbours = false;
        i.live.reset();
      }
      return kOfxStatReplyDefault;
    }
    if (!std::strcmp(action, kOfxImageEffectActionGetClipPreferences)) {
      setInt(out, kOfxImageEffectFrameVarying, 1);
      return kOfxStatOK;
    }
    if (!std::strcmp(action,kOfxImageEffectActionGetRegionOfDefinition)) {
      double rect[4];
      if (!projectRectangle(e,rect)) return kOfxStatReplyDefault;
      // Nuke maps its pixel bbox to OFX with a one-pixel guard on each side.
      // Preserve that convention so it does not trim the outside row/column on return.
      rect[0]-=1; rect[1]-=1; rect[2]+=1; rect[3]+=1;
      if (std::getenv("FGS_OFX_TRACE_IMAGES") || std::getenv("GATELOCK_OFX_TRACE_IMAGES")) logLine("output region %.3f %.3f %.3f %.3f",rect[0],rect[1],rect[2],rect[3]);
      check(prop->propSetDoubleN(out,kOfxImageEffectPropRegionOfDefinition,4,rect),"project output region");
      return kOfxStatOK;
    }
    if (!std::strcmp(action,kOfxImageEffectActionGetRegionsOfInterest)) {
      double rect[4];
      if (!projectRectangle(e,rect)) return kOfxStatReplyDefault;
      check(prop->propSetDoubleN(out,"OfxImageClipPropRoI_Source",4,rect),"project source region");
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionGetFramesNeeded)) {
      // When the picture is altered and the clip is not yet matched, ask for the frames around the
      // one rendered: some hosts (Nuke) provide only declared frames.
      const double t = getDouble(in, kOfxPropTime);
      Instance& inst = instance(e);
      char* pathValue = nullptr;
      params->paramGetValueAtTime(inst.analysis, t, &pathValue);
      if (pathValue && *pathValue) {
        // Declare the window on the first evaluation too: Nuke cannot retroactively
        // make undeclared neighbours available after a match failed during Render.
        const double range[2] = {t - 4, t + 4};
        check(prop->propSetDoubleN(out, "OfxImageClipPropFrameRange_Source", 2, range), "frames needed");
        return kOfxStatOK;
      }
      // Live tracking reads the frames around this one, the reference frame and the frames
      // used to find the edges.
      const LiveSettings ls = liveSettings(inst, t, 1000);
      const int reach = 6 + std::max(6, ls.fillGaps);  // filling a gap decides neighbours from their own neighbours
      std::vector<double> ranges{t - reach, t + reach};
      for (long s : sampleTimes(ls)) { ranges.push_back(double(s)); ranges.push_back(double(s)); }
      check(prop->propSetDoubleN(out, "OfxImageClipPropFrameRange_Source", int(ranges.size()), ranges.data()), "frames needed");
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) return render(e, in);
    return kOfxStatReplyDefault;
  } catch (const Error& x) {
    logLine("%s failed: %s", action, x.what());
    if (e && std::strcmp(action, kOfxActionDescribe) && std::strcmp(action, kOfxImageEffectActionDescribeInContext))
      message(e, kOfxMessageError, std::string("FilmGate Stabilizer: ") + x.what(),
              // A cancelled render (Resolve cancels them while scrubbing) leaves Status as it is.
              std::strstr(x.what(), "aborted") ? "" :
              std::strstr(x.what(), "progressive") || std::strstr(x.what(), "field") ? "Interlaced: deinterlace first" : "Error: see the log file");
    return x.status == kOfxStatOK ? kOfxStatFailed : x.status;
  } catch (const std::exception& x) {
    logLine("%s failed: %s", action, x.what());
    return kOfxStatFailed;
  }
}

void setHost(OfxHost* h) { host = h; }
OfxPlugin plugin = {kOfxImageEffectPluginApi, 1, "com.fabiocolor.filmgatestabilizer", 1, 4, setHost, entry};
}  // namespace

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

#if defined(__linux__)
// Hosts scan plugins by loading and unloading them (Resolve's OFXLoader does so in a separate
// process that then exits). Static destructors are registered with the C library against this
// library's handle; a GCC build removes them at unload through crtbeginS, but some toolchains
// (zig's, used for the glibc 2.28 release build) do not. Left registered, exit() would call into
// the unloaded library and crash the scanner, so Resolve would never list the plugin. Running
// them here at unload is harmless where crtbeginS already did: the second call finds nothing.
// Bound by assembler name: GCC declares __dso_handle implicitly and rejects a redeclaration.
extern "C" char fgsDsoHandle asm("__dso_handle") __attribute__((visibility("hidden")));
extern "C" void __cxa_finalize(void*);
__attribute__((destructor)) static void finalizeStaticsAtUnload() { __cxa_finalize(&fgsDsoHandle); }
#endif
extern "C" EXPORT int OfxGetNumberOfPlugins() { return 1; }
extern "C" EXPORT OfxPlugin* OfxGetPlugin(int index) { return index == 0 ? &plugin : nullptr; }
