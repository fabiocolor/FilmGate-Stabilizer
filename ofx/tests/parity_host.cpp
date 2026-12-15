// Parity host: renders frames through the built FilmGate Stabilizer plugin binary, the way an OFX
// application does, so fgs_cli's output can be compared with the plugin's bit for bit.
//   fgs_parity_host PLUGIN.ofx MANIFEST
// The manifest (written by ofx/tests/cli_parity.py) lists the plugin parameters, the clip's frame
// files, the target frames and how to write them:
//   param NAME int|double|string VALUE
//   range FIRST LAST
//   frame NUMBER PATH
//   target NUMBER
//   output DIRECTORY FORMAT(dpx|exr) EXR_PIXEL_TYPE(1|2) EXR_COMPRESSION(0|2|3) DPX_BITS
// Frames are decoded only when the plugin asks for them (fgs_image_io.h, the decoder fgs_cli uses)
// and handed over as RGBA float images with bottom-up rows; RGB sources get alpha 1, as Resolve
// gives them. The plugin's own log (FGS_OFX_LOG) records its per-frame corrections.
#include "ofxImageEffect.h"
#include "ofxMessage.h"
#include "ofxProperty.h"
#include "../src/fgs_image_io.h"
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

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

struct HostImage {
  Props props;
  std::vector<float> pixels;  // RGBA, bottom-up rows
  int width = 0, height = 0, sourceChannels = 4;
};
struct Clip {
  Props props;
  bool output = false;
  std::map<long, std::string> files;                 // source frames
  std::map<long, std::unique_ptr<HostImage>> outputs;  // output images, kept after release
};
enum class Kind { Int, Double, String };
struct Param { Props props; Kind kind = Kind::Int; std::string text; int integer = 0; double real = 0; };
struct Effect { Props props; Clip source, output; std::map<std::string, Param> params; };
Effect& E(OfxImageEffectHandle e) { return *reinterpret_cast<Effect*>(e); }

std::mutex imagesMutex;
std::map<OfxPropertySetHandle, std::unique_ptr<HostImage>> liveSources;  // fetched, not yet released
std::atomic<int> fetched{0}, released{0};
std::string persistent;
int outputWidth = 0, outputHeight = 0;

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

void describeImage(HostImage& im) {
  auto p = H(im.props);
  pSetString(p, kOfxImageEffectPropPixelDepth, 0, kOfxBitDepthFloat);
  pSetString(p, kOfxImageEffectPropComponents, 0, kOfxImageComponentRGBA);
  int bounds[4] = {0, 0, im.width, im.height};
  pSetIntN(p, kOfxImagePropBounds, 4, bounds);
  pSetInt(p, kOfxImagePropRowBytes, 0, im.width * 16);
  pSetPointer(p, kOfxImagePropData, 0, im.pixels.data());
  pSetString(p, kOfxImagePropField, 0, kOfxImageFieldNone);
}

OfxStatus clipGetImage(OfxImageClipHandle c, OfxTime t, const OfxRectD*, OfxPropertySetHandle* p) {
  auto& clip = *reinterpret_cast<Clip*>(c);
  const long frame = std::lround(t);
  if (clip.output) {
    auto& im = clip.outputs[frame];
    if (!im) {
      im = std::make_unique<HostImage>();
      im->width = outputWidth; im->height = outputHeight;
      im->pixels.assign(size_t(im->width) * im->height * 4, 0.f);
      describeImage(*im);
    }
    ++fetched;
    *p = H(im->props);
    return kOfxStatOK;
  }
  auto it = clip.files.find(frame);
  if (it == clip.files.end()) return kOfxStatFailed;
  auto im = std::make_unique<HostImage>();
  try {
    const auto f = fgsio::readFrame(it->second);
    im->width = f.width; im->height = f.height; im->sourceChannels = f.channels;
    im->pixels.assign(size_t(f.width) * f.height * 4, 1.f);
    for (int y = 0; y < f.height; ++y)
      for (int x = 0; x < f.width; ++x)
        for (int k = 0; k < f.channels; ++k)
          im->pixels[(size_t(f.height - 1 - y) * f.width + x) * 4 + k] = f.pixels[(size_t(y) * f.width + x) * f.channels + k];
  } catch (const std::exception& x) {
    std::cerr << "parity host: " << x.what() << "\n";
    return kOfxStatFailed;
  }
  describeImage(*im);
  ++fetched;
  *p = H(im->props);
  std::lock_guard<std::mutex> lock(imagesMutex);
  liveSources[*p] = std::move(im);
  return kOfxStatOK;
}
OfxStatus clipReleaseImage(OfxPropertySetHandle p) {
  ++released;
  std::lock_guard<std::mutex> lock(imagesMutex);
  liveSources.erase(p);  // output images stay with their clip
  return kOfxStatOK;
}
OfxStatus paramDefine(OfxParamSetHandle s, const char* type, const char* n, OfxPropertySetHandle* p) {
  auto& param = reinterpret_cast<Effect*>(s)->params[n];
  const std::string t = type ? type : "";
  param.kind = t == kOfxParamTypeDouble ? Kind::Double : t == kOfxParamTypeString ? Kind::String : Kind::Int;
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
  if (p.kind == Kind::String) *va_arg(a, char**) = p.text.data();
  else if (p.kind == Kind::Double) *va_arg(a, double*) = p.real;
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

[[noreturn]] void fail(const std::string& m) { std::cerr << "parity host FAIL: " << m << "\n"; std::exit(1); }
void verify(bool ok, const std::string& m) { if (!ok) fail(m); }

}  // namespace

