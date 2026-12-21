# Headless command line (`fgs_cli`)

`fgs_cli` stabilizes DPX and OpenEXR scans without an OFX host. By default it
looks for perforations and edges, checks the middle of the clip against nearby
frames, then applies the correction with the 32-lobe windowed-sinc filter.
It writes corrected frames to a separate folder and prints a JSON summary.

The command line and the OFX plugin share tracking and resampling code.
The [parity check](#parity-with-the-plugin) runs both render paths on the
same frames and compares the encoded files byte for byte.

- [Download](#download)
- [Build](#build)
- [Quick start](#quick-start)
- [Inputs, targets and context](#inputs-targets-and-context)
- [Plugin controls](#plugin-controls)
- [Output](#output)
- [JSON summary](#json-summary)
- [Tracking data](#tracking-data)
- [Reels, cuts and movie files](#reels-cuts-and-movie-files)
- [Exit status](#exit-status)
- [Parity with the plugin](#parity-with-the-plugin)
- [Limits](#limits)

## Download

Each [release](https://github.com/fabiocolor/FilmGate-Stabilizer/releases) has
the program ready to run, separate from the plugin installers:

| Platform | File |
| --- | --- |
| Windows x64 | `fgs-cli-VERSION-windows-x64.zip` |
| macOS 12 or later, Apple silicon and Intel | `fgs-cli-VERSION-macos-universal.tar.gz` |
| Linux x86-64, glibc 2.28 or later | `fgs-cli-VERSION-linux-x86_64.tar.gz` |

Check the file against `SHA256SUMS.txt` from the same release, unpack it and
run `fgs_cli --version`. Put the folder on your `PATH` to call it from anywhere.
The program is unsigned. If macOS blocks a copy downloaded with a browser, run
`xattr -d com.apple.quarantine fgs_cli`.

## Build

`fgs_cli` is built with the plugin when zlib is available (it is on macOS and
most Linux systems; on Windows use vcpkg's `zlib`):

```sh
cmake -S ofx -B ofx/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build ofx/build/native --config Release --parallel --target fgs_cli
```

The binary is `ofx/build/native/fgs_cli`. It has no other dependency and needs
no GPU, Python or FFmpeg.

## Quick start

```sh
# Check the plan: inputs found, settings, reference and sample frames. Reads headers only.
fgs_cli /scans/reel1 --dry-run

# Stabilize frames 1001-1100 of a DPX sequence; neighbours outside the range are read for context.
fgs_cli /scans/reel1/reel1.%07d.dpx -o /renders/reel1_fgs --frames 1001-1100

# Follow the left perforations, larger search range, keep a log for later.
fgs_cli /scans/reel1 -o /renders/reel1_fgs --track perforations --perf-side left --search 5 --json /renders/reel1_fgs.json

# One frame, with the rest of its sequence used as context; only that frame is written.
fgs_cli /scans/reel1/reel1.0001042.dpx -o /renders/fix_1042

# Measure only, export the corrections, write no frames.
fgs_cli /scans/reel1 --analyze-only --export-tracking /renders/reel1_weave.csv

# EXR in, 16-bit DPX out.
fgs_cli /scans/shot.####.exr -o /renders/shot_dpx --format dpx --dpx-bits 16

# Every control with its default, range and options, as JSON.
fgs_cli --list-params
```

`fgs_cli --help` lists every option. Progress goes to stderr (`--quiet` turns it
off); stdout carries only the JSON summary.

## Inputs, targets and context

`INPUT` can be:

- a **folder** holding one numbered sequence of `.dpx` or `.exr` files (a folder
  with several sequences is refused, with the patterns it found);
- a **pattern**: `name.%07d.dpx` or `name.#######.exr`;
- **one frame file**. A numbered file brings the rest of its sequence along as
  context and only that frame is written. Add `--single` to treat the file as a
  one-frame clip (no context: nothing to compare it with, so only the
  reference-frame geometry applies). A file without a frame number is always a
  single frame.

**Targets** are the frames written: `--frames 1001-1100`, `--frames 1042`, or a
list such as `--frames 1001-1010,1050,1060-1070`. Default: every frame of the clip
(or the one numbered file given).

**Context** comes from the same sequence. Automatic reference selection uses
up to seven sample frames within 48 frames of the middle. A manual reference
uses the selected frame and up to four nearby samples. Measurements can also
use six frames on each side of a target, plus the **Fill Gaps** range.
Only the requested targets are written. Use `--clip-range A-B` to keep the
samples within one shot. Missing frames in the sequence produce a warning.

**Reference** defaults to Automatic. `--reference 1042` switches to Choose
Frame and uses file frame 1042. An explicit zero selects frame zero when it is
available. A number outside the clip selects its first frame. A subsequent
`--reference-mode automatic` clears the manual choice.

## Plugin controls

Flags use the plugin's parameter names (`-` or `_`), and `--set NAME=VALUE` sets
any of them by name. Values outside the plugin's range are refused (exit 2), not
clamped.

| Flag | Plugin control | Values | Default |
|---|---|---|---|
| `--track` | Track | `automatic`, `frame_edges`, `perforations`, `custom_region` | `automatic` |
| `--perf-side` | Perforation Side | `automatic`, `left`, `right` | `automatic` |
| `--correct-rotation` | Correct Rotation | `off`, `on` | `off` |
| `--frame-size` | Correct Frame Size | `off`, `on` | `off` |
| `--frame-line` | Frame Line | `automatic`, `upper`, `lower` | `automatic` |
| `--reference-mode` | Reference | `automatic`, `choose_frame` | `automatic` |
| `--region1-mode` | Region 1 Type | `automatic`, `feature`, `horizontal`, `vertical` | `automatic` |
| `--region2-mode` | Region 2 | `off` or any Region 1 type | `off` |
| `--region1-x`, `--region1-y` | Region 1 centre | 0–100% from the left and top | 50, 92 |
| `--region2-x`, `--region2-y` | Region 2 centre | 0–100% from the left and top | 50, 8 |
| `--region1-size`, `--region2-size` | Region size | 1–25% of image width | 6 |
| `--axes` | Correct | `both`, `horizontal`, `vertical` | `both` |
| `--search` | Search Range (%) | 0.1–15 (% of the frame width) | 2.5 |
| `--reference` | Reference Frame | file frame number | 0 (Automatic until set) |
| `--edge-left`, `--edge-right`, `--edge-top`, `--edge-bottom` | Edges group | `on`, `off` (or `--no-edge-left` …) | `on` |
| `--strength` | Strength | 0–1 | 1 |
| `--fill-gaps` | Fill Gaps (Frames) | 0–12 | 3 |
| `--opaque-border` | Fill Exposed Edges | `on`, `off` | `on` |
| `--lobes` | Resampling Lobes | 2–32 | 32 |
| `--analysis` | Tracking File | path to a `FilmGateStabilizer.ofx.txt` | none (live tracking) |
| `--matching` | Find Tracking Frame | `image`, `frame_numbers` | `image` |
| `--offset` | Tracking Frame Offset | integer | 0 |

Choices also accept the plugin's labels (`--track "Frame Edges"`) and indices.
With `--analysis`, the tracking file replaces live tracking exactly as in the
plugin, including **Match by Image** (which needs a version-2 file from the
analyzer, see [ANALYZER.md](ANALYZER.md)) and rotate-and-scale files.

## Output

- `-o DIR` is created if needed. It may not be the input folder (however it is
  written: `..`, symlinks and relative paths are resolved). Each output keeps its
  input's file name (and frame number); `--format` changes only the extension.
- Existing files in `DIR` are never replaced unless `--overwrite` is given, and
  an input file is never replaced. The check covers every target before any
  frame is processed. Each frame is written to a temporary name and renamed, so
  an interrupted run leaves no partial frame under a final name.
- Give `--json` and `--export-tracking` distinct paths outside the input
  folder. These reports follow the same overwrite rules as the rendered frames.
  Dry runs only print the plan to standard output.
- **DPX** is written back with the input's own header (byte order, bit depth,
  packing, timecode, film and user data are kept); only the image data changes.
  Values are clamped to 0–1 and rounded to the nearest code, as the plugin does
  in packed-buffer hosts. A DPX made from an EXR gets a fresh big-endian 10-bit
  (or `--dpx-bits 16`) RGB header.
- **EXR** keeps every header attribute of the input except the channel list,
  compression and line order. `--exr-pixel-type` (`same`, `half`, `float`) and
  `--exr-compression` (`same`, `none`, `zips`, `zip`) choose the encoding; inputs
  in other compressions are written as `zip`.
- RGB stays RGB; RGBA keeps its alpha, which the shift treats as the plugin does
  (an opaque alpha stays opaque and marks uncovered edges with **Fill Exposed
  Edges** off).
- `--dry-run` reads only the first target's header, checks everything else and
  writes nothing, not even the output folder. `--analyze-only` measures and
  writes no frames.

## JSON summary

stdout carries one JSON object (`--compact` for one line); `--json FILE` writes
the same object to a file as well. It is printed on failure too. Fields:

| Field | Content |
|---|---|
| `tool`, `version`, `schema`, `command` | `fgs_cli`, plugin version, summary schema (1), the argument list |
| `status` | `ok`, `ok_with_warnings`, `dry_run`, `failed` or `error` (bad arguments or inputs) |
| `exit_code` | the process exit status |
| `input` | path, `pattern`, folder, format, first/last frame on disk, count, missing numbers, width, height, channels, bit depth, EXR compression |
| `clip` | clip range used for context and the targets' first and last frame |
| `output` | folder, format, bit depth or EXR pixel type and compression, whether frames are written |
| `params` | requested controls, including `reference_mode` and the raw `reference` setting |
| `derived` | `mode` (`live` or `tracking_file`), search radius in pixels, initial reference frame, sample frames, context reach |
| `backend`, `threads` | `cpu`, and the threads the shift uses |
| `tracking` | tracking status, selected source, reliable axes, visible black bars, `reference_frame_used`, each edge found (position, dark or bright surround), the perforation strip, sample frames read, frames measured |
| `frames[]` | per target: `frame`, `input`, `output`, applied `dx`/`dy` (pixels, right and down), `rotation_radians`, `scale_y` (Correct Frame Size: source rows per output row, 1 when unchanged), `corrected`, `written`, `measured` (raw reading), `decided` (after the neighbour check and gap filling), `filled`, `rejected_as_misread`, `note`, `error`, `timings_ms` (read, track, shift, write) |
| `counts` | targets, corrected, left unchanged, written, failed, frames decoded |
| `timings_ms`, `total_ms` | decode, tracking, shift and write totals; wall time |
| `warnings[]`, `errors[]` | plain-language messages (the plugin's own warning texts where it has one) |
| `tracking_export` | path of `--export-tracking`, when used |

A frame the plugin would leave unchanged (no edge or perforation found, a frame
size that differs, no tracking-file match) is written unchanged, as the plugin
renders it, with `corrected: false` and a `note`; `--strict` turns that into exit
status 3.

## Tracking data

`--export-tracking FILE` writes the targets' corrections; the extension chooses
the format:

- `.csv`: `frame, dx, dy, corrected, measured_x, measured_y, resolved_x,
  resolved_y, filled_x, filled_y, rejected_x, rejected_y, rotation_radians, note`;
- `.json`: the per-frame part of the summary with the settings;
- `.ofx.txt` uses version 1 for translations, version 3 for a rotation or
  similarity transform, or version 4 when it replays a version-4 file (an
  affine map per frame, as [SceneLock](SCENELOCK.md) writes). The vertical
  scale of **Correct Frame Size** is not exported yet. Choose it under **Tracking File
  (Optional)** in the plugin with **Find Tracking Frame → Use Frame Numbers** (set
  **Tracking Frame Offset** to file frame minus timeline frame), or pass it back
  to `fgs_cli --analysis FILE --matching frame_numbers`. The shifts are the
  applied ones, including the chosen strength and axes.

## Reels, cuts and movie files

**One shot at a time.** Every frame is lined up with one reference frame. Across
a cut, the next shot can sit somewhere else on the film and would be pushed to
the first shot's position. Give each shot its own run with `--clip-range` and
`--frames`:

```sh
fgs_cli /scans/reel1 -o /renders/reel1_fgs --clip-range 1001-1240 --frames 1001-1240
fgs_cli /scans/reel1 -o /renders/reel1_fgs --clip-range 1241-1622 --frames 1241-1622
```

`fgs_cli` does not find the cuts itself.

**Movie files.** `fgs_cli` reads DPX and OpenEXR only. Convert a ProRes or other
movie file to DPX first, at full size. FFmpeg does it without scaling:

```sh
ffmpeg -i reel1.mov -start_number 1001 /scans/reel1/reel1.%07d.dpx
```

Check the bit depth and colour of the first frame against the movie before a
long run.

**A report for an issue.** `--analyze-only` with `--json` and `--export-tracking`
measures a shot and writes no frames. The two files hold numbers only and are
what to attach to a report: see [Feedback and footage](FEEDBACK.md).

## Exit status

| Code | Meaning |
|---|---|
| 0 | done (warnings, if any, are in the summary) |
| 1 | failed: a frame could not be read or written, a tracking file could not be loaded |
| 2 | bad arguments or inputs: unknown option, value out of range, output in the input folder, outputs that already exist, target frames not on disk, unsupported file |
| 3 | `--strict` and a warning was raised or a frame was left unchanged |

## Parity with the plugin

`ofx/tests/cli_parity.py` runs each case through `fgs_cli`, then through
`fgs_parity_host`, a minimal OFX host that loads the plugin binary
(`FilmGateStabilizer.ofx`) as an application does, gives it the same decoded
frames on request (RGBA float, as Resolve hands them), sets the same controls and
renders the same targets in order. Both outputs are written with the same
encoder and compared byte for byte; each correction in the summary is compared
with the plugin's own log line for that frame (3 decimals). The frames are real
film scans: the original-scan half of the 16 mm and 35 mm examples in
`assets/examples` (`ofx/tests/make_cli_fixtures.sh` cuts them into DPX and EXR
sequences).

```sh
sh ofx/tests/make_cli_fixtures.sh /tmp/fgs_fixtures
python3 ofx/tests/cli_parity.py --build ofx/build/native --fixtures /tmp/fgs_fixtures --work /tmp/fgs_parity --report /tmp/fgs_parity/results.json
python3 ofx/tests/cli_contract.py --cli ofx/build/native/fgs_cli --sequence /tmp/fgs_fixtures/night/dpx10 --work /tmp/fgs_contract
```

Results are recorded in [CLI_PARITY.md](CLI_PARITY.md).

Use a new or empty work folder for each run. CTest also checks a sequence with
known rotation, including playback of the exported file. GPU output and builds
made with different compilers can differ slightly from the CPU results.

## Limits

- CPU only. The plugin's CUDA and Metal paths are not used; the CPU shift uses
  all cores.
- DPX: one image element, RGB or RGBA, 8/10/12/16-bit, no RLE; 10-bit must be
  packing 1 or 2 (filled). EXR: single-part scanline, R, G, B and optional A,
  HALF or FLOAT, compression none, rle, zips or zip (PIZ, PXR24, B44 and DWA
  files are refused with a message; convert them first). TIFF, PNG and video are
  not read; use the [analyzer](ANALYZER.md) or convert.
- Frames are processed in frame order. The CPU shift uses multiple cores.
- A sequence whose frame size changes part-way makes the tool find the edges
  again from frames of the new size, as the plugin does; this path is not
  covered by the parity check.
