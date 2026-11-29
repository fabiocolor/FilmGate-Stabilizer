// FilmGate Stabilizer OFX plugin: applies a FilmGate Stabilizer tracking file
// (FilmGateStabilizer.ofx.txt; also accepts legacy GateLock.ofx.txt) with a 32-lobe windowed-sinc
// shift, in any OFX host (Resolve's Edit, Color and Fusion pages, Nuke). It identifies which
// tracking frame each host frame corresponds to by matching physical gate borders and image content,
// so it does not depend on host frame numbering and leaves unmatched frames untouched.
#include "ofxImageEffect.h"
#include "ofxMessage.h"
#include "ofxProperty.h"
#include "gatelock_core.h"
#include "gatelock_cuda.h"
#include "gatelock_metal.h"
#include "gatelock_similarity.h"
#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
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
std::shared_ptr<const Analysis> loadAnalysis(const std::string& path) {
  // CopyFile on Windows can preserve both size and last-write time. Compare the
  // actual bytes so an externally replaced analysis cannot reuse stale shifts.
  std::ifstream file(path, std::ios::binary);
  require(bool(file), "Cannot find the tracking data file " + path);
  const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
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

// ---------------------------------------------------------------- images
struct Image {
  OfxPropertySetHandle handle = nullptr;
  char* data = nullptr;
  int bounds[4] = {0, 0, 0, 0};
  int rowBytes = 0, channels = 0;
  bool gpu = false;  // data is a CUDA device pointer (RGBA, rows bottom-up)
  std::vector<float> canvasPixels;
  Image(OfxImageClipHandle clip, double time, bool output = false) : gpu(renderGpu.cuda || renderGpu.metal) {
    check(fx->clipGetImage(clip, time, nullptr, &handle), "fetch image");
    try {
      require(handle != nullptr, "host returned no image");
      require(getString(handle, kOfxImageEffectPropPixelDepth) == kOfxBitDepthFloat, "32-bit float images required");
      const std::string c = getString(handle, kOfxImageEffectPropComponents);
      channels = c == kOfxImageComponentRGBA ? 4 : c == kOfxImageComponentRGB ? 3 : 0;
      require(channels > 0, "RGB or RGBA images required");
      check(prop->propGetIntN(handle, kOfxImagePropBounds, 4, bounds), "image bounds");
      check(prop->propGetInt(handle, kOfxImagePropRowBytes, 0, &rowBytes), "row bytes");
      void* p = nullptr;
      check(prop->propGetPointer(handle, kOfxImagePropData, 0, &p), "image data");
      data = static_cast<char*>(p);
      require(data && width() > 0 && height() > 0, "empty image");
      if (std::getenv("FGS_OFX_TRACE_IMAGES") || std::getenv("GATELOCK_OFX_TRACE_IMAGES")) logLine("%s image %.3f raw bounds %d %d %d %d stride %d",output ? "output" : "source",time,bounds[0],bounds[1],bounds[2],bounds[3],rowBytes);
      require(std::abs(static_cast<long long>(rowBytes)) >= static_cast<long long>(width()) * channels * 4 && rowBytes % 4 == 0,
              "invalid image stride");
      require(!gpu || channels == 4, "GPU images must be RGBA");
      require(!gpu || rowBytes > 0, "GPU images require a positive stride");
      // Resolve Edit/Color leave the image-field string empty for progressive images.
      // Match Deflicker admission; explicit upper/lower/both image fields remain refused.
      char* field = nullptr;
      if (prop->propGetString(handle, kOfxImagePropField, 0, &field) == kOfxStatOK && field)
        require(!*field || !std::strcmp(field, kOfxImageFieldNone), std::string("fielded input images are unsupported: ")+field);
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
struct Instance {
  OfxImageClipHandle source = nullptr, output = nullptr;
  OfxParamHandle analysis = nullptr, matching = nullptr, offset = nullptr, lobes = nullptr, opaqueBorder = nullptr;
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

void message(OfxImageEffectHandle e, const char* type, const std::string& text) {
  if (messages && messages->setPersistentMessage) messages->setPersistentMessage(e, type, "", "%s", text.c_str());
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
  if (prop->propGetIntN(args, kOfxImageEffectPropRenderWindow, 4, window) == kOfxStatOK)
    require(std::equal(window, window+4, dst.bounds) ||
            (renderCanvas.enabled && window[0]<=dst.bounds[0] && window[1]<=dst.bounds[1] && window[2]>=dst.bounds[2] && window[3]>=dst.bounds[3]),
            "full-frame render windows required; disable host ROI/tile rendering");
  if (fx->abort && fx->abort(e)) throw Error(kOfxStatFailed, "render aborted");
  char* pathValue = nullptr;
  check(params->paramGetValueAtTime(in.analysis, time, &pathValue), "analysis path");
  const std::string path = pathValue ? pathValue : "";
  if (path.empty()) {
    copyThrough(src, dst);
    message(e, kOfxMessageWarning, "FilmGate Stabilizer: select the FilmGateStabilizer.ofx.txt tracking file.");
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
    message(e, kOfxMessageWarning, std::string("FilmGate Stabilizer: ") + x.what());
    logLine("cannot load %s: %s", path.c_str(), x.what());
    return kOfxStatOK;
  }
  const Analysis& a = *analysis;
  const double s = double(src.width()) / a.width;
  if (std::abs(double(src.height()) / a.height - s) > 1e-3) {
    copyThrough(src, dst);
    message(e, kOfxMessageWarning, "FilmGate Stabilizer: picture is " + std::to_string(src.width()) + "x" + std::to_string(src.height()) +
                                     ", tracking file is " + std::to_string(a.width) + "x" + std::to_string(a.height) + "; aspect ratios differ.");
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
    message(e, kOfxMessageWarning, "FilmGate Stabilizer: frame left uncorrected: " + note);
    return kOfxStatOK;
  }
  clearMessage(e);
  const Frame& f = a.frames[size_t(index)];
  int lobes = 32;
  check(params->paramGetValueAtTime(in.lobes, time, &lobes), "lobes");
  lobes = std::max(2, std::min(32, lobes));
  int opaqueBorder=1;
  check(params->paramGetValueAtTime(in.opaqueBorder,time,&opaqueBorder),"opaque black border");
  const double dx = f.valid ? f.dx * s : 0.0, dy = f.valid ? f.dy * s : 0.0;
  const Similarity map(f, a, s);
  const Similarity* similarity = f.valid && (f.inverseA != 1 || f.inverseB != 0) ? &map : nullptr;
  const auto started = std::chrono::steady_clock::now();
  const char* metalTransport = "native-buffer";
  if (renderGpu.metal) {
    metal::shift(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, dx, dy, lobes, stream, opaqueBorder!=0, similarity);
  } else if (src.gpu) {
    require(!similarity, "rotate-and-scale requires a Metal or CPU-buffer render");
    cuda::shift(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, dx, dy, lobes, stream, opaqueBorder!=0);
  } else if (metal::available()) {
    metalTransport = metal::shiftHost(src.data, dst.data, src.width(), src.height(), src.rowBytes, dst.rowBytes, src.channels, dx, dy, lobes, opaqueBorder!=0, similarity);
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
      similarityInto(srcRow, dstRow, src.width(), src.height(), dst.channels, opaque, map, lobes, opaqueBorder!=0);
    else
      shiftInto(srcRow, dstRow, src.width(), src.height(), dst.channels, 3, opaque, dx, dy, lobes, opaqueBorder!=0);
  }
  if (renderGpu.metal || (!src.gpu && metal::available()))
    logLine("frame %.0f: Metal completed %s, %dx%d, %.3f ms, %s", time, metalTransport, src.width(), src.height(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-started).count(), metal::deviceName());
  if (const char* timing = std::getenv("FGS_OFX_TIMING") ? std::getenv("FGS_OFX_TIMING") : std::getenv("GATELOCK_OFX_TIMING"))
    if (*timing == '1')
      logLine("frame %.0f: shift %.1f ms (%s)", time, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count(), renderGpu.metal ? "Metal, completed" : src.gpu ? "CUDA, enqueued" : metal::available() ? "Metal host-staged, completed" : "CPU");
  return kOfxStatOK;
}

void defineParams(OfxImageEffectHandle e) {
  OfxParamSetHandle ps;
  check(fx->getParamSet(e, &ps), "parameter set");
  OfxPropertySetHandle p;
  check(params->paramDefine(ps, kOfxParamTypeString, "analysis", &p), "define analysis");
  setString(p, kOfxPropLabel, "Scan Analysis File");
  setString(p, kOfxParamPropHint, "FilmGateStabilizer.ofx.txt generated by film_gate_stabilizer.py (also reads legacy GateLock.ofx.txt).");
  setString(p, kOfxParamPropStringMode, kOfxParamStringIsFilePath);
  setInt(p, kOfxParamPropStringFilePathExists, 1);
  setInt(p, kOfxParamPropAnimates, 0);
  check(params->paramDefine(ps, kOfxParamTypeChoice, "matching", &p), "define matching");
  setString(p, kOfxPropLabel, "Find Tracking Frame");
  setString(p, kOfxParamPropHint, "Match by Image finds the scan frame from its borders and picture. "
                                  "Use Frame Numbers adds the tracking frame offset to the timeline frame.");
  setString(p, kOfxParamPropChoiceOption, "Match by Image", 0);
  setString(p, kOfxParamPropChoiceOption, "Use Frame Numbers", 1);
  setInt(p, kOfxParamPropDefault, 0);
  setInt(p, kOfxParamPropAnimates, 0);
  check(params->paramDefine(ps, kOfxParamTypeInteger, "offset", &p), "define offset");
  setString(p, kOfxPropLabel, "Tracking Frame Offset");
  setString(p, kOfxParamPropHint, "Subtract the timeline frame number from the corresponding analysis frame number.");
  setInt(p, kOfxParamPropDefault, 0);
  setInt(p, kOfxParamPropMin, -100000000);
  setInt(p, kOfxParamPropMax, 100000000);
  setInt(p, kOfxParamPropDisplayMin, -1000);
  setInt(p, kOfxParamPropDisplayMax, 1000);
  setInt(p, kOfxParamPropAnimates, 0);
  check(params->paramDefine(ps,kOfxParamTypeBoolean,"opaque_border",&p),"define opaque border");
  setString(p,kOfxPropLabel,"Fill Exposed Edges");
  setString(p,kOfxParamPropHint,"Keep opaque film scans opaque where stabilization uncovers black edges. Disable for transparent borders. Existing transparency is shifted normally.");
  setInt(p,kOfxParamPropDefault,1);
  setInt(p,kOfxParamPropAnimates,0);
  check(params->paramDefine(ps, kOfxParamTypeInteger, "lobes", &p), "define lobes");
  setString(p, kOfxPropLabel, "Resampling Lobes");
  setString(p, kOfxParamPropHint, "Length of the windowed-sinc resampling filter (2-32). Larger values retain more detail.");
  setInt(p, kOfxParamPropDefault, 32);
  setInt(p, kOfxParamPropMin, 2);
  setInt(p, kOfxParamPropMax, 32);
  setInt(p, kOfxParamPropDisplayMin, 2);
  setInt(p, kOfxParamPropDisplayMax, 32);
  setInt(p, kOfxParamPropAnimates, 0);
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
                          "Applies the horizontal and vertical shifts measured by the scan analyzer.");
      setString(p, kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter, 0);
      setString(p, kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral, 1);
      setString(p, kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat, 0);
      // Fully safe: per-instance state is locked and each render uses its own buffers, so hosts may
      // overlap frames (Resolve then decodes and encodes while another frame is shifted).
      setString(p, kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderFullySafe);
      setInt(p, kOfxImageEffectPluginPropHostFrameThreading, 0);
      setInt(p, kOfxImageEffectPropSupportsTiles, 0);
      setInt(p, kOfxImageEffectPropSupportsMultiResolution, isNuke() ? 1 : 0);
      setInt(p, kOfxImageEffectPropTemporalClipAccess, 1);
      if (cuda::driver().ok) {  // Resolve: take CUDA device images, without copying frames to the CPU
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
      if (kind == kOfxTypeClip || changed == "analysis" || changed == "matching" || changed == "offset") {
        // Nuke can stop evaluation on a persistent OFX error before Render is
        // called again. Clear stale diagnostics when its inputs change so a
        // corrected analysis path can actually reach the next render.
        clearMessage(e);
        Instance& i = instance(e);
        std::lock_guard<std::mutex> guard(i.mutex);
        i.lock = Lock();
        i.needNeighbours = false;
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
      // Declare the window on the first evaluation too: Nuke cannot retroactively
      // make undeclared neighbours available after a match failed during Render.
      const double range[2] = {t - 4, t + 4};
      check(prop->propSetDoubleN(out, "OfxImageClipPropFrameRange_Source", 2, range), "frames needed");
      return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) return render(e, in);
    return kOfxStatReplyDefault;
  } catch (const Error& x) {
    logLine("%s failed: %s", action, x.what());
    if (e && std::strcmp(action, kOfxActionDescribe) && std::strcmp(action, kOfxImageEffectActionDescribeInContext))
      message(e, kOfxMessageError, std::string("FilmGate Stabilizer: ") + x.what());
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
extern "C" EXPORT int OfxGetNumberOfPlugins() { return 1; }
extern "C" EXPORT OfxPlugin* OfxGetPlugin(int index) { return index == 0 ? &plugin : nullptr; }