int main(int argc, char** argv) {
  verify(argc == 3, "usage: fgs_parity_host PLUGIN.ofx MANIFEST");
  std::ifstream manifest(argv[2]);
  verify(bool(manifest), std::string("cannot read ") + argv[2]);
  struct Setting { std::string name, kind, value; };
  std::vector<Setting> settings;
  bool checkDefaults = false;
  std::vector<long> targets;
  double range[2] = {0, 0};
  std::map<long, std::string> files;
  std::string outDir, format = "dpx";
  int exrType = 1, exrCompression = 3, dpxBits = 10;
  for (std::string line; std::getline(manifest, line);) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream s(line);
    std::string key;
    s >> key;
    if (key == "defaults") checkDefaults = true;
    else if (key == "param") {
      Setting st;
      s >> st.name >> st.kind;
      std::getline(s >> std::ws, st.value);
      settings.push_back(st);
    } else if (key == "range") s >> range[0] >> range[1];
    else if (key == "frame") { long n; std::string path; s >> n; std::getline(s >> std::ws, path); files[n] = path; }
    else if (key == "target") { long n; s >> n; targets.push_back(n); }
    else if (key == "output") s >> std::quoted(outDir) >> format >> exrType >> exrCompression >> dpxBits;
    else fail("unknown manifest line: " + line);
  }
  verify(!targets.empty() && !outDir.empty(), "manifest lacks targets or output");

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
#ifdef _WIN32
  auto lib = LoadLibraryA(argv[1]);
  auto getter = lib ? reinterpret_cast<OfxPlugin* (*)(int)>(GetProcAddress(lib, "OfxGetPlugin")) : nullptr;
#else
  auto lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) std::cerr << dlerror() << "\n";
  auto getter = lib ? reinterpret_cast<OfxPlugin* (*)(int)>(dlsym(lib, "OfxGetPlugin")) : nullptr;
