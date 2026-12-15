// DPX and OpenEXR frame files for the headless command line (fgs_cli) and its parity host.
// No dependency beyond zlib. Pixels are decoded to interleaved float, top-down rows, as an OFX
// host hands them to the plugin (code value / maximum code for DPX, the stored value for EXR).
//
// DPX: one image element, RGB (descriptor 50) or RGBA (51); 8, 10 (packing 1 or 2), 12
// (packing 1 or 2) and 16 bit; either byte order; no RLE. A DPX is written back with the
// input's own header, so its layout, timecode and film information are kept.
// EXR: single-part scanline files with R, G, B and optional A channels, HALF or FLOAT, and
// NONE, RLE, ZIPS or ZIP compression. Other attributes are copied to the output unchanged.
#pragma once
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace fgsio {

struct IoError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

inline std::vector<uint8_t> readAll(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) throw IoError("cannot open " + path);
  std::vector<uint8_t> bytes;
  uint8_t buffer[1 << 16];
  for (size_t got; (got = std::fread(buffer, 1, sizeof buffer, f)) > 0;) bytes.insert(bytes.end(), buffer, buffer + got);
  const bool bad = std::ferror(f);
  std::fclose(f);
  if (bad) throw IoError("cannot read " + path);
  return bytes;
}

// Writes through a temporary name in the same folder, then renames: a failed or interrupted
// write never leaves a partial frame under the final name.
inline void writeAll(const std::string& path, const std::vector<uint8_t>& bytes, bool replace) {
  const std::string temp = path + ".fgs-partial";
  // A stale partial file may belong to a different job. Never truncate it or follow a link.
  FILE* f = std::fopen(temp.c_str(), "wbx");
  if (!f) throw IoError("cannot create " + temp);
  const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  const bool closed = std::fclose(f) == 0;
  if (!ok || !closed) { std::remove(temp.c_str()); throw IoError("cannot write " + temp); }
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!replace && fs::symlink_status(path, ec).type() != fs::file_type::not_found) {
    std::remove(temp.c_str());
    throw IoError("refusing to overwrite " + path);
  }
  // The same-directory rename also replaces an old file on Windows. Do not remove
  // a previous render before we know that the replacement succeeded.
  fs::rename(temp, path, ec);
  if (ec) {
    std::remove(temp.c_str());
    throw IoError("cannot rename " + temp + " to " + path + ": " + ec.message());
  }
}

// ------------------------------------------------------------------ half floats
inline float halfToFloat(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000) << 16;
  uint32_t exp = (h >> 10) & 0x1f, mant = h & 0x3ff, bits;
  if (exp == 0) {
    if (mant == 0) bits = sign;
    else {  // subnormal half: normalise
      exp = 127 - 15 + 1;
      while (!(mant & 0x400)) { mant <<= 1; --exp; }
      mant &= 0x3ff;
      bits = sign | (exp << 23) | (mant << 13);
    }
  } else if (exp == 31) bits = sign | 0x7f800000 | (mant << 13);
  else bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
// Round to nearest, ties to even (as OpenEXR's half).
inline uint16_t floatToHalf(float value) {
  uint32_t x;
  std::memcpy(&x, &value, 4);
  const uint16_t sign = uint16_t((x >> 16) & 0x8000);
  const uint32_t abs = x & 0x7fffffff;
  if (abs >= 0x7f800000) return uint16_t(sign | 0x7c00 | (abs > 0x7f800000 ? 0x200 | ((abs >> 13) & 0x3ff) : 0));
  if (abs >= 0x477ff000) return uint16_t(sign | 0x7c00);  // rounds to infinity
  if (abs < 0x33000001) return sign;                       // below half the smallest subnormal
  int e = int(abs >> 23);
  if (e < 113) {  // subnormal half
    uint32_t m = (abs & 0x7fffff) | 0x800000;
    const int shift = 126 - e;
    uint32_t h = m >> shift;
    const uint32_t rest = m & ((1u << shift) - 1), half = 1u << (shift - 1);
    if (rest > half || (rest == half && (h & 1))) ++h;
    return uint16_t(sign | h);
  }
  uint32_t h = ((abs - (112u << 23)) >> 13);
  const uint32_t rest = abs & 0x1fff;
  if (rest > 0x1000 || (rest == 0x1000 && (h & 1))) ++h;
  return uint16_t(sign | h);
}

