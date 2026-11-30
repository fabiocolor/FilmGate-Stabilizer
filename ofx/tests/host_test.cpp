// Minimal in-process OFX host: drives the GateLock plugin with frames numbered however the test
// says, and checks frame matching and pixels against render.py's output.
//   host_test GateLock.ofx.txt source.f32 expected.f32 frames width height first_host_frame
// source/expected: frames x height x width x 3 float32, top-down rows.
#include "../src/GateLockOFX.cpp"
#include <cstdarg>
#include <iostream>
#include <atomic>

struct Props {
  std::map<std::string, std::vector<int>> ints;
  std::map<std::string, std::vector<double>> doubles;
  std::map<std::string, std::vector<std::string>> strings;
  std::map<std::string, std::vector<void*>> pointers;
};
Props& P(OfxPropertySetHandle p) { return *reinterpret_cast<Props*>(p); }
OfxPropertySetHandle H(Props& p) { return reinterpret_cast<OfxPropertySetHandle>(&p); }
template <class T> OfxStatus setv(std::map<std::string, std::vector<T>>& m, const char* k, int i, T v) {
  auto& a = m[k];
  if (int(a.size()) <= i) a.resize(size_t(i + 1));
  a[size_t(i)] = v;
  return kOfxStatOK;
}
template <class T> OfxStatus getv(std::map<std::string, std::vector<T>>& m, const char* k, int i, T* v) {
  auto it = m.find(k);
  if (it == m.end() || i < 0 || i >= int(it->second.size())) return kOfxStatErrUnknown;
  *v = it->second[size_t(i)];
  return kOfxStatOK;
}
OfxStatus pSetInt(OfxPropertySetHandle p, const char* k, int i, int v) { return setv(P(p).ints, k, i, v); }
OfxStatus pGetInt(OfxPropertySetHandle p, const char* k, int i, int* v) { return getv(P(p).ints, k, i, v); }
OfxStatus pSetDouble(OfxPropertySetHandle p, const char* k, int i, double v) { return setv(P(p).doubles, k, i, v); }
OfxStatus pGetDouble(OfxPropertySetHandle p, const char* k, int i, double* v) { return getv(P(p).doubles, k, i, v); }
OfxStatus pSetPointer(OfxPropertySetHandle p, const char* k, int i, void* v) { return setv(P(p).pointers, k, i, v); }
OfxStatus pGetPointer(OfxPropertySetHandle p, const char* k, int i, void** v) { return getv(P(p).pointers, k, i, v); }
OfxStatus pSetString(OfxPropertySetHandle p, const char* k, int i, const char* v) { return setv(P(p).strings, k, i, std::string(v)); }
OfxStatus pGetString(OfxPropertySetHandle p, const char* k, int i, char** v) {
  auto it = P(p).strings.find(k);
  if (it == P(p).strings.end() || i < 0 || i >= int(it->second.size())) return kOfxStatErrUnknown;
  *v = it->second[size_t(i)].data();
  return kOfxStatOK;
}
OfxStatus pSetIntN(OfxPropertySetHandle p, const char* k, int n, const int* v) { for (int i = 0; i < n; ++i) pSetInt(p, k, i, v[i]); return kOfxStatOK; }
OfxStatus pGetIntN(OfxPropertySetHandle p, const char* k, int n, int* v) { for (int i = 0; i < n; ++i) if (auto s = pGetInt(p, k, i, &v[i])) return s; return kOfxStatOK; }
OfxStatus pSetDoubleN(OfxPropertySetHandle p, const char* k, int n, const double* v) { for (int i = 0; i < n; ++i) pSetDouble(p, k, i, v[i]); return kOfxStatOK; }
OfxStatus pGetDoubleN(OfxPropertySetHandle p, const char* k, int n, double* v) { for (int i = 0; i < n; ++i) if (auto s = pGetDouble(p, k, i, &v[i])) return s; return kOfxStatOK; }

