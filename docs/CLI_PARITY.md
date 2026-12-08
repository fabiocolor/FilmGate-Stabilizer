# fgs_cli parity with the plugin

Recorded 2026-12-08 on JIMIN-MM2012 (Ubuntu, Linux 6.8, Intel Core i7-3615QM,
no AVX2), branch `feature/headless-cli`. Re-run with the commands in
[CLI.md](CLI.md#parity-with-the-plugin).

## Method

`ofx/tests/cli_parity.py` runs each case through `fgs_cli`, then renders the same
targets through the plugin binary in `fgs_parity_host` (a minimal OFX host that
loads `FilmGateStabilizer.ofx` with `dlopen`, hands it RGBA float frames on
request, sets the same controls and renders the targets in frame order). Both
outputs are written by the same encoder and compared byte for byte. Each
correction in the CLI summary is compared with the plugin's own log line for
that frame (the plugin logs 3 decimals).

Frames: real film scans, the original-scan half of three examples in
`assets/examples` (16 mm night scene with four frame edges and left
perforations; 35 mm trailer with perforations beside a soundtrack; 16 mm street
scene), cut by `ofx/tests/make_cli_fixtures.sh` into 10-bit and 16-bit DPX
(little-endian, as FFmpeg writes them), half-float ZIP EXR and float uncompressed
EXR, numbered from 86400. They are scaled-down H.264 copies of the scans, so the
pictures are real film (grain, dirt, soft and damaged edges, real weave) at
reduced resolution.

Two plugin binaries were tested against the same `fgs_cli`
(sha256 `c46a8246…3079fe8`):

- **source build**: this branch's `ofx/CMakeLists.txt` with GCC 13, Release
  (sha256 `b69704d4…6ebfc48`; the plugin source is unchanged from 1.4.0);
- **released 1.4.0**: `FilmGateStabilizer-1.4.0-linux-x86_64.tar.gz` from the
  GitHub release (checksum matches `SHA256SUMS.txt`), the glibc 2.28 build
  shipped to users (sha256 `66d84c60…6c0f3a`).

## Result

**Bit-identical.** All 15 cases, 465 target frames: every output file is
byte-identical to the plugin's, against both binaries, including the float
EXR cases (so the floats themselves agree, not only after 10-bit rounding). All
434 live-tracking corrections equal the plugin's logged values.

| Case | Input | fgs_cli arguments | Output | Plugin status | Targets | Identical (source build) | Identical (release 1.4.0) | Corrections checked | dx / dy range (px) |
|---|---|---|---|---|---|---|---|---|---|
| `night-edges-dpx10` | dpx 534x386 RGB 10-bit | `--frames 86410-86440` | dpx 10-bit | Following all 4 edges | 31 | 31 | 31 | 31 | +0.01 to +1.49 / -0.20 to +0.35 |
| `night-perfs-dpx10-all` | dpx 534x386 RGB 10-bit | `--track perforations` | dpx 10-bit | Following left perforations | 120 | 120 | 120 | 120 | -0.50 to +1.52 / -0.08 to +0.04 |
| `muralla-perfs-dpx10` | dpx 530x400 RGB 10-bit | `--track perforations --search 5 --fill-gaps 6 --reference 86430 --frames 86420-86450` | dpx 10-bit | Following left perforations | 31 | 31 | 31 | 31 | -24.82 to +20.02 / -1.16 to +2.50 |
| `muralla-edges-dpx10` | dpx 530x400 RGB 10-bit | `--frames 86400-86430` | dpx 10-bit | Following left+top+bottom edges | 31 | 31 | 31 | 31 | -0.47 to +0.03 / -2.39 to +0.00 |
| `rightedge-edges-options` | dpx 636x230 RGB 10-bit | `--axes horizontal --strength 0.75 --lobes 16 --edge-bottom off --frames 86450-86480` | dpx 10-bit | Following left+right+top edges | 31 | 31 | 31 | 31 | -0.38 to +0.74 / +0.00 to +0.00 |
| `rightedge-perfs-right-missing` | dpx 636x230 RGB 10-bit | `--track perforations --perf-side right --frames 86400-86405` | dpx 10-bit | Following right perforations | 6 | 6 | 6 | 6 | +0.00 to +0.00 / -0.77 to +0.82 |
| `night-edges-exr-half-zip` | exr 534x386 RGB half zip | `(defaults)` | exr half zip | Following all 4 edges | 40 | 40 | 40 | 40 | +0.00 to +1.49 / -0.26 to +0.35 |
| `night-perfs-exr-float-none` | exr 534x386 RGB float none | `--track perforations` | exr float none | Following left perforations | 30 | 30 | 30 | 30 | -0.21 to +1.06 / -0.07 to +0.04 |
| `muralla-edges-dpx16-transparent-border` | dpx 530x400 RGB 16-bit | `--opaque-border off --search 4` | dpx 16-bit | Following left+top+bottom edges | 40 | 40 | 40 | 40 | -0.47 to +0.03 / -2.39 to +1.93 |
| `muralla-perfs-dpx10-to-exr-float` | dpx 530x400 RGB 10-bit | `--track perforations --format exr --exr-pixel-type float --frames 86440-86460` | exr float zip | Following left perforations | 21 | 21 | 21 | 21 | -0.15 to +2.97 / -2.66 to +0.35 |
| `rightedge-exr-half-to-dpx10` | exr 636x230 RGB half zip | `--format dpx --frames 86400-86420` | dpx 10-bit | Following all 4 edges | 21 | 21 | 21 | 21 | -0.35 to +1.59 / -0.33 to +0.19 |
| `night-single-frame-with-context` | dpx 534x386 RGB 10-bit | `--track perforations` | dpx 10-bit | Following left perforations | 1 | 1 | 1 | 1 | +0.03 to +0.03 / -0.06 to -0.06 |
| `night-clip-range-start` | dpx 534x386 RGB 10-bit | `--clip-range 86430-86470 --frames 86430-86440 --fill-gaps 0` | dpx 10-bit | Following all 4 edges | 11 | 11 | 11 | 11 | -0.19 to +0.01 / -0.16 to +0.16 |
| `night-vertical-only-ref-outside` | dpx 534x386 RGB 10-bit | `--axes vertical --reference 0 --frames 86500-86519` | dpx 10-bit | Following all 4 edges | 20 | 20 | 20 | 20 | +0.00 to +0.00 / -0.05 to +0.37 |
| `night-tracking-file-frame-numbers` | dpx 534x386 RGB 10-bit | `--analysis parity_cmake/night-perfs-tracking.ofx.txt --matching frame_numbers --frames 86400-86430` | dpx 10-bit | Using the tracking file | 31 | 31 | 31 | 0 | -0.22 to +1.06 / -0.07 to +0.04 |

The `night-tracking-file-frame-numbers` case applies a tracking file that
`fgs_cli --export-tracking` wrote from live tracking, with **Find Tracking Frame
→ Use Frame Numbers**, in both the CLI and the plugin. Its corrections are not
in the plugin log (the plugin logs only live corrections); the files match.

`muralla-perfs-dpx10` uses a 5% search range on purpose: at that range the
perforation strip's horizontal reading jumps by up to 25 px on this trailer (the
soundtrack lies next to the holes). The plugin does exactly the same; it is
there to cover a hard case, not as a recommended setting. With the default 2.5%
the same clip stays within −0.2 to +3.2 px.