// ------------------------------------------------------------------ frames
enum class Format { Dpx, Exr };
inline const char* formatName(Format f) { return f == Format::Dpx ? "dpx" : "exr"; }

struct ExrAttribute {
  std::string name, type;
  std::vector<uint8_t> value;
};

// A decoded frame and what is needed to write it back in the same layout.
struct FrameImage {
  Format format = Format::Dpx;
  int width = 0, height = 0, channels = 3;  // channels: 3 (RGB) or 4 (RGBA)
  std::vector<float> pixels;                // interleaved, top-down
  // DPX
  std::vector<uint8_t> dpxHeader;           // everything before the image data
  bool dpxBigEndian = true;
  int dpxBits = 10, dpxPacking = 1, dpxDescriptor = 50;
  uint32_t dpxEolPadding = 0;
  uint32_t dpxDataOffset = 0;
  size_t dpxTrailingSize = 0;               // bytes after the image data (kept)
  std::vector<uint8_t> dpxTrailing;
  // EXR
  int exrPixelType = 1;  // 1 half, 2 float (per frame: the colour channels' type)
  int exrCompression = 0;
  int exrDataWindow[4] = {0, 0, 0, 0};  // xMin yMin xMax yMax
  std::vector<ExrAttribute> exrAttributes;  // in file order
  // Description for the summary
  std::string describe() const;
};

inline std::string bitDepthName(const FrameImage& f) {
  if (f.format == Format::Dpx) return std::to_string(f.dpxBits) + "-bit";
  return f.exrPixelType == 1 ? "half" : f.exrPixelType == 2 ? "float" : "uint";
}
inline const char* exrCompressionName(int c) {
  static const char* names[] = {"none", "rle", "zips", "zip", "piz", "pxr24", "b44", "b44a", "dwaa", "dwab"};
  return c >= 0 && c < 10 ? names[c] : "unknown";
}
inline std::string FrameImage::describe() const {
  return std::string(formatName(format)) + " " + std::to_string(width) + "x" + std::to_string(height) + " " +
         (channels == 4 ? "RGBA" : "RGB") + " " + bitDepthName(*this) +
         (format == Format::Exr ? std::string(" ") + exrCompressionName(exrCompression) : std::string());
}

// ------------------------------------------------------------------ DPX
inline uint32_t rd32(const uint8_t* p, bool be) {
  return be ? uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]
            : uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
}
inline uint16_t rd16(const uint8_t* p, bool be) { return be ? uint16_t(p[0] << 8 | p[1]) : uint16_t(p[1] << 8 | p[0]); }
inline void wr32(uint8_t* p, uint32_t v, bool be) {
  if (be) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
  else { p[3] = uint8_t(v >> 24); p[2] = uint8_t(v >> 16); p[1] = uint8_t(v >> 8); p[0] = uint8_t(v); }
}
inline void wr16(uint8_t* p, uint16_t v, bool be) {
  if (be) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); } else { p[1] = uint8_t(v >> 8); p[0] = uint8_t(v); }
}

// Bytes of one stored line of `samples` samples.
inline size_t dpxLineBytes(int bits, int packing, size_t samples) {
  switch (bits) {
    case 8: return packing == 0 ? samples : (samples + 3) / 4 * 4;
    case 10: return (samples + 2) / 3 * 4;
    case 12: return packing == 0 ? (samples * 12 + 31) / 32 * 4 : (samples * 2 + 3) / 4 * 4;
    case 16: return packing == 0 ? samples * 2 : (samples * 2 + 3) / 4 * 4;
  }
  return 0;
}