struct TestImage {
  Props props;
  std::vector<float> pixels;
  std::vector<uint8_t> packed;
};
struct Clip { Props props; std::map<long, TestImage*> frames; };
struct Param { Props props; std::string text; int integer = 0; double real = 0; bool isDouble = false; };
struct Effect { Props props; Clip source, output; std::map<std::string, Param> params; };
Effect& E(OfxImageEffectHandle e) { return *reinterpret_cast<Effect*>(e); }
std::atomic<int> fetched{0}, released{0}, neighbourFetches{0};
thread_local long renderingTime = 0;
thread_local std::string persistent;

OfxStatus getPropertySet(OfxImageEffectHandle e, OfxPropertySetHandle* p) { *p = H(E(e).props); return kOfxStatOK; }
OfxStatus getParamSet(OfxImageEffectHandle e, OfxParamSetHandle* p) { *p = reinterpret_cast<OfxParamSetHandle>(&E(e)); return kOfxStatOK; }
OfxStatus clipDefine(OfxImageEffectHandle e, const char* n, OfxPropertySetHandle* p) {
  *p = H(std::string(n) == kOfxImageEffectOutputClipName ? E(e).output.props : E(e).source.props);
  return kOfxStatOK;
}
OfxStatus clipGetHandle(OfxImageEffectHandle e, const char* n, OfxImageClipHandle* c, OfxPropertySetHandle* p) {
  Clip& clip = std::string(n) == kOfxImageEffectOutputClipName ? E(e).output : E(e).source;
  *c = reinterpret_cast<OfxImageClipHandle>(&clip);
  if (p) *p = H(clip.props);
  return kOfxStatOK;
}
OfxStatus clipGetPropertySet(OfxImageClipHandle c, OfxPropertySetHandle* p) { *p = H(reinterpret_cast<Clip*>(c)->props); return kOfxStatOK; }
OfxStatus clipGetImage(OfxImageClipHandle c, OfxTime t, const OfxRectD*, OfxPropertySetHandle* p) {
  auto& clip = *reinterpret_cast<Clip*>(c);
  auto it = clip.frames.find(std::lround(t));
  if (it == clip.frames.end()) return kOfxStatFailed;
  if (std::lround(t) != renderingTime) ++neighbourFetches;
  ++fetched;
  *p = H(it->second->props);
  return kOfxStatOK;
}
OfxStatus clipReleaseImage(OfxPropertySetHandle) { ++released; return kOfxStatOK; }
OfxStatus paramDefine(OfxParamSetHandle s, const char* type, const char* n, OfxPropertySetHandle* p) {
  auto& param = reinterpret_cast<Effect*>(s)->params[n];
  param.isDouble = type && std::string(type) == kOfxParamTypeDouble;
  if (param.isDouble) param.real = 1.0;  // strength 1; tests set other values explicitly
  if (type && std::string(type) == kOfxParamTypeBoolean) param.integer = 1;
  *p = H(param.props);
  return kOfxStatOK;
}
OfxStatus paramGetHandle(OfxParamSetHandle s, const char* n, OfxParamHandle* h, OfxPropertySetHandle* p) {
  auto& e = *reinterpret_cast<Effect*>(s);
  if (!e.params.count(n)) return kOfxStatErrUnknown;
  *h = reinterpret_cast<OfxParamHandle>(&e.params[n]);
  if (p) *p = H(e.params[n].props);
  return kOfxStatOK;
}
OfxStatus paramGetValueAtTime(OfxParamHandle h, OfxTime time, ...) {
  auto& p = *reinterpret_cast<Param*>(h);
  va_list a;
  va_start(a, time);
  // The plugin asks for strings with char** and integers/choices with int*.
  if (P(H(p.props)).strings.count(kOfxParamPropStringMode)) *va_arg(a, char**) = p.text.data();
  else if (p.isDouble) *va_arg(a, double*) = p.real;
  else *va_arg(a, int*) = p.integer;
  va_end(a);
  return kOfxStatOK;
}
OfxStatus setPersistent(void*, const char*, const char*, const char* format, ...) {
  char text[2048];
  va_list a;
  va_start(a, format);
  std::vsnprintf(text, sizeof text, format, a);
  va_end(a);
  persistent = text;
  return kOfxStatOK;
}
OfxStatus clearPersistent(void*) { persistent.clear(); return kOfxStatOK; }

