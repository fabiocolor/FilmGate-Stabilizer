// fgs_cli: FilmGate Stabilizer without an OFX host. Reads DPX or OpenEXR frames, runs the
// plugin's own live tracking and windowed-sinc shift (fgs_headless.h), writes the corrected
// target frames to a new folder and prints a JSON summary. See docs/CLI.md.
#include "../src/fgs_headless.h"
#include "../src/fgs_image_io.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

#ifndef FGS_VERSION
#define FGS_VERSION "dev"
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kExitOk = 0, kExitFailed = 1, kExitUsage = 2, kExitStrict = 3;

struct UsageError : std::runtime_error { using std::runtime_error::runtime_error; };

double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// ------------------------------------------------------------------ JSON
std::string jstr(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
  }
  return o + "\"";
}
std::string jnum(double v, int digits = 6) {
  if (!std::isfinite(v)) return "null";
  char b[64];
  std::snprintf(b, sizeof b, "%.*f", digits, v);
  std::string s = b;
  if (s.find('.') != std::string::npos) {
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
  }
  if (s == "-0") s = "0";
  return s;
}
std::string jbool(bool b) { return b ? "true" : "false"; }

// Minimal ordered JSON object builder.
struct J {
  std::vector<std::pair<std::string, std::string>> items;
  J& raw(const std::string& k, const std::string& v) { items.emplace_back(k, v); return *this; }
  J& s(const std::string& k, const std::string& v) { return raw(k, jstr(v)); }
  J& n(const std::string& k, double v, int d = 6) { return raw(k, jnum(v, d)); }
  J& i(const std::string& k, long long v) { return raw(k, std::to_string(v)); }
  J& b(const std::string& k, bool v) { return raw(k, jbool(v)); }
  std::string str(int indent = -1, int depth = 0) const {
    if (items.empty()) return "{}";
    std::string pad = indent < 0 ? "" : "\n" + std::string(size_t((depth + 1) * indent), ' ');
    std::string end = indent < 0 ? "" : "\n" + std::string(size_t(depth * indent), ' ');
    std::string o = "{";
    for (size_t k = 0; k < items.size(); ++k) {
      o += (k ? "," : "") + pad + jstr(items[k].first) + (indent < 0 ? ":" : ": ") + items[k].second;
    }
    return o + end + "}";
  }
};
std::string jarr(const std::vector<std::string>& v) {
  std::string o = "[";
  for (size_t k = 0; k < v.size(); ++k) o += (k ? "," : "") + v[k];
  return o + "]";
}