inline FrameImage decodeDpx(const std::vector<uint8_t>& b, const std::string& path, bool decode = true) {
  if (b.size() < 2048) throw IoError(path + ": too short for a DPX file");
  FrameImage f;
  f.format = Format::Dpx;
  if (!std::memcmp(b.data(), "SDPX", 4)) f.dpxBigEndian = true;
  else if (!std::memcmp(b.data(), "XPDS", 4)) f.dpxBigEndian = false;
  else throw IoError(path + ": not a DPX file");
  const bool be = f.dpxBigEndian;
  f.dpxDataOffset = rd32(&b[4], be);
  const int elements = rd16(&b[770], be);
  f.width = int(rd32(&b[772], be));
  f.height = int(rd32(&b[776], be));
  if (elements != 1) throw IoError(path + ": DPX with " + std::to_string(elements) + " image elements; one is supported");
  const uint8_t* e = &b[780];
  f.dpxDescriptor = e[20];
  f.dpxBits = e[23];
  f.dpxPacking = rd16(e + 24, be);
  const int encoding = rd16(e + 26, be);
  const uint32_t offset = rd32(e + 28, be);
  f.dpxEolPadding = rd32(e + 32, be);
  if (f.dpxEolPadding == 0xffffffffu) f.dpxEolPadding = 0;
  if (offset != 0 && offset != 0xffffffffu) f.dpxDataOffset = offset;
  if (encoding != 0) throw IoError(path + ": run-length encoded DPX is not supported");
  if (f.dpxDescriptor == 50) f.channels = 3;
  else if (f.dpxDescriptor == 51) f.channels = 4;
  else throw IoError(path + ": DPX descriptor " + std::to_string(f.dpxDescriptor) + " is not supported (RGB 50 or RGBA 51 only)");
  if (f.dpxBits != 8 && f.dpxBits != 10 && f.dpxBits != 12 && f.dpxBits != 16)
    throw IoError(path + ": " + std::to_string(f.dpxBits) + "-bit DPX is not supported");
  if (f.dpxPacking > 2 || (f.dpxBits == 10 && f.dpxPacking == 0))
    throw IoError(path + ": DPX packing " + std::to_string(f.dpxPacking) + " at " + std::to_string(f.dpxBits) + " bit is not supported");
  if (f.dpxBits == 12 && f.dpxPacking == 0) throw IoError(path + ": packed 12-bit DPX is not supported");
  if (f.width <= 0 || f.height <= 0 || f.width > 65536 || f.height > 65536) throw IoError(path + ": bad DPX dimensions");
  const size_t samples = size_t(f.width) * f.channels;
  const size_t line = dpxLineBytes(f.dpxBits, f.dpxPacking, samples) + f.dpxEolPadding;
  const size_t need = size_t(f.dpxDataOffset) + line * size_t(f.height);
  if (f.dpxDataOffset < 768 + 640 || need > b.size()) throw IoError(path + ": DPX image data is truncated");
  f.dpxHeader.assign(b.begin(), b.begin() + f.dpxDataOffset);
  f.dpxTrailing.assign(b.begin() + long(need), b.end());
  if (!decode) return f;
  f.pixels.resize(samples * size_t(f.height));
  const double maxCode = double((1u << f.dpxBits) - 1);
  for (int y = 0; y < f.height; ++y) {
    const uint8_t* p = &b[f.dpxDataOffset + size_t(y) * line];
    float* out = f.pixels.data() + size_t(y) * samples;
    switch (f.dpxBits) {
      case 8:
        for (size_t i = 0; i < samples; ++i) out[i] = float(p[i] / maxCode);
        break;
      case 10:
        for (size_t i = 0; i < samples; ++i) {
          const uint32_t w = rd32(p + (i / 3) * 4, be);
          const int k = int(i % 3);
          const uint32_t v = f.dpxPacking == 1 ? (w >> (22 - 10 * k)) & 0x3ff : (w >> (20 - 10 * k)) & 0x3ff;
          out[i] = float(v / maxCode);
        }
        break;
      case 12:
        for (size_t i = 0; i < samples; ++i) {
          const uint16_t w = rd16(p + i * 2, be);
          out[i] = float((f.dpxPacking == 1 ? w >> 4 : w & 0xfff) / maxCode);
        }
        break;
      case 16:
        for (size_t i = 0; i < samples; ++i) out[i] = float(rd16(p + i * 2, be) / maxCode);
        break;
    }
  }
  return f;
}

// Encoding as the plugin's packRow: clamp to [0, 1], round to nearest; not finite gives 0.
inline uint32_t toCode(float v, double maxCode) {
  const double value = std::isfinite(v) ? std::clamp(double(v), 0.0, 1.0) : 0.0;
  return uint32_t(std::lround(value * maxCode));
}