OfxPropertySuiteV1 propertySuite{};
OfxParameterSuiteV1 parameterSuite{};
OfxImageEffectSuiteV1 effectSuite{};
OfxMessageSuiteV2 messageSuite{};
const void* fetchSuite(OfxPropertySetHandle, const char* name, int version) {
  if (!std::strcmp(name, kOfxPropertySuite) && version == 1) return &propertySuite;
  if (!std::strcmp(name, kOfxParameterSuite) && version == 1) return &parameterSuite;
  if (!std::strcmp(name, kOfxImageEffectSuite) && version == 1) return &effectSuite;
  if (!std::strcmp(name, kOfxMessageSuite) && version == 2) return &messageSuite;
  return nullptr;
}

void fail(const std::string& m) { std::cerr << "FAIL: " << m << "\n"; std::exit(1); }
void verify(bool ok, const std::string& m) { if (!ok) fail(m); }

TestImage* makeImage(const float* rgb, int w, int h) {
  auto* im = new TestImage();
  im->pixels.assign(size_t(w) * h * 4, 0.f);
  // OFX rows run bottom-up.
  if (rgb)
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        float* d = &im->pixels[(size_t(h - 1 - y) * w + x) * 4];
        for (int c = 0; c < 3; ++c) d[c] = rgb[(size_t(y) * w + x) * 3 + c];
        d[3] = 1.f;
      }
  auto p = H(im->props);
  pSetString(p, kOfxImageEffectPropPixelDepth, 0, kOfxBitDepthFloat);
  pSetString(p, kOfxImageEffectPropComponents, 0, kOfxImageComponentRGBA);
  int bounds[4] = {0, 0, w, h};
  pSetIntN(p, kOfxImagePropBounds, 4, bounds);
  pSetInt(p, kOfxImagePropRowBytes, 0, w * 16);
  pSetPointer(p, kOfxImagePropData, 0, im->pixels.data());
  return im;
}
std::vector<float> readRaw(const char* path, size_t count) {
  std::ifstream f(path, std::ios::binary);
  std::vector<float> v(count);
  f.read(reinterpret_cast<char*>(v.data()), std::streamsize(count * 4));
  verify(bool(f), std::string("read ") + path);
  return v;
}

