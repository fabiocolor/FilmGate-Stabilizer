# Changelog

Longer notes for each release are in [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md).

## Unreleased

Added
- `fgs_cli`, a headless command line: runs the plugin's live tracking and
  windowed-sinc shift on DPX and OpenEXR sequences or single frames without an
  OFX host. Every plugin control is a flag with the plugin's name, default and
  range; neighbouring frames give temporal context while only the target frames
  are written; output never goes into the input folder or over existing files;
  a JSON summary, `--dry-run`, `--analyze-only` and tracking export (CSV, JSON,
  or a tracking file the plugin applies with **Use Frame Numbers**).
  See [docs/CLI.md](docs/CLI.md).
- Parity check against the plugin binary (`ofx/tests/cli_parity.py` with
  `fgs_parity_host`) and contract checks (`ofx/tests/cli_contract.py`), run on
  real film-scan frames; results in [docs/CLI_PARITY.md](docs/CLI_PARITY.md).

## 1.4.0

Added
- Live gate-weave measurement directly inside the OFX plugin: follows exposed
  frame edges by default, or sprocket holes when **Track** is set to
  **Perforations**. No external tracking file is required.
- Continuity checks against neighbouring frames (rejects single-edge misreads,
  keeps real slips at splices) and **Fill Gaps** bridging across splices or
  black frames.
- Read-only **Status** line in DaVinci Resolve (Edit, Color and Fusion pages)
  showing what the plugin is following or why it leaves a clip unchanged.
- Square-root luma edge detection so linear-light hosts (such as Natron) find
  frame edges the same way as gamma/log hosts.
- Packed 8-bit and 16-bit image buffer support for DustBuster+ 15 on Windows.
- Simplified main controls with **Edges**, **Advanced** and **Tracking File
  (Optional)** groups closed by default.

Fixed
- **Linux Resolve plugin scan:** cleaned up static destructors at library
  unload so DaVinci Resolve's `OFXLoader` no longer crashes on exit and lists
  FilmGate Stabilizer under **Open FX → Filters → FabioColor**.
- **Windows accented paths:** converted UTF-8 tracking-file paths to UTF-16
  before opening so folders like *Películas* work.
- **Resolve Status flicker/persistence:** Status resets on project load and
  ignores timeline thumbnails (< 480 px wide) and cancelled renders.

Compatibility
- Saved projects from 1.3 and existing tracking files continue to load and
  render identically.

## 1.3.0

Added
- Native installers for macOS (universal Apple Silicon + Intel `.pkg`), Windows
  x64 (`.exe`) and Linux x86-64 (`.tar.gz` with `install.sh`).
- GPU resampling on Apple Metal and NVIDIA CUDA, matching the CPU renderer.
- Direct `.mov`, `.mp4` and `.mxf` input in the command-line analyzer.
- Mixed per-edge border tones, exterior-mark tracking (perforations, printed
  frame lines, film margins), mark continuity, auto strength, per-shot
  references, recentring, picture fallback and experimental rotate-and-scale
  similarity.
- Native editable Nuke and Fusion curves, plus a long-sinc Fuse for Fusion.