inline std::vector<uint8_t> encodeDpx(const FrameImage& f) {
  const bool be = f.dpxBigEndian;
  const size_t samples = size_t(f.width) * f.channels;
  const size_t lineData = dpxLineBytes(f.dpxBits, f.dpxPacking, samples), line = lineData + f.dpxEolPadding;
  std::vector<uint8_t> out(f.dpxHeader);
  const size_t start = out.size();
  out.resize(start + line * size_t(f.height), 0);
  const double maxCode = double((1u << f.dpxBits) - 1);
  for (int y = 0; y < f.height; ++y) {
    uint8_t* p = &out[start + size_t(y) * line];
    const float* in = f.pixels.data() + size_t(y) * samples;
    switch (f.dpxBits) {
      case 8:
        for (size_t i = 0; i < samples; ++i) p[i] = uint8_t(toCode(in[i], maxCode));
        break;
      case 10:
        for (size_t w = 0; w < (samples + 2) / 3; ++w) {
          uint32_t word = 0;
          for (int k = 0; k < 3; ++k) {
            const size_t i = w * 3 + size_t(k);
            if (i >= samples) break;
            word |= toCode(in[i], maxCode) << (f.dpxPacking == 1 ? 22 - 10 * k : 20 - 10 * k);
          }
          wr32(p + w * 4, word, be);
        }
        break;
      case 12:
        for (size_t i = 0; i < samples; ++i) {
          const uint32_t c = toCode(in[i], maxCode);
          wr16(p + i * 2, uint16_t(f.dpxPacking == 1 ? c << 4 : c), be);
        }
        break;
      case 16:
        for (size_t i = 0; i < samples; ++i) wr16(p + i * 2, uint16_t(toCode(in[i], maxCode)), be);
        break;
    }
  }
  out.insert(out.end(), f.dpxTrailing.begin(), f.dpxTrailing.end());
  wr32(&out[16], uint32_t(out.size()), be);  // total file size
  return out;
}

// A new 10-bit RGB(A) DPX header, big-endian, packing 1, for frames that come from an EXR.
inline void makeDpxHeader(FrameImage& f, int bits = 10) {
  f.format = Format::Dpx;
  f.dpxBigEndian = true;
  f.dpxBits = bits;
  f.dpxPacking = 1;
  f.dpxDescriptor = f.channels == 4 ? 51 : 50;
  f.dpxEolPadding = 0;
  f.dpxDataOffset = 2048;
  f.dpxTrailing.clear();
  std::vector<uint8_t> h(2048, 0);
  std::memcpy(&h[0], "SDPX", 4);
  wr32(&h[4], 2048, true);
  std::memcpy(&h[8], "V2.0", 4);
  wr32(&h[24], 1664, true);  // generic header size
  wr32(&h[28], 384, true);   // industry header size
  wr32(&h[32], 0, true);     // user data size
  std::snprintf(reinterpret_cast<char*>(&h[160]), 100, "FilmGate Stabilizer fgs_cli");
  wr32(&h[660], 0xffffffffu, true);  // not encrypted
  wr16(&h[768], 0, true);    // orientation: left to right, top to bottom
  wr16(&h[770], 1, true);
  wr32(&h[772], uint32_t(f.width), true);
  wr32(&h[776], uint32_t(f.height), true);
  uint8_t* e = &h[780];
  wr32(e + 0, 0, true);                                // unsigned
  wr32(e + 4, 0, true);                                // reference low data
  wr32(e + 12, (1u << bits) - 1, true);                // reference high data
  e[20] = uint8_t(f.dpxDescriptor);
  e[21] = 2;  // transfer: linear (values are written as they are)
  e[22] = 2;
  e[23] = uint8_t(bits);
  wr16(e + 24, 1, true);
  wr16(e + 26, 0, true);
  wr32(e + 28, 2048, true);
  wr32(e + 32, 0, true);
  wr32(e + 36, 0, true);
  for (int k = 1; k < 8; ++k) std::memset(&h[780 + 72 * k], 0xff, 72);  // unused elements
  f.dpxHeader = h;
}