// ------------------------------------------------------------------ parameters
// The plugin's controls: name, label, type, default, range, options (defineParams).
struct ParamInfo {
  const char* name;
  const char* label;
  const char* type;  // choice, boolean, double, integer, string
  const char* def;
  double min, max;
  std::vector<std::string> options;   // plugin option labels
  std::vector<std::string> keywords;  // command-line spellings, by option index
  const char* hint;
};
const std::vector<ParamInfo>& paramTable() {
  static const std::vector<ParamInfo> t = {
      {"track", "Track", "choice", "automatic", 0, 3,
       {"Frame Edges", "Perforations", "Automatic", "Custom Region"}, {"frame_edges", "perforations", "automatic", "custom_region"},
       "Automatic looks for consistent perforations and frame edges. Custom Region follows one or two user-placed features."},
      {"perf_side", "Perforation Side", "choice", "automatic", 0, 2, {"Left", "Right", "Automatic"}, {"left", "right", "automatic"},
       "Use the left row, the right row, or let the tracker select the most reliable rows."},
      {"correct_rotation", "Correct Rotation", "choice", "off", 0, 1, {"Off", "On"}, {"off", "on"},
       "Remove tilt using matching rows, frame edges or two custom regions."},
      {"frame_size", "Correct Frame Size", "choice", "off", 0, 1, {"Off", "On"}, {"off", "on"},
       "Also scale each frame vertically so both frame lines hold when the frame height varies (shrinkage, warp)."},
      {"frame_line", "Frame Line", "choice", "automatic", 0, 2, {"Automatic (Both)", "Upper Only", "Lower Only"}, {"automatic", "upper", "lower"},
       "Select a single divider if damage makes the other one unreliable."},
      {"reference_mode", "Reference", "choice", "automatic", 0, 1, {"Automatic", "Choose Frame"}, {"automatic", "choose_frame"},
       "Start near the middle of the clip, or keep the framing of a specified frame."},
      {"region1_mode", "Region 1 Type", "choice", "automatic", 0, 3,
       {"Automatic", "2D Feature (X & Y)", "Horizontal Edge (Y)", "Vertical Edge (X)"}, {"automatic", "feature", "horizontal", "vertical"},
       "Follow a feature in two directions, or follow an edge perpendicular to its length."},
      {"region1_x", "Region 1 X (%)", "double", "50", 0, 100, {}, {}, "Centre from the left."},
      {"region1_y", "Region 1 Y (%)", "double", "92", 0, 100, {}, {}, "Centre from the top."},
      {"region1_size", "Region 1 Size (%)", "double", "6", 1, 25, {}, {}, "Percentage of image width."},
      {"region2_mode", "Region 2", "choice", "off", 0, 4,
       {"Off", "Automatic", "2D Feature (X & Y)", "Horizontal Edge (Y)", "Vertical Edge (X)"},
       {"off", "automatic", "feature", "horizontal", "vertical"}, "Optional second region."},
      {"region2_x", "Region 2 X (%)", "double", "50", 0, 100, {}, {}, "Centre from the left."},
      {"region2_y", "Region 2 Y (%)", "double", "8", 0, 100, {}, {}, "Centre from the top."},
      {"region2_size", "Region 2 Size (%)", "double", "6", 1, 25, {}, {}, "Percentage of image width."},
      {"axes", "Correct", "choice", "both", 0, 2, {"Horizontal and Vertical", "Horizontal Only", "Vertical Only"},
       {"both", "horizontal", "vertical"}, "Which movement to remove."},
      {"search", "Search Range (%)", "double", "2.5", 0.1, 15, {}, {},
       "How far an edge may move from its position on the reference frame, as a percentage of the frame width. Raise it for prints that jump a lot."},
      {"reference", "Reference Frame", "integer", "0", -100000000, 100000000, {}, {},
       "The frame whose position is kept (file frame number). Every other frame is lined up with it. A frame outside the clip means the first frame."},
      {"edge_left", "Left Edge", "boolean", "on", 0, 1, {}, {}, "Measure the left edge of the frame."},
      {"edge_right", "Right Edge", "boolean", "on", 0, 1, {}, {}, "Measure the right edge of the frame."},
      {"edge_top", "Top Edge", "boolean", "on", 0, 1, {}, {}, "Measure the top edge of the frame."},
      {"edge_bottom", "Bottom Edge", "boolean", "on", 0, 1, {}, {}, "Measure the bottom edge of the frame."},
      {"strength", "Strength", "double", "1", 0, 1, {}, {}, "How much of the measured movement is removed. 1 removes all of it."},
      {"fill_gaps", "Fill Gaps (Frames)", "integer", "3", 0, 12, {}, {},
       "When an edge cannot be read on a frame (a splice, a dark frame), take its position from the frames up to this many frames away. 0 leaves such frames as they are."},
      {"opaque_border", "Fill Exposed Edges", "boolean", "on", 0, 1, {}, {},
       "Keep opaque film scans opaque where stabilization uncovers black edges. Disable for transparent borders. Existing transparency is shifted normally."},
      {"lobes", "Resampling Lobes", "integer", "32", 2, 32, {}, {},
       "Length of the windowed-sinc resampling filter (2-32). Larger values retain more detail."},
      {"analysis", "Tracking File", "string", "", 0, 0, {}, {},
       "Leave empty: the tool measures every frame itself. Or a FilmGateStabilizer.ofx.txt written by the command-line analyzer (or by --export-tracking), which then replaces the settings above."},
      {"matching", "Find Tracking Frame", "choice", "image", 0, 1, {"Match by Image", "Use Frame Numbers"}, {"image", "frame_numbers"},
       "Match by Image finds the scan frame from its borders and picture. Use Frame Numbers adds the tracking frame offset to the frame number."},
      {"offset", "Tracking Frame Offset", "integer", "0", -100000000, 100000000, {}, {},
       "Added to the frame number to give the tracking file frame number (Use Frame Numbers)."},
  };
  return t;
}
const ParamInfo* findParam(std::string name) {
  std::replace(name.begin(), name.end(), '-', '_');
  for (const auto& p : paramTable()) if (name == p.name) return &p;
  return nullptr;
}
std::string lower(std::string s) {
  for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string normalise(std::string s) {
  s = lower(s);
  for (auto& c : s) if (c == ' ' || c == '-') c = '_';
  return s;
}

double parseDouble(const std::string& v, const std::string& what) {
  try {
    size_t used = 0;
    const double d = std::stod(v, &used);
    if (used == v.size() && std::isfinite(d)) return d;
  } catch (...) {}
  throw UsageError(what + ": not a number: '" + v + "'");
}
long parseLong(const std::string& v, const std::string& what) {
  try {
    size_t used = 0;
    const long d = std::stol(v, &used);
    if (used == v.size()) return d;
  } catch (...) {}
  throw UsageError(what + ": not an integer: '" + v + "'");
}
bool parseBool(const std::string& v, const std::string& what) {
  const auto s = lower(v);
  if (s == "1" || s == "on" || s == "true" || s == "yes") return true;
  if (s == "0" || s == "off" || s == "false" || s == "no") return false;
  throw UsageError(what + ": expected on or off, got '" + v + "'");
}

// Sets plugin parameter `name` from a command-line value; checks the plugin's range.
void setParam(fgsh::Params& p, const std::string& rawName, const std::string& value) {
  const ParamInfo* info = findParam(rawName);
  if (!info) throw UsageError("unknown plugin parameter '" + rawName + "' (see --list-params)");
  const std::string name = info->name;
  if (std::string(info->type) == "choice") {
    const std::string v = normalise(value);
    int chosen = -1;
    for (size_t k = 0; k < info->options.size(); ++k)
      if (v == info->keywords[k] || v == normalise(info->options[k]) || v == std::to_string(k)) chosen = int(k);
    if (v == "auto") {
      for (size_t k = 0; k < info->keywords.size(); ++k) if (info->keywords[k] == "automatic") chosen = int(k);
    }
    if (name == "track" && v == "custom") chosen = 3;
    if (name == "track" && (v == "edges" || v == "frame_edge")) chosen = 0;
    if (name == "track" && (v == "perfs" || v == "perforation")) chosen = 1;
    if (name == "axes" && (v == "horizontal_and_vertical" || v == "xy")) chosen = 0;
    if (name == "axes" && (v == "horizontal_only" || v == "x")) chosen = 1;
    if (name == "axes" && (v == "vertical_only" || v == "y")) chosen = 2;
    if (chosen < 0) {
      std::string all;
      for (size_t k = 0; k < info->keywords.size(); ++k) all += (k ? ", " : "") + info->keywords[k];
      throw UsageError(name + ": expected one of " + all + ", got '" + value + "'");
    }
    if (name == "track") p.track = chosen;
    else if (name == "perf_side") p.perfSide = chosen;
    else if (name == "axes") p.axes = chosen;
    else if (name == "correct_rotation") p.correctRotation = chosen;
    else if (name == "frame_size") p.frameSize = chosen;
    else if (name == "frame_line") p.frameLine = chosen;
    else if (name == "region1_mode") p.regionMode[0] = chosen;
    else if (name == "region2_mode") p.regionMode[1] = chosen;
    else if (name == "reference_mode") {
      p.referenceMode = chosen;
      if (!chosen) p.reference = 0;
    }
    else if (name == "matching") p.matching = chosen;
    return;
  }
  if (std::string(info->type) == "boolean") {
    const bool b = parseBool(value, name);
    if (name == "edge_left") p.edge[0] = b;
    else if (name == "edge_right") p.edge[1] = b;
    else if (name == "edge_top") p.edge[2] = b;
    else if (name == "edge_bottom") p.edge[3] = b;
    else if (name == "opaque_border") p.opaqueBorder = b;
    return;
  }
  if (std::string(info->type) == "string") { p.analysis = value; return; }
  const double d = std::string(info->type) == "double" ? parseDouble(value, name) : double(parseLong(value, name));
  if (d < info->min || d > info->max) throw UsageError(name + ": " + value + " is outside the plugin's range " + jnum(info->min) + " to " + jnum(info->max));
  if (name == "search") p.search = d;
  else if (name == "strength") p.strength = d;
  else if (name == "reference") { p.reference = long(d); p.referenceMode = 1; }
  else if (name == "region1_x" || name == "region2_x") p.regionX[name == "region2_x"] = d;
  else if (name == "region1_y" || name == "region2_y") p.regionY[name == "region2_y"] = d;
  else if (name == "region1_size" || name == "region2_size") p.regionSize[name == "region2_size"] = d;
  else if (name == "fill_gaps") p.fillGaps = int(d);
  else if (name == "lobes") p.lobes = int(d);
  else if (name == "offset") p.offset = int(d);
}

std::string paramsJson(const fgsh::Params& p) {
  const auto& t = paramTable();
  auto opt = [&](const char* name, int k) { for (const auto& i : t) if (!std::strcmp(i.name, name)) return i.keywords[size_t(k)]; return std::string(); };
  J j;
  j.s("track", opt("track", p.track)).s("perf_side", opt("perf_side", p.perfSide)).s("axes", opt("axes", p.axes)).n("search", p.search)
      .s("correct_rotation", opt("correct_rotation", p.correctRotation)).s("frame_size", opt("frame_size", p.frameSize)).s("frame_line", opt("frame_line", p.frameLine))
      .s("region1_mode", opt("region1_mode", p.regionMode[0])).n("region1_x", p.regionX[0]).n("region1_y", p.regionY[0]).n("region1_size", p.regionSize[0])
      .s("region2_mode", opt("region2_mode", p.regionMode[1])).n("region2_x", p.regionX[1]).n("region2_y", p.regionY[1]).n("region2_size", p.regionSize[1])
      .s("reference_mode", opt("reference_mode", p.referenceMode)).i("reference", p.reference).b("edge_left", p.edge[0]).b("edge_right", p.edge[1]).b("edge_top", p.edge[2]).b("edge_bottom", p.edge[3])
      .n("strength", p.strength).i("fill_gaps", p.fillGaps).b("opaque_border", p.opaqueBorder).i("lobes", p.lobes)
      .raw("analysis", p.analysis.empty() ? "null" : jstr(p.analysis)).s("matching", opt("matching", p.matching)).i("offset", p.offset);
  return j.str();
}

std::string paramSchemaJson() {
  std::vector<std::string> all;
  for (const auto& p : paramTable()) {
    J j;
    j.s("name", p.name).s("flag", "--" + [&] { std::string s = p.name; std::replace(s.begin(), s.end(), '_', '-'); return s; }()).s("label", p.label).s("type", p.type).s("default", p.def);
    if (!std::strcmp(p.type, "double") || !std::strcmp(p.type, "integer")) j.n("min", p.min).n("max", p.max);
    if (!p.options.empty()) {
      std::vector<std::string> o;
      for (size_t k = 0; k < p.options.size(); ++k) o.push_back(J().s("value", p.keywords[k]).s("label", p.options[k]).i("plugin_index", long(k)).str());
      j.raw("options", jarr(o));
    }
    j.s("hint", p.hint);
    all.push_back(j.str());
  }
  return J().s("tool", "fgs_cli").s("version", FGS_VERSION).raw("params", jarr(all)).str(2);
}

// ------------------------------------------------------------------ sequences
struct Sequence {
  fs::path directory;
  std::string prefix, suffix;  // around the frame number
  int padding = 0;
  bool single = false;         // one file without a frame number
  std::map<long, fs::path> frames;
  std::string pattern() const {
    if (single) return (directory / (prefix + suffix)).string();
    return (directory / (prefix + "%0" + std::to_string(padding) + "d" + suffix)).string();
  }
};

// Splits a file name into prefix, frame number and suffix (the last run of digits before the extension).
bool splitNumbered(const std::string& name, std::string& prefix, std::string& digits, std::string& suffix) {
  const size_t dot = name.find_last_of('.');
  const size_t stem = dot == std::string::npos ? name.size() : dot;
  size_t end = stem;
  while (end > 0 && !std::isdigit(static_cast<unsigned char>(name[end - 1]))) --end;
  if (end == 0) return false;
  size_t start = end;
  while (start > 0 && std::isdigit(static_cast<unsigned char>(name[start - 1]))) --start;
  // A '-' immediately before the digits that follows another digit-free separator is a negative frame; keep it simple: no negatives.
  prefix = name.substr(0, start);
  digits = name.substr(start, end - start);
  suffix = name.substr(end);
  return digits.size() <= 9;
}

bool supported(const std::string& name) {
  fgsio::Format f;
  return fgsio::formatOf(name, f);
}

void scanDirectory(Sequence& s) {
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(s.directory, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::string name = entry.path().filename().string();
    std::string pre, digits, suf;
    if (!splitNumbered(name, pre, digits, suf) || pre != s.prefix || suf != s.suffix) continue;
    if (digits.size() != size_t(s.padding) && !(digits.size() > size_t(s.padding) && digits[0] != '0')) continue;
    if (!s.frames.emplace(std::stol(digits), entry.path()).second)
      throw UsageError("duplicate frame number in " + s.directory.string() + ": " + digits);
  }
  if (ec) throw UsageError("cannot list " + s.directory.string() + ": " + ec.message());
}

// INPUT is a directory holding one sequence, a pattern (name.%07d.dpx or name.#######.dpx), or
// one frame file. A numbered file brings its sequence along as temporal context unless `alone`.
Sequence discover(const std::string& input, bool alone, long& singleFrame) {
  Sequence s;
  singleFrame = LONG_MIN;
  const fs::path in(input);
  std::error_code ec;
  if (fs::is_directory(in, ec)) {
    std::map<std::string, Sequence> found;
    for (const auto& entry : fs::directory_iterator(in, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      const std::string name = entry.path().filename().string();
      if (!supported(name) || name[0] == '.') continue;
      std::string pre, digits, suf;
      if (!splitNumbered(name, pre, digits, suf)) continue;
      const std::string key = pre + "\n" + suf;
      auto& q = found[key];
      q.directory = in; q.prefix = pre; q.suffix = suf;
      q.padding = q.padding ? std::min(q.padding, int(digits.size())) : int(digits.size());
      if (!q.frames.emplace(std::stol(digits), entry.path()).second)
        throw UsageError("duplicate frame number in " + input + ": " + digits);
    }
    if (found.empty()) throw UsageError(input + ": no numbered .dpx or .exr frames in this folder");
    if (found.size() > 1) {
      std::string list;
      for (const auto& kv : found) list += "\n  " + kv.second.pattern() + " (" + std::to_string(kv.second.frames.size()) + " frames)";
      throw UsageError(input + ": the folder holds more than one sequence; pass one pattern:" + list);
    }
    s = found.begin()->second;
    return s;
  }
  const std::string name = in.filename().string();
  if (!supported(name)) throw UsageError(input + ": not a .dpx or .exr file, pattern or folder");
  s.directory = in.parent_path().empty() ? fs::path(".") : in.parent_path();
  const size_t pct = name.find('%');
  const size_t hash = name.find('#');
  if (pct != std::string::npos) {
    int pad = 0; size_t end = pct + 1;
    if (end < name.size() && name[end] == '0') ++end;
    while (end < name.size() && std::isdigit(static_cast<unsigned char>(name[end]))) {
      pad = pad * 10 + (name[end++] - '0');
      if (pad > 9) throw UsageError(input + ": frame numbers may have at most nine digits");
    }
    if (end >= name.size() || name[end] != 'd') throw UsageError(input + ": bad pattern (use name.%07d.dpx)");
    s.prefix = name.substr(0, pct); s.suffix = name.substr(end + 1); s.padding = std::max(1, pad);
    scanDirectory(s);
    if (s.frames.empty()) throw UsageError(input + ": no frames match this pattern");
    return s;
  }
  if (hash != std::string::npos) {
    size_t end = hash;
    while (end < name.size() && name[end] == '#') ++end;
    s.prefix = name.substr(0, hash); s.suffix = name.substr(end); s.padding = int(end - hash);
    scanDirectory(s);
    if (s.frames.empty()) throw UsageError(input + ": no frames match this pattern");
    return s;
  }
  if (!fs::is_regular_file(in, ec)) throw UsageError(input + ": no such file");
  std::string pre, digits, suf;
  if (!splitNumbered(name, pre, digits, suf)) {
    s.single = true; s.prefix = in.stem().string(); s.suffix = in.extension().string();
    s.frames[0] = in;
    singleFrame = 0;
    return s;
  }
  s.prefix = pre; s.suffix = suf; s.padding = int(digits.size());
  singleFrame = std::stol(digits);
  if (alone) s.frames[singleFrame] = in;
  else scanDirectory(s);
  return s;
}

// "1001-1100", "1001", "1001-1010,1050,1060-1070"
std::vector<long> parseFrames(const std::string& spec, const std::string& what) {
  std::vector<long> out;
  std::stringstream ss(spec);
  std::string part;
  while (std::getline(ss, part, ',')) {
    if (part.empty()) continue;
    const size_t dash = part.find('-', 1);
    if (dash == std::string::npos) { out.push_back(parseLong(part, what)); continue; }
    const long a = parseLong(part.substr(0, dash), what), b = parseLong(part.substr(dash + 1), what);
    if (b < a) throw UsageError(what + ": range " + part + " runs backwards");
    if (a < -999999999 || b > 999999999 || b - a > 10000000) throw UsageError(what + ": range " + part + " is too long");
    for (long f = a; f <= b; ++f) out.push_back(f);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  if (out.empty()) throw UsageError(what + ": no frames in '" + spec + "'");
  return out;
}

fs::path canonicalPath(const fs::path& p) {
  std::error_code ec;
  auto c = fs::weakly_canonical(fs::absolute(p, ec), ec);
  return ec ? fs::absolute(p) : c;
}

// ------------------------------------------------------------------ options
struct Options {
  std::string input, output, jsonPath, exportTracking;
  std::string frames, clipRange;
  std::string format = "same", exrPixelType = "same", exrCompression = "same";
  int dpxBits = 10;
  bool dryRun = false, analyzeOnly = false, overwrite = false, strict = false, alone = false, quiet = false, pretty = true;
  fgsh::Params params;
};

const char* kHelp = R"(fgs_cli - FilmGate Stabilizer without an OFX host (plugin version )" FGS_VERSION R"()

Removes gate weave from DPX or OpenEXR film scans with the plugin's own live tracking
(frame edges or perforations) and its 32-lobe windowed-sinc shift. Neighbouring frames
are read for tracking; only the target frames are written. A JSON summary goes to stdout.

Usage:
  fgs_cli INPUT -o OUTPUT_DIR [options]
  fgs_cli INPUT --dry-run [options]
  fgs_cli INPUT --analyze-only --export-tracking FILE [options]
  fgs_cli --list-params | --help | --version

INPUT
  folder with one sequence, a pattern (scan.%07d.dpx or scan.#######.exr), or one
  frame file. A numbered file brings the rest of its sequence along as context and
  only that frame is written (add --single to use the file alone).

Frames and output
  -o, --output DIR        new folder for the corrected frames (never the input folder)
  --frames SPEC           target frames to write: 1001-1100, 1001, 1001-1010,1050 (default: all)
  --clip-range A-B        frames that count as the clip for context and the reference
                          (like a trimmed clip in a host; default: the whole sequence)
  --single                treat a numbered INPUT file as a one-frame clip
  --format same|dpx|exr   output format (default: same as input)
  --exr-pixel-type same|half|float    (default: same as input; half from DPX)
  --exr-compression same|none|zips|zip  (default: same as input when writable, else zip)
  --dpx-bits 10|16        bit depth for DPX made from EXR (default 10)
  --overwrite             replace existing files in OUTPUT_DIR (never an input file)

Plugin controls (plugin names; '-' or '_' both work)
  --track automatic|frame_edges|perforations|custom_region   (default automatic)
  --perf-side automatic|left|right    Perforation Side (default automatic)
  --axes both|horizontal|vertical     Correct (default both)
  --correct-rotation off|on           Correct Rotation (default off)
  --frame-size off|on                 Correct Frame Size (default off)
  --frame-line automatic|upper|lower  Frame Line (default automatic)
  --search PCT                        Search Range (%), 0.1-15 (default 2.5)
  --reference-mode automatic|choose_frame   (default automatic)
  --reference FRAME                   file frame number, selects choose_frame
  --region1-mode automatic|feature|horizontal|vertical
  --region2-mode off|automatic|feature|horizontal|vertical
  --region1-x PCT --region1-y PCT --region1-size PCT   (defaults 50, 92, 6)
  --region2-x PCT --region2-y PCT --region2-size PCT   (defaults 50, 8, 6)
  --edge-left on|off, --edge-right on|off, --edge-top on|off, --edge-bottom on|off
  --strength 0-1                      Strength (default 1)
  --fill-gaps 0-12                    Fill Gaps (Frames) (default 3)
  --opaque-border on|off              Fill Exposed Edges (default on)
  --lobes 2-32                        Resampling Lobes (default 32)
  --analysis FILE                     Tracking File (FilmGateStabilizer.ofx.txt); replaces live tracking
  --matching image|frame_numbers      Find Tracking Frame (default image)
  --offset N                          Tracking Frame Offset (default 0)
  --set NAME=VALUE                    any plugin control by its plugin name
  --list-params                       print every control with default, range and options (JSON)

Run
  --dry-run               check inputs and settings, print the plan; read headers only, write nothing
  --analyze-only          measure the targets, write no frames
  --export-tracking FILE  write per-frame corrections: .json, .csv, or .ofx.txt (a tracking file
                          the plugin applies with Find Tracking Frame = Use Frame Numbers)
  --json FILE             also write the JSON summary to FILE
  --compact               one-line JSON
  --strict                exit 3 when any frame is left uncorrected or a warning is raised
  --quiet                 no progress on stderr

Exit status: 0 done, 1 failed, 2 bad arguments or inputs, 3 --strict and a warning.
)";

Options parseArgs(int argc, char** argv, bool& done) {
  Options o;
  done = false;
  std::vector<std::string> a(argv + 1, argv + argc);
  auto value = [&](size_t& k, const std::string& flag, const std::string& inline_) -> std::string {
    if (!inline_.empty()) return inline_;
    if (k + 1 >= a.size()) throw UsageError(flag + " needs a value");
    return a[++k];
  };
  for (size_t k = 0; k < a.size(); ++k) {
    std::string arg = a[k], inlineValue;
    if (arg.rfind("--", 0) == 0) {
      const size_t eq = arg.find('=');
      if (eq != std::string::npos && arg.rfind("--set", 0) != 0) { inlineValue = arg.substr(eq + 1); arg = arg.substr(0, eq); if (inlineValue.empty()) throw UsageError(arg + " needs a value"); }
      else if (eq != std::string::npos) { inlineValue = arg.substr(eq + 1); arg = "--set"; }
    }
    if (arg == "-h" || arg == "--help") { std::fputs(kHelp, stdout); done = true; return o; }
    if (arg == "--version") { std::printf("fgs_cli %s\n", FGS_VERSION); done = true; return o; }
    if (arg == "--list-params") { std::printf("%s\n", paramSchemaJson().c_str()); done = true; return o; }
    if (arg == "-o" || arg == "--output") o.output = value(k, arg, inlineValue);
    else if (arg == "--frames" || arg == "--frame") o.frames = value(k, arg, inlineValue);
    else if (arg == "--clip-range") o.clipRange = value(k, arg, inlineValue);
    else if (arg == "--format") o.format = lower(value(k, arg, inlineValue));
    else if (arg == "--exr-pixel-type") o.exrPixelType = lower(value(k, arg, inlineValue));
    else if (arg == "--exr-compression") o.exrCompression = lower(value(k, arg, inlineValue));
    else if (arg == "--dpx-bits") o.dpxBits = int(parseLong(value(k, arg, inlineValue), arg));
    else if (arg == "--json") o.jsonPath = value(k, arg, inlineValue);
    else if (arg == "--export-tracking") o.exportTracking = value(k, arg, inlineValue);
    else if (arg == "--dry-run") o.dryRun = true;
    else if (arg == "--analyze-only") o.analyzeOnly = true;
    else if (arg == "--overwrite") o.overwrite = true;
    else if (arg == "--strict") o.strict = true;
    else if (arg == "--single") o.alone = true;
    else if (arg == "--quiet") o.quiet = true;
    else if (arg == "--compact") o.pretty = false;
    else if (arg == "--set") {
      const std::string v = value(k, arg, inlineValue);
      const size_t eq = v.find('=');
      if (eq == std::string::npos) throw UsageError("--set needs NAME=VALUE");
      setParam(o.params, v.substr(0, eq), v.substr(eq + 1));
    } else if (arg.rfind("--", 0) == 0 && findParam(arg.substr(2))) setParam(o.params, arg.substr(2), value(k, arg, inlineValue));
    else if (arg.rfind("--no-", 0) == 0 && findParam(arg.substr(5))) setParam(o.params, arg.substr(5), "off");
    else if (!arg.empty() && arg[0] == '-' && arg != "-") throw UsageError("unknown option " + arg + " (see --help)");
    else if (o.input.empty()) o.input = arg;
    else throw UsageError("more than one INPUT given: '" + o.input + "' and '" + arg + "'");
  }
  if (o.input.empty()) throw UsageError("no INPUT given (see --help)");
  if (o.output.empty() && !o.dryRun && !o.analyzeOnly) throw UsageError("no output folder: pass -o OUTPUT_DIR, or --dry-run / --analyze-only");
  if (o.format != "same" && o.format != "dpx" && o.format != "exr") throw UsageError("--format: same, dpx or exr");
  if (o.exrPixelType != "same" && o.exrPixelType != "half" && o.exrPixelType != "float") throw UsageError("--exr-pixel-type: same, half or float");
  if (o.exrCompression != "same" && o.exrCompression != "none" && o.exrCompression != "zips" && o.exrCompression != "zip")
    throw UsageError("--exr-compression: same, none, zips or zip");
  if (o.dpxBits != 10 && o.dpxBits != 16) throw UsageError("--dpx-bits: 10 or 16");
  return o;
}

// ------------------------------------------------------------------ frame cache
// Decoded frames, a few at a time (the target and the frames just read around it).
struct FrameCache {
  const Sequence* seq = nullptr;
  std::map<long, std::shared_ptr<fgsio::FrameImage>> frames;
  std::vector<long> order;
  size_t limit = 3;
  double decodeMs = 0;
  int decoded = 0;
  std::vector<std::string>* warnings = nullptr;
  std::set<long> failed;
  std::shared_ptr<fgsio::FrameImage> get(long t) {
    auto it = frames.find(t);
    if (it != frames.end()) return it->second;
    auto f = seq->frames.find(t);
    if (f == seq->frames.end()) return nullptr;
    const auto started = Clock::now();
    std::shared_ptr<fgsio::FrameImage> image;
    try {
      image = std::make_shared<fgsio::FrameImage>(fgsio::readFrame(f->second.string()));
    } catch (const std::exception& x) {
      if (failed.insert(t).second && warnings) warnings->push_back(std::string("frame ") + std::to_string(t) + " unreadable: " + x.what());
      return nullptr;
    }
    decodeMs += ms(Clock::now() - started);
    ++decoded;
    frames[t] = image;
    order.push_back(t);
    while (order.size() > limit) { frames.erase(order.front()); order.erase(order.begin()); }
    return image;
  }
};

fgsh::Picture picture(const fgsio::FrameImage& f) {
  fgsh::Picture p;
  p.width = f.width; p.height = f.height; p.channels = f.channels; p.data = f.pixels.data();
  return p;
}

struct FrameResult {
  long frame = 0;
  std::string input, output;
  bool corrected = false, written = false;
  fgsh::Correction c;
  long analysisIndex = -1;
  int analysisFrame = 0;
  bool similarity = false;
  std::string note, error;
  double readMs = 0, trackMs = 0, shiftMs = 0, writeMs = 0;
};

std::string csvNum(double v) { return std::isfinite(v) ? jnum(v, 6) : ""; }

void exportTracking(const std::string& path, const std::vector<FrameResult>& results, const fgsh::LiveState* st, int width, int height,
                    int radius, const std::string& summaryJson, bool overwrite, const gatelock::Analysis* analysis) {
  std::ostringstream out;
  if (fgsio::hasExtension(path, ".csv")) {
    out << "frame,dx,dy,corrected,measured_x,measured_y,resolved_x,resolved_y,filled_x,filled_y,rejected_x,rejected_y,rotation_radians,note\n";
    for (const auto& r : results)
      out << r.frame << "," << jnum(r.c.dx) << "," << jnum(r.c.dy) << "," << (r.corrected ? 1 : 0) << "," << csvNum(r.c.measured[0]) << ","
          << csvNum(r.c.measured[1]) << "," << csvNum(r.c.resolved[0]) << "," << csvNum(r.c.resolved[1]) << "," << r.c.filled[0] << ","
          << r.c.filled[1] << "," << r.c.rejected[0] << "," << r.c.rejected[1] << "," << jnum(r.c.theta, 12) << "," << jstr(r.note) << "\n";
  } else if (fgsio::hasExtension(path, ".ofx.txt") || fgsio::hasExtension(path, ".txt")) {
    // A version 3 file keeps the inverse rotation and its pixel-centre pivot.
    const bool rotated = (analysis && analysis->hasSimilarity) || std::any_of(results.begin(), results.end(), [](const FrameResult& r) { return r.c.theta != 0; });
    double centers[4] = {0, double(width), 0, double(height)};
    bool bright[4] = {false, false, false, false};
    if (st) for (int k = 0; k < 4; ++k) if (st->geometry.found[k]) { centers[k] = st->geometry.center[k]; bright[k] = st->geometry.bright[k]; }
    char line[512];
    const bool affine = analysis && analysis->hasAffine;
    out << "film-gate-stabilizer-ofx " << (affine ? 4 : rotated ? 3 : 1) << "\n# written by fgs_cli " FGS_VERSION ": live tracking, applied corrections\n";
    out << "size " << width << " " << height << "\n";
    if (rotated) {
      const double scale = analysis ? double(width) / analysis->width : 1.;
      const double cx = analysis ? (analysis->pivot[0] + .5) * scale - .5 : .5 * (width - 1);
      const double cy = analysis ? (analysis->pivot[1] + .5) * scale - .5 : .5 * (height - 1);
      std::snprintf(line, sizeof line, "pivot %.17g %.17g\n", cx, cy);
      out << line;
    }
    out << "polarity";
    for (bool b : bright) out << (b ? " bright" : " dark");
    out << "\ngate 0 0 " << width << " " << height << "\n";
    std::snprintf(line, sizeof line, "centers %.6f %.6f %.6f %.6f\n", centers[0], centers[1], centers[2], centers[3]);
    out << line << "probe_radius " << std::max(2, radius) << "\nframes " << results.size() << "\n";
    for (const auto& r : results) {
      std::snprintf(line, sizeof line, "%ld %ld %.17g %.17g %d nan nan nan nan", r.frame, r.frame, r.c.dx, r.c.dy, r.corrected ? 1 : 0);
      out << line;
      if (rotated) {
        const auto* frame = analysis && r.analysisIndex >= 0 && r.similarity ? &analysis->frames[size_t(r.analysisIndex)] : nullptr;
        const double a = frame ? frame->inverseA : std::cos(r.c.theta);
        const double b = frame ? frame->inverseB : -std::sin(r.c.theta);
        if (affine) {
          const double m[4] = {frame ? frame->affine[0] : a, frame ? frame->affine[1] : -b, frame ? frame->affine[2] : b, frame ? frame->affine[3] : a};
          std::snprintf(line, sizeof line, " %.17g %.17g %.17g %.17g", m[0], m[1], m[2], m[3]);
        } else {
          std::snprintf(line, sizeof line, " %.17g %.17g", a, b);
        }
        out << line;
      }
      out << "\n";
    }
  } else {
    out << summaryJson << "\n";
  }
  const auto text = out.str();
  fgsio::writeAll(path, {text.begin(), text.end()}, overwrite);
}

}  // namespace

int main(int argc, char** argv) {
  const auto started = Clock::now();
  std::vector<std::string> warnings, errors;
  Options o;
  std::vector<std::string> command;
  for (int k = 0; k < argc; ++k) command.push_back(jstr(argv[k]));
  J summary;
  summary.s("tool", "fgs_cli").s("version", FGS_VERSION).i("schema", 1).raw("command", jarr(command));
  int exitCode = kExitOk;
  bool writeSummary = false;
  auto finish = [&](const std::string& status) {
    summary.s("status", status).i("exit_code", exitCode);
    std::vector<std::string> w, e;
    for (const auto& s : warnings) w.push_back(jstr(s));
    for (const auto& s : errors) e.push_back(jstr(s));
    summary.raw("warnings", jarr(w)).raw("errors", jarr(e));
    summary.n("total_ms", ms(Clock::now() - started), 1);
    const std::string text = summary.str(o.pretty ? 2 : -1);
    if (writeSummary && !o.jsonPath.empty()) {
      try {
        const std::string payload = text + "\n";
        fgsio::writeAll(o.jsonPath, {payload.begin(), payload.end()}, o.overwrite);
      } catch (const std::exception& x) {
        std::fprintf(stderr, "fgs_cli: %s\n", x.what());
        std::printf("%s\n", J().s("tool", "fgs_cli").s("status", "failed").i("exit_code", kExitFailed)
                    .raw("errors", jarr({jstr(x.what())})).str().c_str());
        return kExitFailed;
      }
    }
    std::printf("%s\n", text.c_str());
    return exitCode;
  };
  try {
    bool done = false;
    o = parseArgs(argc, argv, done);
    if (done) return kExitOk;
  } catch (const UsageError& x) {
    errors.push_back(x.what());
    std::fprintf(stderr, "fgs_cli: %s\n", x.what());
    exitCode = kExitUsage;
    return finish("error");
  }
  auto log = [&](const char* fmt, auto... args) {
    if (o.quiet) return;
    std::fprintf(stderr, fmt, args...);
    std::fflush(stderr);
  };
  try {
    // ---------------------------------------------------------------- plan
    long singleFrame = LONG_MIN;
    Sequence seq = discover(o.input, o.alone, singleFrame);
    const long first = seq.frames.begin()->first, last = seq.frames.rbegin()->first;
    double range[2] = {double(first), double(last)};
    if (!o.clipRange.empty()) {
      const auto r = parseFrames(o.clipRange, "--clip-range");
      range[0] = double(r.front()); range[1] = double(r.back());
    }
    std::vector<long> targets;
    if (!o.frames.empty()) targets = parseFrames(o.frames, "--frames");
    else if (singleFrame != LONG_MIN) targets = {singleFrame};
    else for (const auto& kv : seq.frames) if (kv.first >= range[0] && kv.first <= range[1]) targets.push_back(kv.first);
    if (targets.empty()) throw UsageError("no target frames within the requested clip range");
    std::vector<long> missingTargets;
    for (long t : targets) {
      if (!seq.frames.count(t)) missingTargets.push_back(t);
      else if (t < range[0] || t > range[1]) throw UsageError("target frame " + std::to_string(t) + " is outside --clip-range");
    }
    if (!missingTargets.empty()) {
      std::string list;
      for (size_t k = 0; k < missingTargets.size() && k < 20; ++k) list += (k ? ", " : "") + std::to_string(missingTargets[k]);
      throw UsageError("target frames not on disk: " + list + (missingTargets.size() > 20 ? ", ..." : ""));
    }
    std::vector<long> gaps;
    for (long f = first; f <= last && gaps.size() < 1000; ++f) if (!seq.frames.count(f)) gaps.push_back(f);
    if (!gaps.empty()) warnings.push_back("the sequence has " + std::to_string(gaps.size()) + (gaps.size() >= 1000 ? "+" : "") +
                                          " missing frame numbers between " + std::to_string(first) + " and " + std::to_string(last));
    const auto head = fgsio::readFrame(seq.frames.at(targets.front()).string(), false);
    const fgsio::Format outFormat = o.format == "dpx" ? fgsio::Format::Dpx : o.format == "exr" ? fgsio::Format::Exr : head.format;
    // Output folder: never the input folder, never an input file.
    const fs::path inDir = canonicalPath(seq.directory);
    fs::path outDir;
    if (!o.output.empty()) {
      outDir = canonicalPath(o.output);
      if (outDir == inDir) throw UsageError("the output folder is the input folder; choose a new folder");
    }
    auto outName = [&](long t) {
      std::string name = seq.frames.at(t).filename().string();
      if (outFormat != head.format) {
        const size_t dot = name.find_last_of('.');
        name = (dot == std::string::npos ? name : name.substr(0, dot)) + (outFormat == fgsio::Format::Dpx ? ".dpx" : ".exr");
      }
      return name;
    };
    const bool writing = !o.dryRun && !o.analyzeOnly;
    if (writing && !o.overwrite) {
      std::vector<std::string> exist;
      for (long t : targets) if (fs::exists(outDir / outName(t))) exist.push_back((outDir / outName(t)).string());
      if (!exist.empty()) throw UsageError(std::to_string(exist.size()) + " output file(s) already exist, e.g. " + exist.front() + "; pass --overwrite or choose a new folder");
    }
    const bool live = o.params.analysis.empty();
    if (!live && !fs::is_regular_file(o.params.analysis)) throw UsageError("--analysis: no such file " + o.params.analysis);
    // Validate all destinations before the first frame is written. A report is an
    // output too, including when an earlier step returned a usage error.
    const fs::path analysisPath = live ? fs::path() : canonicalPath(o.params.analysis);
    std::set<fs::path> reports;
    auto validate = [&](const fs::path& file, bool report) {
      const fs::path dest = canonicalPath(file);
      if (dest.parent_path() == inDir || dest == analysisPath)
        throw UsageError("output would replace an input or write to its folder: " + file.string());
      if (fs::is_symlink(file) || (fs::exists(file) && (!fs::is_regular_file(file) || fs::hard_link_count(file) > 1)))
        throw UsageError("output must be an unlinked regular file: " + file.string());
      if (reports.count(dest)) throw UsageError("two outputs have the same path: " + file.string());
      if (report) {
        if (fs::exists(file) && !o.overwrite) throw UsageError("output already exists: " + file.string());
        if (!fs::is_directory(dest.parent_path()) && !(writing && dest.parent_path() == outDir))
          throw UsageError("output folder does not exist: " + dest.parent_path().string());
        reports.insert(dest);
      }
    };
    if (!o.dryRun) {
      if (!o.jsonPath.empty()) validate(o.jsonPath, true);
      if (!o.exportTracking.empty()) validate(o.exportTracking, true);
      if (writing) for (long t : targets) validate(outDir / outName(t), false);
    }
    // Output encoding.
    int exrType = head.format == fgsio::Format::Exr ? head.exrPixelType : 1;
    if (o.exrPixelType == "half") exrType = 1;
    if (o.exrPixelType == "float") exrType = 2;
    int exrCompression = head.format == fgsio::Format::Exr ? head.exrCompression : 3;
    if (exrCompression != 0 && exrCompression != 2 && exrCompression != 3) exrCompression = 3;
    if (o.exrCompression == "none") exrCompression = 0;
    if (o.exrCompression == "zips") exrCompression = 2;
    if (o.exrCompression == "zip") exrCompression = 3;
    if (head.format == fgsio::Format::Exr && o.exrCompression == "same" && exrCompression != head.exrCompression)
      warnings.push_back(std::string("input EXR compression ") + fgsio::exrCompressionName(head.exrCompression) + " is written as zip");
    const int width = head.width, height = head.height;
    const fgsh::Clip clipForSettings{{range[0], range[1]}, {}};
    const fgsh::LiveSettings planned = fgsh::liveSettings(o.params, clipForSettings, double(targets.front()), width);
    const long referenceUsed = planned.reference;
    const fgsh::Params& params = o.params;

    {
      J in;
      in.s("path", o.input).s("pattern", seq.pattern()).s("directory", inDir.string()).s("format", fgsio::formatName(head.format))
          .i("first", first).i("last", last).i("count", long(seq.frames.size())).i("missing", long(gaps.size()))
          .i("width", width).i("height", height).i("channels", head.channels).s("bit_depth", fgsio::bitDepthName(head))
          .s("description", head.describe());
      if (head.format == fgsio::Format::Exr) in.s("compression", fgsio::exrCompressionName(head.exrCompression));
      summary.raw("input", in.str());
      J clip;
      clip.i("first", long(range[0])).i("last", long(range[1])).i("targets", long(targets.size()))
          .i("first_target", targets.front()).i("last_target", targets.back());
      summary.raw("clip", clip.str());
      J out;
      out.raw("directory", outDir.empty() ? "null" : jstr(outDir.string())).s("format", fgsio::formatName(outFormat));
      if (outFormat == fgsio::Format::Exr) out.s("pixel_type", exrType == 1 ? "half" : "float").s("compression", fgsio::exrCompressionName(exrCompression));
      else out.s("bit_depth", head.format == fgsio::Format::Dpx ? fgsio::bitDepthName(head) : std::to_string(o.dpxBits) + "-bit");
      out.b("writes_frames", writing);
      summary.raw("output", out.str());
      summary.raw("params", paramsJson(params));
      J derived;
      derived.s("mode", live ? "live" : "tracking_file").i("search_radius_px", planned.radius).i("reference_frame", referenceUsed);
      std::vector<std::string> samples;
      for (long t : fgsh::sampleTimes(planned)) samples.push_back(std::to_string(t));
      if (live) derived.raw("sample_frames", jarr(samples)).i("context_frames_each_side", 6 + (planned.fillGaps > 0 ? planned.fillGaps : 0));
      summary.raw("derived", derived.str());
      summary.s("backend", "cpu").i("threads", std::max(1, std::min<int>(32, int(std::thread::hardware_concurrency()))));
    }
    if (o.dryRun) {
      log("fgs_cli: dry run: %zu target frame(s) of %s, nothing written\n", targets.size(), seq.pattern().c_str());
      return finish("dry_run");
    }
    if (writing) {
      std::error_code ec;
      fs::create_directories(outDir, ec);
      if (ec) throw std::runtime_error("cannot create " + outDir.string() + ": " + ec.message());
    }

    writeSummary = true;
    // ---------------------------------------------------------------- run
    FrameCache cache;
    cache.seq = &seq;
    cache.warnings = &warnings;
    const fgsh::Clip clip{{range[0], range[1]}, [&](long t, std::function<void(const fgsh::Picture&)> use) {
      if (t < range[0] || t > range[1]) return false;  // outside the clip, as the host would refuse
      auto f = cache.get(t);
      if (!f) return false;
      use(picture(*f));
      return true;
    }};
    std::shared_ptr<fgsh::LiveState> state;
    fgsh::LiveSettings ls;
    fgsh::LiveStatus status;
    fgsh::ReadingCache readings;
    std::shared_ptr<gatelock::Analysis> analysis;
    fgsh::Lock lock;
    double prepareMs = 0;
    std::vector<FrameResult> results;
    int passed = 0, failedFrames = 0;
    for (size_t k = 0; k < targets.size(); ++k) {
      const long t = targets[k];
      FrameResult r;
      r.frame = t;
      r.input = seq.frames.at(t).string();
      const auto readStart = Clock::now();
      const double decodeBefore = cache.decodeMs;
      auto image = cache.get(t);
      r.readMs = ms(Clock::now() - readStart);
      if (!image) {
        r.error = "cannot read this frame";
        errors.push_back("frame " + std::to_string(t) + ": cannot read " + r.input);
        ++failedFrames;
        results.push_back(r);
        continue;
      }
      // Keep this frame decoded while its neighbours are read.
      const auto keep = image;
      const fgsh::Picture current = picture(*image);
      std::vector<float> out;
      const auto trackStart = Clock::now();
      const double neighboursBefore = cache.decodeMs;
      (void)decodeBefore;
      bool shift = false;
      const gatelock::Similarity* similarity = nullptr;
      std::optional<gatelock::Similarity> map;
      if (live) {
        // The plugin keeps one live state per clip, keyed by the frame size: a frame of another
        // size makes it find the edges again (prepareLive), from sample frames of that size.
        if (!state || current.width != state->width || current.height != state->height) {
          if (state) warnings.push_back("frame " + std::to_string(t) + " is " + std::to_string(current.width) + "x" +
                                        std::to_string(current.height) + ", unlike the frames before it; edges are found again");
          ls = fgsh::liveSettings(params, clip, double(t), current.width);
          readings = fgsh::ReadingCache();
          const auto prepStart = Clock::now();
          try {
            state = fgsh::prepareLive(ls, clip, current, double(t));
            status = fgsh::liveStatus(*state, ls);
            if (!status.warning.empty()) warnings.push_back(status.warning);
          } catch (const std::exception& x) {
            // The plugin passes the frame through with the warning "Reference frame unreadable".
            state.reset();
            status = fgsh::LiveStatus();
            status.usable = false;
            status.status = "Reference frame unreadable";
            status.warning = x.what();
          }
          prepareMs += ms(Clock::now() - prepStart);
          log("fgs_cli: %s (reference %ld, search %d px)\n", status.status.c_str(), ls.reference, ls.radius);
        }
        if (!state) {
          r.note = status.warning;
        } else if (status.usable) {
          r.c = fgsh::liveCorrection(*state, ls, clip, current, double(t), readings);
          r.note = r.c.note;
          if (r.c.theta || r.c.scaleY != 1) {
            map.emplace(gatelock::Similarity::fromShiftRotationScale(r.c.dx, r.c.dy, r.c.theta, 0.5 * (current.width - 1), 0.5 * (current.height - 1),
                                                                     r.c.scaleY, r.c.pivotY));
            similarity = &*map;
            r.similarity = true;
          }
          shift = true;
        } else {
          r.note = status.warning;
        }
      } else {
        if (!analysis) analysis = std::make_shared<gatelock::Analysis>(gatelock::readAnalysis(params.analysis));
        const auto& a = *analysis;
        const double s = double(current.width) / a.width;
        if (std::abs(double(current.height) / a.height - s) > 1e-3) {
          r.note = "picture is " + std::to_string(current.width) + "x" + std::to_string(current.height) + ", tracking file is " +
                   std::to_string(a.width) + "x" + std::to_string(a.height) + "; aspect ratios differ.";
        } else {
          std::string note;
          const long index = fgsh::resolveIndex(params, lock, a, clip, double(t), current, s, note);
          if (index < 0) r.note = "frame left uncorrected: " + note;
          else {
            const auto& f = a.frames[size_t(index)];
            r.analysisIndex = index;
            r.analysisFrame = f.frame;
            r.c.dx = f.valid ? f.dx * s : 0.0;
            r.c.dy = f.valid ? f.dy * s : 0.0;
            r.c.value[0] = r.c.dx; r.c.value[1] = r.c.dy;
            map.emplace(f, a, s);
            if (f.valid && f.transforms()) {
              similarity = &*map;
              r.similarity = true;
              r.c.theta = std::atan2(-f.inverseB, f.inverseA);
            }
            shift = true;
          }
        }
      }
      r.trackMs = ms(Clock::now() - trackStart) - (cache.decodeMs - neighboursBefore);
      r.readMs += cache.decodeMs - neighboursBefore;
      r.corrected = shift && (r.c.dx != 0 || r.c.dy != 0 || similarity);
      if (!shift) { ++passed; if (!r.note.empty()) warnings.push_back("frame " + std::to_string(t) + ": " + r.note); }
      if (writing) {
        const auto shiftStart = Clock::now();
        fgsio::FrameImage result = *image;
        if (shift) fgsh::applyShift(current, result.pixels.data(), r.c.dx, r.c.dy, params.lobes, params.opaqueBorder, similarity);
        r.shiftMs = ms(Clock::now() - shiftStart);
        const auto writeStart = Clock::now();
        const fs::path target = outDir / outName(t);
        r.output = target.string();
        try {
          std::vector<uint8_t> bytes;
          if (outFormat == fgsio::Format::Dpx) {
            if (result.format != fgsio::Format::Dpx) fgsio::makeDpxHeader(result, o.dpxBits);
            bytes = fgsio::encodeDpx(result);
          } else {
            bytes = fgsio::encodeExr(result, exrType, exrCompression);
          }
          fgsio::writeAll(target.string(), bytes, o.overwrite);
          r.written = true;
        } catch (const std::exception& x) {
          r.error = x.what();
          errors.push_back("frame " + std::to_string(t) + ": " + x.what());
          ++failedFrames;
        }
        r.writeMs = ms(Clock::now() - writeStart);
      }
      log("fgs_cli: frame %ld  dx %+.3f  dy %+.3f%s%s\n", t, r.c.dx, r.c.dy, r.written ? "  written" : "", r.note.empty() ? "" : ("  (" + r.note + ")").c_str());
      results.push_back(r);
    }

    // ---------------------------------------------------------------- summary
    if (live && state) {
      J t;
      t.s("status", status.status).b("usable", status.usable);
      static const char* names[4] = {"left", "right", "top", "bottom"};
      J edges;
      for (int s = 0; s < 4; ++s) {
        J e;
        e.b("enabled", ls.edge[s]).b("found", state->geometry.found[s]);
        if (state->geometry.found[s]) e.n("position_px", state->geometry.center[s], 3).s("surround", state->geometry.bright[s] ? "bright" : "dark");
        edges.raw(names[s], e.str());
      }
      t.raw("edges", edges.str());
      t.s("source", state->track == fgs::kTrackCustom ? "custom_region" : state->track == fgs::kTrackEdges ? "frame_edges" : "perforations")
          .b("frame_lines", state->lines.found).b("black_bars", state->blackBars != 0)
          .b("trusted_x", state->trusted[0]).b("trusted_y", state->trusted[1]);
      if (state->track == fgs::kTrackPerforations) {
        const auto& s = state->strip;
        J p;
        p.s("side", state->otherStrip.found ? "both" : state->side ? "right" : "left").b("found", s.found);
        if (s.found) p.i("hole_columns_from", s.hole0).i("hole_columns_to", s.hole1).i("rows_from", s.y0).i("rows_to", s.y1);
        t.raw("perforations", p.str());
      }
      std::vector<std::string> used;
      for (long s : state->samples) used.push_back(std::to_string(s));
      if (state->profileSample >= 0 && size_t(state->profileSample) < state->samples.size())
        t.i("reference_frame_used", state->samples[size_t(state->profileSample)]);
      t.raw("sample_frames_read", jarr(used)).n("prepare_ms", prepareMs, 1).i("frames_measured", long(readings.measured.size()));
      summary.raw("tracking", t.str());
    } else if (!live && analysis) {
      summary.raw("tracking", J().s("status", "Using the tracking file").s("file", params.analysis).i("analysis_frames", long(analysis->frames.size())).str());
    }
    std::vector<std::string> frames;
    double sumRead = 0, sumTrack = 0, sumShift = 0, sumWrite = 0;
    int corrected = 0, written = 0;
    for (const auto& r : results) {
      J f;
      f.i("frame", r.frame).s("input", r.input).raw("output", r.output.empty() ? "null" : jstr(r.output))
          .n("dx", r.c.dx, 9).n("dy", r.c.dy, 9).n("rotation_radians", r.c.theta, 12).n("scale_y", r.c.scaleY, 9).b("corrected", r.corrected).b("written", r.written);
      if (live) {
        J m, v;
        m.n("x", r.c.measured[0]).n("y", r.c.measured[1]);
        v.n("x", r.c.value[0]).n("y", r.c.value[1]);
        f.raw("measured", m.str()).raw("decided", v.str())
            .raw("filled", J().b("x", r.c.filled[0]).b("y", r.c.filled[1]).str())
            .raw("rejected_as_misread", J().b("x", r.c.rejected[0]).b("y", r.c.rejected[1]).str());
      } else if (r.analysisIndex >= 0) {
        f.i("analysis_frame", r.analysisFrame).b("rotate_and_scale", r.similarity);
      }
      if (!r.note.empty()) f.s("note", r.note);
      if (!r.error.empty()) f.s("error", r.error);
      f.raw("timings_ms", J().n("read", r.readMs, 2).n("track", r.trackMs, 2).n("shift", r.shiftMs, 2).n("write", r.writeMs, 2).str());
      frames.push_back(f.str());
      sumRead += r.readMs; sumTrack += r.trackMs; sumShift += r.shiftMs; sumWrite += r.writeMs;
      corrected += r.corrected; written += r.written;
    }
    summary.raw("frames", "[" + [&] { std::string s; for (size_t k = 0; k < frames.size(); ++k) s += (k ? ",\n    " : "\n    ") + frames[k]; return s + "\n  "; }() + "]");
    summary.raw("counts", J().i("targets", long(targets.size())).i("corrected", corrected).i("left_unchanged", passed)
                              .i("written", written).i("failed", failedFrames).i("frames_decoded", cache.decoded).str());
    summary.raw("timings_ms", J().n("decode", cache.decodeMs, 1).n("read_targets_and_context", sumRead, 1).n("track", sumTrack, 1)
                                  .n("shift", sumShift, 1).n("write", sumWrite, 1).str());
    if (!o.exportTracking.empty()) {
      try {
        // The JSON export is the per-frame part of the summary.
        const std::string json = J().s("tool", "fgs_cli").s("version", FGS_VERSION).s("pattern", seq.pattern()).i("width", width).i("height", height)
                                     .raw("params", paramsJson(params)).raw("frames", jarr(frames)).str(2);
        exportTracking(o.exportTracking, results, state.get(), width, height, live ? ls.radius : 2, json, o.overwrite, analysis.get());
        summary.s("tracking_export", canonicalPath(o.exportTracking).string());
      } catch (const std::exception& x) {
        errors.push_back(std::string("tracking export: ") + x.what());
      }
    }
    if (!errors.empty()) exitCode = kExitFailed;
    else if (o.strict && (!warnings.empty() || passed)) exitCode = kExitStrict;
    return finish(errors.empty() ? (warnings.empty() ? "ok" : "ok_with_warnings") : "failed");
  } catch (const UsageError& x) {
    errors.push_back(x.what());
    std::fprintf(stderr, "fgs_cli: %s\n", x.what());
    exitCode = kExitUsage;
    return finish("error");
  } catch (const std::exception& x) {
    errors.push_back(x.what());
    std::fprintf(stderr, "fgs_cli: %s\n", x.what());
    exitCode = kExitFailed;
    return finish("failed");
  }
}
