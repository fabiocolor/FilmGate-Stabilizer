# Release notes

## 1.4.0 (in preparation)

Add FilmGate to an overscanned clip and play it. The plugin now measures the weave from the frame edges. For a dark shot with visible sprocket holes, switch **Track** to **Perforations**. Increase **Search Range** for large jumps.

The main panel shows the tracking mode, perforation side, direction, search range and reference frame. Individual edges and resampling controls are in the **Edges** and **Advanced** groups.

This version also handles linear-light input and the 8-bit and 16-bit image buffers used by DustBuster+. Saved projects can still use their existing tracking files.

In DaVinci Resolve a **Status** line at the top of the controls says what the plugin follows on the clip, or why it leaves the clip unchanged. Resolve does not show plugin messages anywhere else.

Fixed in this version:

- **Linux:** Resolve did not list the plugin. Its plugin scan crashed after unloading FilmGate (1.3.0 had the same fault).
- **Windows:** a tracking file in a folder whose name has accented letters, such as *Películas*, could not be opened.

[Before and after](EXAMPLES.md) · [Host compatibility](TESTED.md)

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
