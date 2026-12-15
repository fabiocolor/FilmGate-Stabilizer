// Contract host for the scenario matrix. Shares suite stubs with the legacy smoke host,
// but dynamically loads the separately built plugin, like an application does.
#define main legacy_smoke_main
#include "host_test.cpp"
#undef main
#include <filesystem>
#include <functional>
#ifdef __APPLE__
#import <Metal/Metal.h>
#endif
thread_local bool cancelled = false;
std::function<void(OfxImageClipHandle,OfxTime)> beforeImage;
OfxStatus reentrantImage(OfxImageClipHandle c, OfxTime t, const OfxRectD* r, OfxPropertySetHandle* p) {
  if (beforeImage) beforeImage(c,t);
  return clipGetImage(c,t,r,p);
}
int abortRender(OfxImageEffectHandle) { return cancelled ? 1 : 0; }

int main(int argc, char** argv) {
  verify(argc == 3 || argc == 4, "scenario_host PLUGIN CASE_DIRECTORY [cuda]");
  const bool gpu = argc == 4 && std::string(argv[3]) == "cuda";
#ifdef __APPLE__
  const bool metalGpu = argc == 4 && std::string(argv[3]) == "metal";
  id<MTLDevice> metalDevice = metalGpu ? MTLCreateSystemDefaultDevice() : nil;
  id<MTLCommandQueue> metalQueue = [metalDevice newCommandQueue];
  std::map<TestImage*, id<MTLBuffer>> metalImages;
#endif
  gatelock::cuda::CUcontext gpuContext = nullptr;
  std::map<TestImage*, gatelock::cuda::CUdeviceptr> deviceImages;
  if (gpu) {
    verify(gatelock::cuda::driver().ok, "CUDA driver initialization");
#ifdef _WIN32
    auto cudaLib = GetModuleHandleA("nvcuda.dll");
    auto create = reinterpret_cast<int(GL_CUDA_API*)(gatelock::cuda::CUcontext*, unsigned, int)>(GetProcAddress(cudaLib, "cuCtxCreate_v2"));
#else
    auto cudaLib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    auto create = reinterpret_cast<int(*)(gatelock::cuda::CUcontext*, unsigned, int)>(dlsym(cudaLib, "cuCtxCreate_v2"));
#endif
    verify(create && create(&gpuContext, 0, 0) == 0, "create owned CUDA test context on device 0");
  }
  const std::string root = argv[2];
  std::ifstream spec(root + "/case.txt");
  int w, h, c, n, sign, padding, ox, oy, mode, offset, lobes, statusWant, warningWant, repeats, declared;
  double scale;
  spec >> w >> h >> c >> n >> sign >> padding >> ox >> oy >> mode >> offset >> lobes >> statusWant >> warningWant >> repeats >> declared >> scale;
  verify(bool(spec), "case metadata");
  std::string field, depth;
  spec >> field >> depth;
  const bool dustBuster = std::filesystem::exists(root + "/dustbuster");
  const bool resolveStatus = std::filesystem::exists(root + "/resolve_status");
  const bool exclusiveRange = std::filesystem::exists(root + "/exclusive_range");
  const bool fractionalRange = std::filesystem::exists(root + "/fractional_range");
  const bool packedWindow = std::filesystem::exists(root + "/packed_window");
  const int sampleBytes = dustBuster ? (depth == kOfxBitDepthShort ? 2 : 1) : 4;
  const double maxSample = sampleBytes == 1 ? 255.0 : 65535.0;
  std::vector<double> times(n);
  for (auto& t : times) spec >> t;
  const size_t frameSize = size_t(w) * h * c;
  const auto source = readRaw((root + "/source.f32").c_str(), frameSize * n);
  auto expected = readRaw((root + "/expected.f32").c_str(), frameSize * n);
  propertySuite = {pSetPointer, pSetString, pSetDouble, pSetInt, nullptr, nullptr, pSetDoubleN, pSetIntN,
                   pGetPointer, pGetString, pGetDouble, pGetInt, nullptr, nullptr, pGetDoubleN, pGetIntN, nullptr, nullptr};
  if (std::filesystem::exists(root + "/no_ui_hints")) {
    propertySuite.propSetInt = [](OfxPropertySetHandle p, const char* name, int index, int value) -> OfxStatus {
      if (!std::strcmp(name, kOfxParamPropGroupOpen) || !std::strcmp(name, kOfxParamPropStringFilePathExists))
        return kOfxStatErrUnknown;
      return pSetInt(p, name, index, value);
    };
  }
  parameterSuite.paramDefine = paramDefine;
  parameterSuite.paramGetHandle = paramGetHandle;
  parameterSuite.paramGetValueAtTime = paramGetValueAtTime;
  parameterSuite.paramSetValue = paramSetValue;
  effectSuite.getPropertySet = getPropertySet;
  effectSuite.getParamSet = getParamSet;
  effectSuite.clipDefine = clipDefine;
  effectSuite.clipGetHandle = clipGetHandle;
  effectSuite.clipGetPropertySet = clipGetPropertySet;
  effectSuite.clipGetImage = reentrantImage;
  effectSuite.clipReleaseImage = clipReleaseImage;
  effectSuite.abort = abortRender;
  messageSuite.setPersistentMessage = setPersistent;
  messageSuite.clearPersistentMessage = clearPersistent;
#ifdef _WIN32
  auto lib = LoadLibraryA(argv[1]);
  auto getter = lib ? reinterpret_cast<OfxPlugin*(*)(int)>(GetProcAddress(lib, "OfxGetPlugin")) : nullptr;
#else
  auto lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  auto getter = lib ? reinterpret_cast<OfxPlugin*(*)(int)>(dlsym(lib, "OfxGetPlugin")) : nullptr;
#endif
  verify(getter != nullptr, "load actual plugin binary");
  Props hostProps;
  const char* hostLabel = dustBuster ? "Dustbuster" : (resolveStatus || exclusiveRange || fractionalRange) ? "DaVinciResolve" : "GateLock scenario contract host";
  pSetString(H(hostProps), kOfxPropName, 0, hostLabel);
  OfxHost provider{H(hostProps), fetchSuite};
  OfxPlugin* plugin = getter(0);
  verify(plugin && plugin->pluginVersionMajor == FGS_VERSION_MAJOR &&
         plugin->pluginVersionMinor == FGS_VERSION_MINOR, "plugin version does not match the build");
  plugin->setHost(&provider);
  verify(plugin->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr) == kOfxStatOK, "load");
  Effect effect;
  auto handle = reinterpret_cast<OfxImageEffectHandle>(&effect);
  Props context;
  pSetString(H(context), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
  verify(plugin->mainEntry(kOfxActionDescribe, handle, nullptr, nullptr) == kOfxStatOK, "describe");
  if (dustBuster) {
    const auto& offered = effect.props.strings.at(kOfxImageEffectPropSupportedPixelDepths);
    verify(std::find(offered.begin(), offered.end(), depth) != offered.end(), "advertise the packed depth");
  }
  verify(plugin->mainEntry(kOfxImageEffectActionDescribeInContext, handle, H(context), nullptr) == kOfxStatOK, "context");
  verify(plugin->mainEntry(kOfxActionCreateInstance, handle, nullptr, nullptr) == kOfxStatOK, "create");
  // A factory case starts with exactly the values advertised by the plugin.
  // Any lines after the pixel tolerance are individual manual control changes.
  double liveTolerance = -1;
  std::ifstream controls(root + "/controls.txt");
  if (controls) {
    for (auto& entry : effect.params) {
      auto& p = entry.second;
      if (p.props.ints.count(kOfxParamPropDefault)) p.integer = p.props.ints.at(kOfxParamPropDefault).at(0);
      if (p.props.doubles.count(kOfxParamPropDefault)) p.real = p.props.doubles.at(kOfxParamPropDefault).at(0);
      if (p.props.strings.count(kOfxParamPropDefault)) p.text = p.props.strings.at(kOfxParamPropDefault).at(0);
    }
    verify(effect.params.at("track").integer == 2 && effect.params.at("reference_mode").integer == 0 &&
           effect.params.at("perf_side").integer == 2 && effect.params.at("axes").integer == 0 &&
           effect.params.at("correct_rotation").integer == 0 && effect.params.at("search").real == 2.5 &&
           effect.params.at("strength").real == 1.0 && effect.params.at("lobes").integer == 32,
           "unexpected factory defaults");
    verify(bool(controls >> liveTolerance) && liveTolerance >= 0, "missing pixel tolerance");
    std::string key;
    while (controls >> key) {
      auto& p = effect.params.at(key);
      if (p.isDouble) controls >> p.real;
      else controls >> p.integer;
      verify(bool(controls), "invalid manual control " + key);
    }
  } else {
    effect.params["analysis"].text = std::filesystem::exists(root + "/empty_path") ? "" : root + "/analysis.txt";
    effect.params["matching"].integer = mode;
    effect.params["offset"].integer = offset;
    effect.params["lobes"].integer = lobes;
    effect.params["opaque_border"].integer = std::filesystem::exists(root+"/transparent_border") ? 0 : 1;
    if (resolveStatus) {
      effect.params["track"].integer = 1;
      effect.params["perf_side"].integer = 1;
    }
    // Live tracking: no analysis file; live.txt holds track, search (% of width), fill gaps and the
    // largest allowed mean pixel error against the reference rendered with the true weave.
    if (std::filesystem::exists(root + "/live.txt")) {
      std::ifstream live(root + "/live.txt");
      live >> effect.params["track"].integer >> effect.params["search"].real >> effect.params["fill_gaps"].integer >> liveTolerance;
      effect.params["analysis"].text = "";
      effect.params["strength"].real = 1.0;
      effect.params["axes"].integer = 0;
      effect.params["perf_side"].integer = 0;
      for (const char* k : {"edge_left", "edge_right", "edge_top", "edge_bottom"}) effect.params[k].integer = 1;
      int side = 0;  // optional: perforation side (0 left, 1 right, 2 automatic)
      if (live >> side) effect.params["perf_side"].integer = side;
      int referenceMode = 1;  // optional: 0 automatic (the middle of the clip), 1 the Reference Frame
      live >> referenceMode;
      effect.params["reference_mode"].integer = live ? referenceMode : 1;
      int reference = 0;  // optional: the Reference Frame
      if (live >> reference) effect.params["reference"].integer = reference;
    }
  }
  const int pitch = w * c + padding;
  auto transfer = [&](TestImage* im, bool upload) {
    using namespace gatelock::cuda;
    auto pointer = deviceImages.at(im);
    ContextScope scope(reinterpret_cast<void*>(pointer));
    Memcpy2D copy{};
    copy.srcMemoryType = upload ? kHost : kDevice;
    copy.dstMemoryType = upload ? kDevice : kHost;
    copy.srcHost = im->pixels.data(); copy.dstHost = im->pixels.data();
    copy.srcDevice = pointer; copy.dstDevice = pointer;
    copy.WidthInBytes = im->pixels.size()*4; copy.Height = 1;
    copy.srcPitch = copy.dstPitch = copy.WidthInBytes;
    gatelock::cuda::check(driver().Memcpy2DAsync(&copy, nullptr), "test image copy");
    gatelock::cuda::check(driver().StreamSynchronize(nullptr), "test image sync");
  };
  auto make = [&](const float* pixels) {
    auto* im = new TestImage();
    im->pixels.assign(size_t(pitch) * h + 32, -9876.f);
    float* data = im->pixels.data() + 16 + (sign < 0 ? (h - 1) * pitch : 0);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w * c; ++x)
        data[(h - 1 - y) * sign * pitch + x] = pixels ? pixels[size_t(y) * w * c + x] : -1234.f;
    auto p = H(im->props);
    pSetString(p, kOfxImageEffectPropPixelDepth, 0, depth.c_str());
    pSetString(p, kOfxImageEffectPropComponents, 0, c == 3 ? kOfxImageComponentRGB : kOfxImageComponentRGBA);
    int bounds[] = {ox, oy, ox+w, oy+h};
    pSetIntN(p, kOfxImagePropBounds, 4, bounds);
    pSetInt(p, kOfxImagePropRowBytes, 0, sign * pitch * sampleBytes);
    pSetPointer(p, kOfxImagePropData, 0, data);
    if (dustBuster) {
      im->packed.assign((size_t(pitch) * h + 32) * sampleBytes, 0xcd);
      auto* first = im->packed.data() + (16 + (sign < 0 ? (h - 1) * pitch : 0)) * sampleBytes;
      pSetPointer(p, kOfxImagePropData, 0, first);
      if (pixels) {
        for (int y = 0; y < h; ++y) {
          auto* dst = first + (h - 1 - y) * sign * pitch * sampleBytes;
          for (int x = 0; x < w * c; ++x) {
            const auto value = static_cast<uint16_t>(std::lround(pixels[size_t(y) * w * c + x] * maxSample));
            if (sampleBytes == 1) dst[x] = static_cast<uint8_t>(value);
            else std::memcpy(dst + x * 2, &value, sizeof(value));
          }
        }
      }
    }
    if (gpu) {
      gatelock::cuda::CUdeviceptr pointer;
      gatelock::cuda::check(gatelock::cuda::driver().MemAlloc(&pointer, im->pixels.size()*4), "test allocation");
      deviceImages[im] = pointer;
      transfer(im, true);
      pSetPointer(p, kOfxImagePropData, 0, reinterpret_cast<void*>(pointer + (data-im->pixels.data())*4));
    }
#ifdef __APPLE__
    if (metalGpu) {
      verify(sign>0, "Metal native buffers require positive row bytes");
      auto buffer=[metalDevice newBufferWithBytes:data length:size_t(pitch)*h*4 options:MTLResourceStorageModeShared];
      verify(buffer!=nil,"allocate native Metal image");metalImages[im]=buffer;
      pSetPointer(p,kOfxImagePropData,0,(__bridge void*)buffer);
    }
#endif
    pSetString(p, kOfxImagePropField, 0, std::filesystem::exists(root+"/empty_image_field") ? "" : field.c_str());
    return im;
  };
  for (int i = 0; i < n; ++i) {
    auto t = std::lround(times[i]);
    effect.source.frames[t] = make(source.data() + frameSize*i);
    effect.output.frames[t] = make(nullptr);
    if (std::filesystem::exists(root+"/bad_stride")) pSetInt(H(effect.source.frames[t]->props), kOfxImagePropRowBytes, 0, 4);
    if (std::filesystem::exists(root+"/different_origin")) {
      int bounds[] = {ox+1, oy, ox+w+1, oy+h};
      pSetIntN(H(effect.output.frames[t]->props), kOfxImagePropBounds, 4, bounds);
    }
  }
  double range[] = {*std::min_element(times.begin(), times.end()), *std::max_element(times.begin(), times.end())};
  if (exclusiveRange) range[1] += 1.0;
  if (fractionalRange) { range[0] += 0.2; range[1] -= 0.2; }
  pSetDoubleN(H(effect.source.props), kOfxImageEffectPropFrameRange, 2, range);
  Effect inner;
  auto innerHandle = reinterpret_cast<OfxImageEffectHandle>(&inner);
  const bool nested = std::filesystem::exists(root+"/reentrant_source");
  if (nested) {
    verify(plugin->mainEntry(kOfxImageEffectActionDescribeInContext,innerHandle,H(context),nullptr)==kOfxStatOK,"inner context");
    verify(plugin->mainEntry(kOfxActionCreateInstance,innerHandle,nullptr,nullptr)==kOfxStatOK,"inner create");
    inner.params["analysis"].text=effect.params["analysis"].text;
    inner.params["opaque_border"].integer=1;
    inner.params["matching"].integer=1; inner.params["lobes"].integer=32;
    inner.source.frames=effect.source.frames;
    for (auto& kv : inner.source.frames) inner.output.frames[kv.first]=make(nullptr);
    beforeImage = [&](OfxImageClipHandle clip, OfxTime when) {
      static thread_local bool active=false;
      if (active || clip != reinterpret_cast<OfxImageClipHandle>(&effect.source)) return;
      active=true;
      Props args;
      pSetDouble(H(args),kOfxPropTime,0,when);
      double scales[]={scale,scale}; pSetDoubleN(H(args),kOfxImageEffectPropRenderScale,2,scales);
      int window[]={ox,oy,ox+w,oy+h}; pSetIntN(H(args),kOfxImageEffectPropRenderWindow,4,window);
      if(gpu) pSetInt(H(args),kGateLockCudaEnabled,0,1);
#ifdef __APPLE__
      if(metalGpu) {pSetInt(H(args),"OfxImageEffectPropMetalEnabled",0,1);pSetPointer(H(args),"OfxImageEffectPropMetalCommandQueue",0,(__bridge void*)metalQueue);}
#endif
      verify(plugin->mainEntry(kOfxImageEffectActionRender,innerHandle,H(args),nullptr)==kOfxStatOK,"inner reentrant render");
      active=false;
    };
  }
  if(std::filesystem::exists(root+"/progressive_clips")) {
    pSetString(H(effect.source.props),kOfxImageClipPropFieldOrder,0,kOfxImageFieldNone);
    pSetString(H(effect.output.props),kOfxImageClipPropFieldOrder,0,kOfxImageFieldNone);
  }
  if(std::filesystem::exists(root+"/interlaced_clips")) pSetString(H(effect.source.props),kOfxImageClipPropFieldOrder,0,kOfxImageFieldLower);
  double worst = 0;
  int warnings = 0, bypassed = 0;
  for (int rep = 0; rep < repeats; ++rep) {
    if (rep == 1 && std::filesystem::exists(root+"/analysis2.txt")) {
      const auto stamp = std::filesystem::last_write_time(root+"/analysis.txt");
      std::filesystem::copy_file(root+"/analysis2.txt", root+"/analysis.txt", std::filesystem::copy_options::overwrite_existing);
      std::filesystem::last_write_time(root+"/analysis.txt", stamp);
      expected = readRaw((root+"/expected2.f32").c_str(), frameSize*n);
    }
    auto renderOne = [&](int i) {
      Props args, needed;
      pSetDouble(H(args), kOfxPropTime, 0, times[i]);
      double scales[] = {scale, scale};
      pSetDoubleN(H(args), kOfxImageEffectPropRenderScale, 2, scales);
      int window[] = {ox, oy, ox+w, oy+h};
      if (std::filesystem::exists(root+"/partial_window")) ++window[0];
      if (std::filesystem::exists(root + "/inclusive_window")) {
        --window[2];
        --window[3];
      }
      if (packedWindow) {
        window[0] += 3;
        window[1] += 5;
        window[2] -= 7;
        window[3] -= 2;
      }
      pSetIntN(H(args), kOfxImageEffectPropRenderWindow, 4, window);
      pSetString(H(args), kOfxImageEffectPropFieldToRender, 0, std::filesystem::exists(root+"/action_both") ? kOfxImageFieldBoth : field.c_str());
      if (gpu) {
        pSetInt(H(args), kGateLockCudaEnabled, 0, 1);
        pSetPointer(H(args), kGateLockCudaStream, 0, nullptr);
      }
#ifdef __APPLE__
      if(metalGpu) {pSetInt(H(args),"OfxImageEffectPropMetalEnabled",0,1);pSetPointer(H(args),"OfxImageEffectPropMetalCommandQueue",0,(__bridge void*)metalQueue);}
#endif
      renderingTime = std::lround(times[i]);
      cancelled = rep == 0 && std::filesystem::exists(root+"/cancel_once");
      plugin->mainEntry(kOfxImageEffectActionGetFramesNeeded, handle, H(args), H(needed));
      // Simulate Nuke: an undeclared temporal fetch returns the current frame.
      std::map<long, TestImage*> saved;
      if (declared) {
        const auto& ranges = needed.doubles["OfxImageClipPropFrameRange_Source"];
        verify(!ranges.empty() && ranges.size() % 2 == 0, "missing time range pairs");
        for (auto& kv : effect.source.frames) {
          bool available = false;
          for (size_t j = 0; j < ranges.size(); j += 2)
            available |= kv.first >= ranges[j] && kv.first <= ranges[j + 1];
          if (!available) { saved[kv.first] = kv.second; kv.second = effect.source.frames[renderingTime]; }
        }
      }
      auto status = plugin->mainEntry(kOfxImageEffectActionRender, handle, H(args), nullptr);
      for (auto& kv : saved) effect.source.frames[kv.first] = kv.second;
      const int wantStatus = cancelled ? kOfxStatFailed : statusWant;
      verify(status == wantStatus, "render status " + std::to_string(status) + " wanted " + std::to_string(wantStatus) + ": " + persistent);
      static std::mutex resultMutex;
      std::lock_guard<std::mutex> resultGuard(resultMutex);
      warnings += !persistent.empty();
      if (status != kOfxStatOK) return;
      auto* im = effect.output.frames[renderingTime];
      float* data = nullptr;
      if (gpu) { transfer(im, false); data = im->pixels.data()+16+(sign<0 ? (h-1)*pitch : 0); }
#ifdef __APPLE__
      else if(metalGpu) {data=im->pixels.data()+16;std::memcpy(data,metalImages.at(im).contents,size_t(pitch)*h*4);}
#endif
      else pGetPointer(H(im->props), kOfxImagePropData, 0, reinterpret_cast<void**>(&data));
      double frameError = 0, identityError = 0, sumError = 0;
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w*c; ++x) {
          const int index = (h - 1 - y) * sign * pitch + x;
          float got;
          if (dustBuster) {
            const auto* sample = reinterpret_cast<const uint8_t*>(data) + index * sampleBytes;
            uint16_t value = *sample;
            if (sampleBytes == 2) std::memcpy(&value, sample, sizeof(value));
            const int px = ox + x / c, py = oy + h - 1 - y;
            if (packedWindow && (px < window[0] || py < window[1] || px >= window[2] || py >= window[3])) {
              verify(value == (sampleBytes == 1 ? 0xcd : 0xcdcd), "wrote outside the packed output window");
              continue;
            }
            got = float(value / maxSample);
          } else {
            got = data[index];
          }
          const float want = expected[frameSize*i+size_t(y)*w*c+x];
          verify(std::isfinite(got), "nonfinite output");
          frameError = std::max(frameError, double(std::abs(got-want)));
          sumError += std::abs(got-want);
          identityError = std::max(identityError, double(std::abs(got-source[frameSize*i+size_t(y)*w*c+x])));
        }
      // An ambiguous gate is allowed to refuse a correction, but only with an
      // explicit warning and byte-exact unchanged pixels. Report coverage.
      if (liveTolerance >= 0) {
        // Live measurement is subpixel, not exact: judge the mean error inside the picture.
        const double mean = sumError / (double(w) * h * c);
        if (mean > liveTolerance) std::cout << "frame " << i << " mean error " << mean << "\n";
        worst = std::max(worst, mean);
      } else if (warningWant == -2 && !persistent.empty() && identityError == 0) ++bypassed;
      else worst = std::max(worst, frameError);
      for (size_t j = 0; j < im->packed.size(); ++j) {
        const size_t sample = j / sampleBytes;
        const bool active = sample >= 16 && sample < size_t(16 + pitch * h) && (sample - 16) % pitch < size_t(w * c);
        if (!active) verify(im->packed[j] == 0xcd, "packed output padding overwritten");
      }
      for (size_t j = 0; j < im->pixels.size(); ++j) {
        bool active = j >= 16 && j < size_t(16+pitch*h) && (j-16)%pitch < size_t(w*c);
        if (!active) verify(im->pixels[j] == -9876.f, "output padding overwritten");
      }
    };
    if (std::filesystem::exists(root+"/concurrent")) {
      std::vector<std::thread> pool;
      for (int i = 0; i < n; ++i) pool.emplace_back([&, i] { renderOne(i); });
      for (auto& t : pool) t.join();
    } else for (int i = 0; i < n; ++i) renderOne(i);
  }
  if (resolveStatus && argc == 3) {
    auto shows = [&](const char* text) { return effect.params.at("status").text == text; };
    verify(shows("No perforations found (right)"), "Resolve Status reports the missing right perforations");
    effect.params["analysis"].text = root + "/analysis.txt";
    Props changed;
    pSetString(H(changed), kOfxPropType, 0, kOfxTypeParameter);
    pSetString(H(changed), kOfxPropName, 0, "analysis");
    plugin->mainEntry(kOfxActionInstanceChanged, handle, H(changed), nullptr);
    Props args;
    renderingTime = std::lround(times.front());
    pSetDouble(H(args), kOfxPropTime, 0, times.front());
    pSetInt(H(args), kOfxImageEffectPropThumbnailRender, 0, 1);
    verify(plugin->mainEntry(kOfxImageEffectActionRender, handle, H(args), nullptr) == kOfxStatOK, "render valid thumbnail");
    verify(shows("No perforations found (right)"), "a thumbnail leaves the Status line alone");
    pSetInt(H(args), kOfxImageEffectPropThumbnailRender, 0, 0);
    verify(plugin->mainEntry(kOfxImageEffectActionRender, handle, H(args), nullptr) == kOfxStatOK, "render valid viewer frame");
    verify(shows("Using the tracking file"), "a viewer render updates the Status line");
  }
  verify(plugin->mainEntry(kOfxActionDestroyInstance, handle, nullptr, nullptr) == kOfxStatOK, "destroy");
  beforeImage = {};
  if(nested) verify(plugin->mainEntry(kOfxActionDestroyInstance,innerHandle,nullptr,nullptr)==kOfxStatOK,"inner destroy");
  verify(fetched == released, "image release imbalance");
  for (auto& kv : deviceImages) gatelock::cuda::check(gatelock::cuda::driver().MemFree(kv.second), "test free");
  for (auto& kv : inner.output.frames) delete kv.second;
  for (auto& kv : effect.source.frames) delete kv.second;
  for (auto& kv : effect.output.frames) delete kv.second;
  std::cout << (liveTolerance >= 0 ? "max_frame_mean_error=" : "max_error=") << worst << " warnings=" << warnings << " bypassed=" << bypassed << " total=" << n*repeats << " fetched=" << fetched << " released=" << released << "\n";
  verify(liveTolerance >= 0 ? worst <= liveTolerance : worst < (dustBuster ? 1.01 / maxSample : 3e-5),
         "output differs from independent Python reference");
  if (warningWant >= 0) verify((warningWant == 0 && warnings == 0) || (warningWant == 1 && warnings == n*repeats), "unexpected warning count");
  return 0;
}