// ------------------------------------------------------------------ EXR
struct ExrChannel {
  std::string name;
  int type = 1;  // 0 uint, 1 half, 2 float
  int xs = 1, ys = 1;
  int bytes() const { return type == 1 ? 2 : 4; }
};

inline int exrLinesPerChunk(int compression) {
  switch (compression) {
    case 0: case 1: case 2: return 1;
    case 3: case 5: return 16;
    case 4: case 6: case 7: case 8: return 32;
    case 9: return 256;
  }
  return 1;
}

inline void exrUnpredict(std::vector<uint8_t>& raw) {
  // Undo the predictor and the two-half interleave of ZIP and RLE.
  for (size_t i = 1; i < raw.size(); ++i) raw[i] = uint8_t(raw[i - 1] + raw[i] - 128);
  std::vector<uint8_t> out(raw.size());
  const size_t half = (raw.size() + 1) / 2;
  for (size_t i = 0, a = 0, b = half; i < raw.size(); ++i) out[i] = (i & 1) ? raw[b++] : raw[a++];
  raw.swap(out);
}
inline void exrPredict(std::vector<uint8_t>& raw) {
  std::vector<uint8_t> t(raw.size());
  const size_t half = (raw.size() + 1) / 2;
  for (size_t i = 0, a = 0, b = half; i < raw.size(); ++i) { if (i & 1) t[b++] = raw[i]; else t[a++] = raw[i]; }
  for (size_t i = t.size(); i-- > 1;) t[i] = uint8_t(int(t[i]) - int(t[i - 1]) + 128);
  raw.swap(t);
}

inline std::vector<uint8_t> exrDecompress(int compression, const uint8_t* data, size_t size, size_t rawSize, const std::string& path) {
  std::vector<uint8_t> raw;
  if (compression == 0 || size == rawSize) return std::vector<uint8_t>(data, data + size);
  if (compression == 2 || compression == 3) {
    raw.resize(rawSize);
    uLongf got = uLongf(rawSize);
    if (uncompress(raw.data(), &got, data, uLong(size)) != Z_OK || got != rawSize) throw IoError(path + ": damaged ZIP data");
  } else if (compression == 1) {
    raw.reserve(rawSize);
    size_t i = 0;
    while (i < size) {
      const int count = int(int8_t(data[i++]));
      if (count < 0) {
        if (i + size_t(-count) > size) throw IoError(path + ": damaged RLE data");
        raw.insert(raw.end(), data + i, data + i - count);
        i += size_t(-count);
      } else {
        if (i >= size) throw IoError(path + ": damaged RLE data");
        raw.insert(raw.end(), size_t(count) + 1, data[i++]);
      }
    }
    if (raw.size() != rawSize) throw IoError(path + ": damaged RLE data");
  } else {
    throw IoError(path + ": EXR compression " + exrCompressionName(compression) +
                  " is not supported; convert to none, rle, zips or zip (e.g. oiiotool --compression zip)");
  }
  exrUnpredict(raw);
  return raw;
}