#endif
  verify(getter != nullptr, std::string("load plugin binary ") + argv[1]);
  Props hostProps;
  pSetString(H(hostProps), kOfxPropName, 0, "FilmGate Stabilizer parity host");
  OfxHost provider{H(hostProps), fetchSuite};
  OfxPlugin* plugin = getter(0);
  verify(plugin && std::string(plugin->pluginIdentifier) == "com.fabiocolor.filmgatestabilizer", "plugin identifier");
  plugin->setHost(&provider);
  verify(plugin->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr) == kOfxStatOK, "load");
  Effect effect;
  effect.output.output = true;
  auto handle = reinterpret_cast<OfxImageEffectHandle>(&effect);
  Props context;
  pSetString(H(context), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
  verify(plugin->mainEntry(kOfxActionDescribe, handle, nullptr, nullptr) == kOfxStatOK, "describe");
  verify(plugin->mainEntry(kOfxImageEffectActionDescribeInContext, handle, H(context), nullptr) == kOfxStatOK, "describe in context");
  for (auto& entry : effect.params) {
    auto& p = entry.second;
    if (p.props.ints.count(kOfxParamPropDefault)) p.integer = p.props.ints.at(kOfxParamPropDefault).at(0);
    if (p.props.doubles.count(kOfxParamPropDefault)) p.real = p.props.doubles.at(kOfxParamPropDefault).at(0);
    if (p.props.strings.count(kOfxParamPropDefault)) p.text = p.props.strings.at(kOfxParamPropDefault).at(0);
  }
  verify(plugin->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr) == kOfxStatOK, "create instance");
  for (const auto& st : settings) {
    verify(effect.params.count(st.name) == 1, "the plugin has no parameter " + st.name);
    auto& p = effect.params[st.name];
    // In a default render every value comes from the module descriptor.
    // Compare the CLI settings without overriding any of the host's values.
    if (checkDefaults) {
      const bool same = st.kind == "string" ? p.kind == Kind::String && p.text == st.value
                      : st.kind == "double" ? p.kind == Kind::Double && p.real == std::stod(st.value)
                                            : p.kind == Kind::Int && p.integer == std::stoi(st.value);
      verify(same, "default differs for " + st.name);
      continue;
    }
    if (st.kind == "string") { verify(p.kind == Kind::String, st.name + " is not a string"); p.text = st.value; }
    else if (st.kind == "double") { verify(p.kind == Kind::Double, st.name + " is not a double"); p.real = std::stod(st.value); }
    else { verify(p.kind == Kind::Int, st.name + " is not an integer"); p.integer = std::stoi(st.value); }
  }
  effect.source.files = files;
  pSetDoubleN(H(effect.source.props), kOfxImageEffectPropFrameRange, 2, range);
  const auto first = fgsio::readFrame(files.at(targets.front()), false);
  outputWidth = first.width; outputHeight = first.height;
  std::filesystem::create_directories(outDir);
  int warnings = 0;
  for (long t : targets) {
    Props args, needed;
    pSetDouble(H(args), kOfxPropTime, 0, double(t));
    double scale[2] = {1, 1};
    pSetDoubleN(H(args), kOfxImageEffectPropRenderScale, 2, scale);
    int window[4] = {0, 0, outputWidth, outputHeight};
    pSetIntN(H(args), kOfxImageEffectPropRenderWindow, 4, window);
    pSetString(H(args), kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
    plugin->mainEntry(kOfxImageEffectActionGetFramesNeeded, handle, H(args), H(needed));
    persistent.clear();
    const OfxStatus status = plugin->mainEntry(kOfxImageEffectActionRender, handle, H(args), nullptr);
    verify(status == kOfxStatOK, "render frame " + std::to_string(t) + " status " + std::to_string(status) + ": " + persistent);
    if (!persistent.empty()) { ++warnings; std::cerr << "frame " << t << ": " << persistent << "\n"; }
    // Write the plugin's output with the encoder fgs_cli uses, in the input's own layout.
    fgsio::FrameImage f = fgsio::readFrame(files.at(t), false);
    auto& out = effect.output.outputs.at(t);
    f.pixels.assign(size_t(f.width) * f.height * f.channels, 0.f);
    for (int y = 0; y < f.height; ++y)
      for (int x = 0; x < f.width; ++x)
        for (int k = 0; k < f.channels; ++k)
          f.pixels[(size_t(y) * f.width + x) * f.channels + k] = out->pixels[(size_t(f.height - 1 - y) * f.width + x) * 4 + k];
    std::string name = std::filesystem::path(files.at(t)).filename().string();
    std::vector<uint8_t> bytes;
    const bool toDpx = format == "dpx";
    if (toDpx != (f.format == fgsio::Format::Dpx)) {
      const size_t dot = name.find_last_of('.');
      name = name.substr(0, dot) + (toDpx ? ".dpx" : ".exr");
    }
    if (toDpx) {
      if (f.format != fgsio::Format::Dpx) fgsio::makeDpxHeader(f, dpxBits);
      bytes = fgsio::encodeDpx(f);
    } else {
      bytes = fgsio::encodeExr(f, exrType, exrCompression);
    }
    fgsio::writeAll((std::filesystem::path(outDir) / name).string(), bytes, false);
    effect.output.outputs.erase(t);
  }
  verify(plugin->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr) == kOfxStatOK, "destroy instance");
  verify(fetched == released, "image fetch/release imbalance: " + std::to_string(fetched) + " / " + std::to_string(released));
  std::cout << "rendered=" << targets.size() << " warnings=" << warnings << " fetched=" << fetched << " released=" << released << "\n";
  return 0;
}