## Tolerance

- Same source, same compiler (GCC here): bit-identical, as measured.
- The released 1.4.0 Linux binary (a different toolchain) was also
  bit-identical on this CPU.
- Not measured here: CPUs with AVX2/FMA. A GCC build compiles the filter loops
  twice (`x86-64-v3` and baseline) and picks one at run time, the same way for
  the plugin and the CLI; a build without that (such as the release toolchain)
  could then differ from a GCC-built CLI in the last bits of the float output. The plugin's CUDA and Metal paths are
  not bit-identical to its CPU path either; `fgs_cli` matches the CPU path.

## Contract checks

`ofx/tests/cli_contract.py` (23 checks, all passed): `--help`, `--list-params`
names every plugin control; the input folder is refused as output however it is
written; out-of-range values, unknown choices and options, and target frames
not on disk exit 2; `--dry-run` writes nothing (not even the folder); a numbered
file writes only that frame and reads its neighbours; existing outputs are
never replaced without `--overwrite`; `--single`; `--analyze-only` with CSV,
JSON and `.ofx.txt` export; the exported `.ofx.txt` applied with
`--matching frame_numbers` gives the same shifts as live tracking; `--strict`
exits 3 when frames are left unchanged; the input folder is untouched.

## Speed

On the same machine (2012 quad-core i7, shared with other jobs), 20 target
frames of a 2048 × 1480 10-bit DPX sequence with perforation tracking took
24 s: 54 frames decoded (targets plus context), shift 0.41 s, write 0.26 s and
decode 0.18 s per frame, tracking 34 ms per frame; 250 MB peak memory.
