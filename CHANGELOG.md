# Changelog

Longer notes for each release are in [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md).

## 1.5.0

Added
- **Track: Automatic**, the new default: perforations when they can be read,
  otherwise frame edges, with frame lines holding the picture vertically.
- **Reference: Automatic**, the new default: starts from the middle of the clip
  and checks it against the frames around it.
- Warning for letterbox and pillarbox bars.
- **Custom Region** tracking, **Correct Rotation** and **Frame Line**.
- **Perforation Side: Automatic**, which uses both rows when they match.
- **Correct Frame Size**, off by default: also scales each frame vertically so
  both frame lines hold still on a shrunk or warped print.
- [SceneLock](docs/SCENELOCK.md) (experimental), a separate tool for shots with
  no border FilmGate can read. It stabilizes on the picture, keeps the camera
  move and writes a restore file that puts the original movement back.
- Tracking file version 4, which holds an affine map for each frame.
- [Feedback and footage](docs/FEEDBACK.md): issue forms and a guide to
  reporting a shot and sharing frames privately.
- [`fgs_cli`](docs/CLI.md) for batch stabilization of DPX and OpenEXR frames.
  It supports the live controls, tracking files, dry runs, analysis without
  rendering, JSON summaries and export of shifts and rotation. The `fgs-cli`
  downloads hold the program for Windows, macOS and Linux.
- [Command-line tests](docs/CLI_PARITY.md) compare output with CPU renders
  from the compiled plugin and check that inputs and existing files are safe.

Fixed
- The analyzer closes the video decoder when a read stops early. A long
  error report from FFmpeg can no longer block the next frame.
- Thin black scanner borders could hold the tracker still while the film moved.
- A cement splice that blurs the frame lines for several frames made the picture
  jump. FilmGate now looks for the blurred edge where the neighbouring frames
  predict it, and holds a frame by its middle when its top and bottom edges
  disagree slightly.
- Beside a thin frame line with the next frame showing behind it, FilmGate
  could follow the top of the next frame. It now follows the picture's own edge.
- Resolve Fusion could skip the last frame or try to read past the end of a clip.
- Frame lines on Super 8 are no longer taken for extra perforations.
- A false reading of partly cut-off perforations or frame lines is rejected.
- A large vertical slip could cause a sideways jump. When both rows of
  perforations agree on the new position, FilmGate uses it on both axes.
- On tilted film, sideways weave could look like a vertical jump. FilmGate
  now measures each row at its own height and follows the same section of
  the frame line as the film moves.
- If a splice hides a row, Automatic can recover the horizontal position
  from two picture edges that have moved with the perforations.
- A sharp tear in a partly visible perforation could pull the picture
  sideways. Automatic also checks the picture edges when the margins
  and frame lines are clear.
- Picture detail beside a sharp frame line could move the measured
  line by a pixel even when the film was still.
- Soft edges remain measurable near either end of the search range.
- A soft aperture can be tracked against a uniform surround when several
  moving edges confirm its position.
- Dark margins on both sides can hold the picture centre when the aperture
  changes width. A faint noise peak no longer makes a moving edge look fixed.
- A custom region at a corner can track movement toward the edge of the scan.
- With two custom regions on the same side of a scan, correcting rotation
  could also move the picture sideways or vertically.
- The plugin builds with GCC 16.

Performance
- Concurrent renders can share reference measurements for identical input
  frames. The CPU renderer uses less temporary memory for subpixel shifts.
- The CPU and GPU renderers skip unnecessary filter passes for shifts
  along a single axis.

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
