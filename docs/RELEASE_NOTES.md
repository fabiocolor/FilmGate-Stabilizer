# Release notes

## 1.4.0 (in preparation)

- **The plugin measures the weave itself.** Add it to a clip and it finds the
  frame edges, or the perforations, and holds them still. No analyzer run, no
  setup file and no tracking file.
- **Few controls up front:** Track (Frame Edges or Perforations), Perforation
  Side, Correct, Search Range and Reference Frame. The edge switches and the
  rarely needed settings (Strength, Fill Gaps, Fill Exposed Edges, Resampling
  Lobes) are in closed **Edges** and **Advanced** groups.
- **Linear or encoded input.** Frame edges are found the same way whether the
  host passes linear light (Natron, ACES or linear workflows) or the scan's own
  encoding.
- **Robust to misreads.** Each frame is checked against the frames around it.
  Two edges that move together are trusted; a weak edge that jumps away is
  ignored; a clear jump, such as a slip at a splice, is corrected.
- **The command-line analyzer is optional.** A tracking file from it can still be
  chosen under Tracking File (Optional), for batch work and special setups.

## 1.3.0

FilmGate Stabilizer is available for macOS, Windows x64 and Linux x86-64.
Each installer includes the OFX plugin, analyzer and presets. Earlier tracking
files and saved plugin settings still work.

- **Video input.** The analyzer reads `.mov`, `.mp4` and `.mxf` files directly,
  at full 16-bit precision, with no image-sequence export.
- **Mixed border tones.** `border_tone` can differ per edge, for silent prints
  with clear side margins and dark frame lines.
- **Exterior marks.** Track perforations, the printed frame line, the picture's
  printed edges or the film margin instead of the frame edges. Includes:
  - continuity, so frames where marks disagree are solved instead of dropped;
  - `"auto"` strength, which applies nothing when the marks are as noisy as the
    movement;
  - separate horizontal marks;
  - per-shot references and named shots for cut reels;
  - recentring for prints that slip further than the search;
  - picture fallback for frames whose marks cannot be read;
  - experimental rotation and scale from two marks.
- **GPU.** Metal on macOS and CUDA on NVIDIA, with the same results as the CPU
  path.
- **Native curves.** Editable Nuke and Fusion curves, with a long-sinc Fuse for
  Fusion.