inline FrameImage decodeExr(const std::vector<uint8_t>& b, const std::string& path, bool decode = true) {
  FrameImage f;
  f.format = Format::Exr;
  if (b.size() < 8 || b[0] != 0x76 || b[1] != 0x2f || b[2] != 0x31 || b[3] != 0x01) throw IoError(path + ": not an OpenEXR file");
  const uint32_t version = rd32(&b[4], false);
  if (version & 0x200) throw IoError(path + ": tiled EXR is not supported (scanline only)");
  if (version & 0x1800) throw IoError(path + ": multi-part or deep EXR is not supported");
  size_t p = 8;
  auto cstr = [&](std::string& s) {
    const size_t start = p;
    while (p < b.size() && b[p]) ++p;
    if (p >= b.size()) throw IoError(path + ": damaged EXR header");
    s.assign(reinterpret_cast<const char*>(&b[start]), p - start);
    ++p;
  };
  std::vector<ExrChannel> channels;
  bool haveChannels = false, haveCompression = false, haveWindow = false;
  int lineOrder = 0;
  for (;;) {
    if (p >= b.size()) throw IoError(path + ": damaged EXR header");
    if (b[p] == 0) { ++p; break; }
    ExrAttribute a;
    cstr(a.name);
    cstr(a.type);
    if (p + 4 > b.size()) throw IoError(path + ": damaged EXR header");
    const uint32_t size = rd32(&b[p], false);
    p += 4;
    if (p + size > b.size()) throw IoError(path + ": damaged EXR header");
    a.value.assign(b.begin() + long(p), b.begin() + long(p + size));
    if (a.name == "channels" && a.type == "chlist") {
      size_t q = 0;
      while (q < a.value.size() && a.value[q]) {
        ExrChannel c;
        const size_t start = q;
        while (q < a.value.size() && a.value[q]) ++q;
        c.name.assign(reinterpret_cast<const char*>(&a.value[start]), q - start);
        ++q;
        if (q + 16 > a.value.size()) throw IoError(path + ": damaged EXR channel list");
        c.type = int(rd32(&a.value[q], false));
        c.xs = int(rd32(&a.value[q + 8], false));
        c.ys = int(rd32(&a.value[q + 12], false));
        q += 16;
        channels.push_back(c);
      }
      haveChannels = true;
    } else if (a.name == "compression") {
      f.exrCompression = a.value.empty() ? 0 : a.value[0];
      haveCompression = true;
    } else if (a.name == "dataWindow" && a.value.size() == 16) {
      for (int k = 0; k < 4; ++k) f.exrDataWindow[k] = int32_t(rd32(&a.value[size_t(k) * 4], false));
      haveWindow = true;
    } else if (a.name == "lineOrder" && !a.value.empty()) {
      lineOrder = a.value[0];
    }
    f.exrAttributes.push_back(std::move(a));
    p += size;
  }
  if (!haveChannels || !haveCompression || !haveWindow) throw IoError(path + ": EXR header lacks channels, compression or dataWindow");
  if (lineOrder == 2) throw IoError(path + ": EXR random line order is not supported");
  f.width = f.exrDataWindow[2] - f.exrDataWindow[0] + 1;
  f.height = f.exrDataWindow[3] - f.exrDataWindow[1] + 1;
  if (f.width <= 0 || f.height <= 0 || f.width > 65536 || f.height > 65536) throw IoError(path + ": bad EXR data window");
  int index[4] = {-1, -1, -1, -1};
  for (size_t k = 0; k < channels.size(); ++k) {
    const auto& c = channels[k];
    if (c.xs != 1 || c.ys != 1) throw IoError(path + ": subsampled EXR channel " + c.name + " is not supported");
    const int slot = c.name == "R" ? 0 : c.name == "G" ? 1 : c.name == "B" ? 2 : c.name == "A" ? 3 : -1;
    if (slot < 0) throw IoError(path + ": EXR channel '" + c.name + "' is not supported (R, G, B and A only)");
    if (c.type != 1 && c.type != 2) throw IoError(path + ": EXR channel " + c.name + " is UINT; HALF or FLOAT required");
    index[slot] = int(k);
  }
  if (index[0] < 0 || index[1] < 0 || index[2] < 0) throw IoError(path + ": EXR needs R, G and B channels");
  f.channels = index[3] >= 0 ? 4 : 3;
  f.exrPixelType = channels[size_t(index[0])].type;
  for (int k = 0; k < f.channels; ++k)
    if (channels[size_t(index[k])].type != f.exrPixelType) throw IoError(path + ": EXR channels mix HALF and FLOAT");
  if (!decode) return f;
  const int per = exrLinesPerChunk(f.exrCompression);
  const size_t chunks = size_t((f.height + per - 1) / per);
  if (p + chunks * 8 > b.size()) throw IoError(path + ": damaged EXR offset table");
  size_t lineBytes = 0;
  for (const auto& c : channels) lineBytes += size_t(c.bytes()) * size_t(f.width);
  f.pixels.assign(size_t(f.width) * f.height * f.channels, 0.f);
  std::vector<char> done(size_t(f.height), 0);
  for (size_t k = 0; k < chunks; ++k) {
    const uint64_t at = uint64_t(rd32(&b[p + k * 8], false)) | uint64_t(rd32(&b[p + k * 8 + 4], false)) << 32;
    if (at + 8 > b.size()) throw IoError(path + ": damaged EXR chunk table");
    const int y0 = int32_t(rd32(&b[size_t(at)], false));
    const uint32_t size = rd32(&b[size_t(at) + 4], false);
    if (at + 8 + size > b.size()) throw IoError(path + ": truncated EXR chunk");
    const int row0 = y0 - f.exrDataWindow[1];
    if (row0 < 0 || row0 >= f.height || (row0 % per) != 0) throw IoError(path + ": damaged EXR chunk position");
    const int lines = std::min(per, f.height - row0);
    const auto raw = exrDecompress(f.exrCompression, &b[size_t(at) + 8], size, lineBytes * size_t(lines), path);
    if (raw.size() != lineBytes * size_t(lines)) throw IoError(path + ": damaged EXR chunk size");
    size_t q = 0;
    for (int l = 0; l < lines; ++l) {
      float* row = f.pixels.data() + size_t(row0 + l) * size_t(f.width) * f.channels;
      for (size_t c = 0; c < channels.size(); ++c) {
        int slot = -1;
        for (int s = 0; s < 4; ++s) if (index[s] == int(c)) slot = s;
        for (int x = 0; x < f.width; ++x) {
          float v;
          if (channels[c].type == 1) { v = halfToFloat(rd16(&raw[q], false)); q += 2; }
          else { uint32_t bits = rd32(&raw[q], false); std::memcpy(&v, &bits, 4); q += 4; }
          if (slot >= 0) row[size_t(x) * f.channels + size_t(slot)] = v;
        }
      }
      done[size_t(row0 + l)] = 1;
    }
  }
  if (std::find(done.begin(), done.end(), 0) != done.end()) throw IoError(path + ": EXR is missing scanlines");
  return f;
}

