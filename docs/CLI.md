# Headless command line (`fgs_cli`)

`fgs_cli` runs FilmGate Stabilizer without an OFX host. It reads DPX or OpenEXR
film scans, measures gate weave with the plugin's own live tracking (frame edges
or perforations), shifts each frame with the plugin's 32-lobe windowed-sinc
filter, writes the corrected frames to a new folder and prints a JSON summary.
It is meant for batch work and for agents: every plugin control is a flag with
the plugin's name, default and range, failures give a non-zero exit status, and
nothing is ever written next to the source frames.

It is the plugin, not a re-implementation: the tracking and resampling code is
the plugin's own (`ofx/src/fgs_live.h`, `gatelock_core.h`,
`gatelock_similarity.h`). The glue the plugin wraps around it (which frames are
read, how each frame's reading is decided from the frames around it, gap filling,
strength, axes) is repeated in `ofx/src/fgs_headless.h`, and a parity check
renders the same frames through the built plugin binary and compares the files
byte for byte (see [Parity with the plugin](#parity-with-the-plugin)).

- [Build](#build)
- [Quick start](#quick-start)
- [Inputs, targets and context](#inputs-targets-and-context)
- [Plugin controls](#plugin-controls)
- [Output](#output)
- [JSON summary](#json-summary)
- [Tracking data](#tracking-data)
- [Exit status](#exit-status)
- [Parity with the plugin](#parity-with-the-plugin)
- [Limits](#limits)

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

**Context.** As in a host, the plugin reads frames that it does not render: the
reference frame and up to four frames near it (12, 30 and 48 frames away) to find
the edges or perforations, and 6 frames each side of every target (plus
**Fill Gaps** more) to decide each reading. `fgs_cli` reads them from the same
sequence and never writes them. `--clip-range A-B` limits what counts as the clip,
like trimming a clip in a host: frames outside it are never read, and the
reference falls back to the first frame of the range. Missing frame numbers inside
the clip are treated like a frame the host cannot deliver (no reading; gap
filling bridges them) and reported as a warning.

**Reference frame.** `--reference` takes a file frame number. Its default is the
first frame of the clip, which is what the plugin's default (0, "a frame outside
the clip means the first frame") gives in a host. A reference outside the clip
also means the first frame.

## Plugin controls

Flags use the plugin's parameter names (`-` or `_`), and `--set NAME=VALUE` sets
any of them by name. Values outside the plugin's range are refused (exit 2), not
clamped.

| Flag | Plugin control | Values | Default |
|---|---|---|---|
| `--track` | Track | `frame_edges`, `perforations` | `frame_edges` |
| `--perf-side` | Perforation Side | `left`, `right` | `left` |
| `--axes` | Correct | `both`, `horizontal`, `vertical` | `both` |
| `--search` | Search Range (%) | 0.1–15 (% of the frame width) | 2.5 |
| `--reference` | Reference Frame | file frame number | first frame of the clip |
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
| `params` | every plugin control with the value used (plugin names; `reference` is the frame actually used) |
| `derived` | `mode` (`live` or `tracking_file`), search radius in pixels, reference frame, sample frames, context reach |
| `backend`, `threads` | `cpu`, and the threads the shift uses |
| `tracking` | the plugin's **Status** text, whether the clip is usable, each edge found (position, dark or bright surround), the perforation strip, sample frames read, frames measured |
| `frames[]` | per target: `frame`, `input`, `output`, applied `dx`/`dy` (pixels, right and down), `corrected`, `written`, `measured` (raw reading), `decided` (after the neighbour check and gap filling), `filled`, `rejected_as_misread`, `note`, `error`, `timings_ms` (read, track, shift, write) |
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
  resolved_y, filled_x, filled_y, rejected_x, rejected_y, note`;
- `.json`: the per-frame part of the summary with the settings;
- `.ofx.txt`: a version-1 tracking file. Choose it under **Tracking File
  (Optional)** in the plugin with **Find Tracking Frame → Use Frame Numbers** (set
  **Tracking Frame Offset** to file frame minus timeline frame), or pass it back
  to `fgs_cli --analysis FILE --matching frame_numbers`. The shifts are the
  applied ones (strength and axes included), to 9 decimals.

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

**Tolerance.** `fgs_cli` and the plugin's CPU path are bit-identical: same files,
same floats. That was measured against a plugin built from this source and
against the released 1.4.0 Linux binary. Builds by other compilers may differ in
the last bits of the float output on CPUs with AVX2/FMA (not yet measured), and
the plugin's GPU paths (CUDA, Metal) are not bit-identical to its own CPU path.

## Limits

- CPU only. The plugin's CUDA and Metal paths are not used; the CPU shift uses
  all cores.
- DPX: one image element, RGB or RGBA, 8/10/12/16-bit, no RLE; 10-bit must be
  packing 1 or 2 (filled). EXR: single-part scanline, R, G, B and optional A,
  HALF or FLOAT, compression none, rle, zips or zip (PIZ, PXR24, B44 and DWA
  files are refused with a message; convert them first). TIFF, PNG and video are
  not read; use the [analyzer](ANALYZER.md) or convert.
- Frames are processed one after another in frame order (the shift itself uses
  all cores). About 1.2 s per 2K frame on a 2012 quad-core i7, most of it
  decoding, shifting and writing; see CLI_PARITY.md.
- A sequence whose frame size changes part-way makes the tool find the edges
  again from frames of the new size, as the plugin does; this path is not
  covered by the parity check.