int main(int argc, char** argv) {
  verify(argc == 8, "usage: host_test GateLock.ofx.txt source.f32 expected.f32 frames width height first_host_frame");
  const int n = std::stoi(argv[4]), w = std::stoi(argv[5]), h = std::stoi(argv[6]);
  const long first = std::stol(argv[7]);
  const size_t frameSize = size_t(w) * h * 3;
  auto source = readRaw(argv[2], frameSize * n), expected = readRaw(argv[3], frameSize * n);

  propertySuite = {pSetPointer, pSetString, pSetDouble, pSetInt, nullptr, nullptr, pSetDoubleN, pSetIntN,
                   pGetPointer, pGetString, pGetDouble, pGetInt, nullptr, nullptr, pGetDoubleN, pGetIntN, nullptr, nullptr};
  parameterSuite.paramDefine = paramDefine;
  parameterSuite.paramGetHandle = paramGetHandle;
  parameterSuite.paramGetValueAtTime = paramGetValueAtTime;
  effectSuite.getPropertySet = getPropertySet;
  effectSuite.getParamSet = getParamSet;
  effectSuite.clipDefine = clipDefine;
  effectSuite.clipGetHandle = clipGetHandle;
  effectSuite.clipGetPropertySet = clipGetPropertySet;
  effectSuite.clipGetImage = clipGetImage;
  effectSuite.clipReleaseImage = clipReleaseImage;
  messageSuite.setPersistentMessage = setPersistent;
  messageSuite.clearPersistentMessage = clearPersistent;
  Props hostProps;
  pSetString(H(hostProps), kOfxPropName, 0, "gatelock.test.host");
  OfxHost provider{H(hostProps), fetchSuite};
  OfxPlugin* plugin = OfxGetPlugin(0);
  plugin->setHost(&provider);
  verify(plugin->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr) == kOfxStatOK, "load");

  Effect effect;
  auto handle = reinterpret_cast<OfxImageEffectHandle>(&effect);
  Props context;
  pSetString(H(context), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
  verify(plugin->mainEntry(kOfxActionDescribe, handle, nullptr, nullptr) == kOfxStatOK, "describe");
  verify(plugin->mainEntry(kOfxImageEffectActionDescribeInContext, handle, H(context), nullptr) == kOfxStatOK, "describe in context");
  verify(effect.params.size() == 4, "four parameters");
  effect.params["lobes"].integer = 32;
  verify(plugin->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr) == kOfxStatOK, "create instance");

  auto load = [&](const std::vector<float>& pixels, long firstTime, bool reversed) {
    for (auto& f : effect.source.frames) delete f.second;
    for (auto& f : effect.output.frames) delete f.second;
    effect.source.frames.clear();
    effect.output.frames.clear();
    for (int i = 0; i < n; ++i) {
      const int k = reversed ? n - 1 - i : i;
      effect.source.frames[firstTime + i] = makeImage(pixels.data() + frameSize * size_t(k), w, h);
      effect.output.frames[firstTime + i] = makeImage(nullptr, w, h);
    }
    double range[2] = {double(firstTime), double(firstTime + n - 1)};
    pSetDoubleN(H(effect.source.props), kOfxImageEffectPropFrameRange, 2, range);
    Props changed;
    pSetString(H(changed), kOfxPropType, 0, kOfxTypeClip);
    plugin->mainEntry(kOfxActionInstanceChanged, handle, H(changed), nullptr);
  };
  auto renderAt = [&](long t) {
    Props args;
    pSetDouble(H(args), kOfxPropTime, 0, double(t));
    renderingTime = t;
    const auto status = plugin->mainEntry(kOfxImageEffectActionRender, handle, H(args), nullptr);
    verify(status == kOfxStatOK, "render at " + std::to_string(t) + ": " + persistent);
  };
  auto rgbError = [&](long t, const float* want) {
    const auto& px = effect.output.frames[t]->pixels;
    double worst = 0;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        for (int c = 0; c < 3; ++c)
          worst = std::max(worst, double(std::abs(px[(size_t(h - 1 - y) * w + x) * 4 + c] - want[(size_t(y) * w + x) * 3 + c])));
    return worst;
  };

  effect.params["analysis"].text = argv[1];
  // 1. Automatic matching with host frames numbered from `first`, rendered out of order.
  load(source, first, false);
  std::vector<int> order;
  for (int i = 0; i < n; ++i) order.push_back(i);
  std::rotate(order.begin(), order.begin() + n / 2, order.end());
  double worst = 0;
  for (int i : order) {
    renderAt(first + i);
    verify(persistent.empty(), "no warning for frame " + std::to_string(i) + ": " + persistent);
    worst = std::max(worst, rgbError(first + i, expected.data() + frameSize * i));
  }
  std::cout << "automatic, host frames from " << first << ": max error to render.py " << worst << ", neighbour fetches " << neighbourFetches << "\n";
  verify(worst < 2e-4, "pixels match render.py");
  verify(neighbourFetches <= 8, "neighbours are fetched only while matching");

  // 2. Frame offset mode: analysis frame number = host frame + offset.
  effect.params["matching"].integer = 1;
  effect.params["offset"].integer = 0;
  load(source, 1001, false);  // the fixture analysis numbers frames from 1001
  for (int i = 0; i < n; ++i) {
    renderAt(1001 + i);
    worst = std::max(worst, rgbError(1001 + i, expected.data() + frameSize * i));
  }
  std::cout << "frame offset mode: max error " << worst << "\n";
  verify(worst < 2e-4, "frame offset pixels");
  effect.params["matching"].integer = 0;

  // 3. The analysed frames in reverse order: each picture still gets its own correction.
  load(source, 5000, true);
  worst = 0;
  for (int i = 0; i < n; ++i) {
    renderAt(5000 + i);
    worst = std::max(worst, rgbError(5000 + i, expected.data() + frameSize * size_t(n - 1 - i)));
  }
  std::cout << "reversed clip: max error to each picture's own correction " << worst << "\n";
  verify(worst < 2e-4, "frames are recognised by their picture, not their order");

  // 4. A clip that is not the analysed one (mirrored): left untouched, never given a correction.
  std::vector<float> mirrored(source.size());
  for (int f = 0; f < n; ++f)
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        for (int c = 0; c < 3; ++c)
          mirrored[frameSize * f + (size_t(y) * w + x) * 3 + c] = source[frameSize * f + (size_t(y) * w + (w - 1 - x)) * 3 + c];
  load(mirrored, 7000, false);
  int untouched = 0;
  for (int i = 0; i < n; ++i) {
    renderAt(7000 + i);
    if (rgbError(7000 + i, mirrored.data() + frameSize * i) == 0 && !persistent.empty()) ++untouched;
  }
  std::cout << "foreign clip: " << untouched << " of " << n << " frames left untouched; message: " << persistent << "\n";
  verify(untouched == n, "a clip that is not the analysed one is never corrected");

  // 5. A graded and repositioned picture (gain, gamma, moved 2 px right and 1 px down): its edges
  // no longer sit where the analysis measured them, so it is matched by the weave of the frames
  // around it, and each frame gets its analysed correction.
  {
    const auto analysis = gatelock::readAnalysis(argv[1]);
    std::vector<float> graded(source.size(), 0.f);
    for (int f = 0; f < n; ++f)
      for (int y = 1; y < h; ++y)
        for (int x = 2; x < w; ++x)
          for (int c = 0; c < 3; ++c) {
            const float v = source[frameSize * f + (size_t(y - 1) * w + (x - 2)) * 3 + c];
            graded[frameSize * f + (size_t(y) * w + x) * 3 + c] = 1.1f * std::pow(std::max(v, 0.f), 0.8f);
          }
    effect.params["matching"].integer = 0;
    load(graded, 9000, false);
    const int before = neighbourFetches;
    worst = 0;
    for (int i : order) {
      renderAt(9000 + i);
      verify(persistent.empty(), "graded frame matched: " + persistent);
      std::vector<float> want(frameSize);
      const auto& f = analysis.frames[size_t(i)];
      const float* g = graded.data() + frameSize * i;
      gatelock::shiftInto([&](int y) { return g + size_t(y) * w * 3; }, [&](int y) { return want.data() + size_t(y) * w * 3; }, w, h, 3, 3,
                          false, f.dx, f.dy, 32);
      worst = std::max(worst, rgbError(9000 + i, want.data()));
    }
    std::cout << "graded, repositioned clip: max error " << worst << ", neighbour fetches " << neighbourFetches - before << "\n";
    verify(worst < 2e-4 && neighbourFetches > before, "graded clip matched by the weave window");
  }

  verify(plugin->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr) == kOfxStatOK, "destroy");
  verify(fetched == released, "every image released");
  std::cout << "host test passed\n";
  return 0;
}