// Writes R, G, B (and A) as `pixelType` (1 half, 2 float) with NONE, ZIPS or ZIP compression.
// Every other attribute of the frame's header is kept.
inline std::vector<uint8_t> encodeExr(const FrameImage& f, int pixelType, int compression) {
  if (compression != 0 && compression != 2 && compression != 3) compression = 3;
  std::vector<uint8_t> out{0x76, 0x2f, 0x31, 0x01, 2, 0, 0, 0};
  auto put = [&](const std::string& name, const std::string& type, const std::vector<uint8_t>& value) {
    out.insert(out.end(), name.begin(), name.end()); out.push_back(0);
    out.insert(out.end(), type.begin(), type.end()); out.push_back(0);
    uint8_t n[4]; wr32(n, uint32_t(value.size()), false); out.insert(out.end(), n, n + 4);
    out.insert(out.end(), value.begin(), value.end());
  };
  const char* order = f.channels == 4 ? "ABGR" : "BGR";  // channels are stored by name
  std::vector<uint8_t> chlist;
  for (const char* c = order; *c; ++c) {
    chlist.push_back(uint8_t(*c)); chlist.push_back(0);
    uint8_t v[16] = {};
    wr32(v, uint32_t(pixelType), false); wr32(v + 8, 1, false); wr32(v + 12, 1, false);
    chlist.insert(chlist.end(), v, v + 16);
  }
  chlist.push_back(0);
  std::vector<uint8_t> window(16);
  int dw[4] = {f.exrDataWindow[0], f.exrDataWindow[1], f.exrDataWindow[2], f.exrDataWindow[3]};
  if (f.format != Format::Exr) { dw[0] = 0; dw[1] = 0; dw[2] = f.width - 1; dw[3] = f.height - 1; }
  for (int k = 0; k < 4; ++k) wr32(&window[size_t(k) * 4], uint32_t(dw[k]), false);
  bool haveDisplay = false, havePar = false, haveCentre = false, haveWidth = false;
  put("channels", "chlist", chlist);
  put("compression", "compression", {uint8_t(compression)});
  put("dataWindow", "box2i", window);
  put("lineOrder", "lineOrder", {0});
  for (const auto& a : f.exrAttributes) {
    if (a.name == "channels" || a.name == "compression" || a.name == "dataWindow" || a.name == "lineOrder" ||
        a.name == "chunkCount" || a.name == "tiles" || a.name == "type")
      continue;
    haveDisplay |= a.name == "displayWindow";
    havePar |= a.name == "pixelAspectRatio";
    haveCentre |= a.name == "screenWindowCenter";
    haveWidth |= a.name == "screenWindowWidth";
    put(a.name, a.type, a.value);
  }
  auto floatBytes = [](float v) { std::vector<uint8_t> r(4); uint32_t bits; std::memcpy(&bits, &v, 4); wr32(r.data(), bits, false); return r; };
  if (!haveDisplay) put("displayWindow", "box2i", window);
  if (!havePar) put("pixelAspectRatio", "float", floatBytes(1.f));
  if (!haveCentre) put("screenWindowCenter", "v2f", std::vector<uint8_t>(8, 0));
  if (!haveWidth) put("screenWindowWidth", "float", floatBytes(1.f));
  out.push_back(0);
  const int per = exrLinesPerChunk(compression);
  const size_t chunks = size_t((f.height + per - 1) / per);
  const size_t table = out.size();
  out.resize(table + chunks * 8);
  const int bytes = pixelType == 1 ? 2 : 4;
  const int slots[4] = {3, 2, 1, 0};  // A B G R
  for (size_t k = 0; k < chunks; ++k) {
    const int row0 = int(k) * per, lines = std::min(per, f.height - row0);
    std::vector<uint8_t> raw(size_t(lines) * f.width * f.channels * bytes);
    size_t q = 0;
    for (int l = 0; l < lines; ++l) {
      const float* row = f.pixels.data() + size_t(row0 + l) * size_t(f.width) * f.channels;
      for (int s = f.channels == 4 ? 0 : 1; s < 4; ++s)
        for (int x = 0; x < f.width; ++x) {
          const float v = row[size_t(x) * f.channels + size_t(slots[s])];
          if (bytes == 2) { wr16(&raw[q], floatToHalf(v), false); q += 2; }
          else { uint32_t bits; std::memcpy(&bits, &v, 4); wr32(&raw[q], bits, false); q += 4; }
        }
    }
    std::vector<uint8_t> data;
    if (compression == 0) data = raw;
    else {
      std::vector<uint8_t> predicted = raw;
      exrPredict(predicted);
      uLongf size = compressBound(uLong(predicted.size()));
      data.resize(size);
      if (compress2(data.data(), &size, predicted.data(), uLong(predicted.size()), 4) != Z_OK) throw IoError("zlib compression failed");
      data.resize(size);
      if (data.size() >= raw.size()) data = raw;  // stored raw when compression does not help
    }
    const uint64_t at = out.size();
    wr32(&out[table + k * 8], uint32_t(at), false);
    wr32(&out[table + k * 8 + 4], uint32_t(at >> 32), false);
    uint8_t head[8];
    wr32(head, uint32_t(dw[1] + row0), false);
    wr32(head + 4, uint32_t(data.size()), false);
    out.insert(out.end(), head, head + 8);
    out.insert(out.end(), data.begin(), data.end());
  }
  return out;
}

// ------------------------------------------------------------------ dispatch
inline bool hasExtension(const std::string& path, const char* ext) {
  const size_t n = std::strlen(ext);
  if (path.size() < n) return false;
  for (size_t i = 0; i < n; ++i)
    if (std::tolower(static_cast<unsigned char>(path[path.size() - n + i])) != ext[i]) return false;
  return true;
}
inline bool formatOf(const std::string& path, Format& f) {
  if (hasExtension(path, ".dpx")) { f = Format::Dpx; return true; }
  if (hasExtension(path, ".exr")) { f = Format::Exr; return true; }
  return false;
}
inline FrameImage readFrame(const std::string& path, bool decode = true) {
  const auto bytes = readAll(path);
  if (bytes.size() >= 4 && (!std::memcmp(bytes.data(), "SDPX", 4) || !std::memcmp(bytes.data(), "XPDS", 4))) return decodeDpx(bytes, path, decode);
  if (bytes.size() >= 4 && bytes[0] == 0x76 && bytes[1] == 0x2f && bytes[2] == 0x31 && bytes[3] == 0x01) return decodeExr(bytes, path, decode);
  throw IoError(path + ": neither DPX nor OpenEXR");
}

}  // namespace fgsio
