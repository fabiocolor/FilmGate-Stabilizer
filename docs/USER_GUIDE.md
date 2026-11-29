# User guide

- [How it works](#how-it-works)
- [Analyzer setup](#analyzer-setup)
- [Running the analyzer](#running-the-analyzer)
- [Choosing a setup](#choosing-a-setup)
- [Settings](#settings)
- [Reading review.txt](#reading-reviewtxt)
- [Using the plugin](#using-the-plugin)
- [Native curves for Nuke and Fusion](#native-curves-for-nuke-and-fusion)
- [Plugin log](#plugin-log)

## How it works

Gate weave is the movement of the whole film strip in the gate. Everything
printed on the strip moves together: the picture, the frame line and the
perforations. FilmGate Stabilizer measures one of those physical features on
every frame, works out how far the frame has moved from a reference frame, and
moves the picture back by that amount.

You choose what to measure:

- **Frame edges.** The border between the picture and the dark (or clear)
  surround. This is the default mode.
- **Exterior marks.** Small rectangles you place on the film outside the
  picture: perforations, the printed frame line, the picture's printed edge or
  the corner of the frame. Use this when the frame edges are hard to read, for
  example in dark scenes.

When a measurement fails, the analyzer can leave the frame alone or fill the gap from neighbouring frames. The picture fallback needs nearby frames with measured film marks. It cannot establish a reference for an entire shot that has none. Check any gaps in `review.txt`.

## Analyzer setup

Install Python 3.9 or later. For video, install FFmpeg and check that both `ffmpeg -version` and `ffprobe -version` work in your terminal. Run the commands below in a writable working folder with your clip and a copy of the preset you want to use.

**macOS and Linux** (Terminal)

```sh
# macOS
analyzer="/Library/OFX/Plugins/FilmGateStabilizer.ofx.bundle/Contents/Resources/Analyzer"

# On Linux, use this path instead:
# analyzer="/usr/OFX/Plugins/FilmGateStabilizer.ofx.bundle/Contents/Resources/Analyzer"

python3 -m venv .venv
.venv/bin/python -m pip install -r "$analyzer/requirements.txt"
.venv/bin/python "$analyzer/film_gate_stabilizer.py" --input clip.mov --config my-scan.json --output analysis
```

**Windows** (64-bit PowerShell)

```powershell
$analyzer = Join-Path $env:CommonProgramFiles 'OFX\Plugins\FilmGateStabilizer.ofx.bundle\Contents\Resources\Analyzer'
py -3 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r "$analyzer\requirements.txt"
.\.venv\Scripts\python.exe "$analyzer\film_gate_stabilizer.py" --input clip.mov --config my-scan.json --output analysis
```

The presets are in the analyzer's `presets` folder. Copy one to your working folder as `my-scan.json` and adjust its coordinates before running the last command. The virtual environment and dependency installation are needed only once.

## Running the analyzer

```sh
python3 film_gate_stabilizer.py --input INPUT --config CONFIG.json --output NEW_FOLDER
```

| Option | Meaning |
|---|---|
| `--input` | A video file (`.mov`, `.mp4`, `.mxf`) or a quoted image-sequence pattern (`'scan.*.dpx'`, PNG, TIFF, EXR). Use the full-resolution scan. |
| `--config` | Your JSON configuration. |
| `--output` | A new folder. It is never overwritten. |
| `--reference` | Index of the reference frame, counted from 0. Default: the first analysed frame. Pick a frame where the film sits in the middle of its movement. |
| `--start`, `--length` | Video only: analyse part of the file. |
| `--jobs` | Image sequences: number of parallel processes. Results are identical. |
| `--first`, `--fusion-first` | First frame number used in the Nuke and Fusion curves. |
| `--no-hash` | Skip the checksum of each source file. Faster. |

The output folder contains:

| File | Use |
|---|---|
| `FilmGateStabilizer.ofx.txt` | Tracking data for the plugin. |
| `review.txt` | Frames that need a look. |
| `analysis.json` | Every measurement, per frame. |
| `FilmGateStabilizer.nk`, `FilmGateStabilizer_transform.nk` | Editable curves for Nuke. |
| `FilmGateStabilizer.setting` | Editable curves for Fusion. |

Coordinates in the configuration are full-resolution source pixels, with the
origin at the top left. Open a frame in any image viewer that shows pixel
positions to read them.

## Choosing a setup

Start with the case that matches your scan. Each line links to a
[preset](../presets/README.md) you can copy and adjust.

| What you can see in the scan | Setup |
|---|---|
| Clean frame edges against a dark or clear surround | Frame edges ([aperture-edges-16mm](../presets/aperture-edges-16mm.json)) |
| Perforations | Exterior marks on the perforations ([perforations-xy-16mm](../presets/perforations-xy-16mm.json)). This works however dark the picture is ([perforations-dark-scene](../presets/perforations-dark-scene.json)). |
| Perforations that vary from hole to hole (worn 8 mm) | Marks on the perforations, vertical only ([perforations-y-regular-8mm](../presets/perforations-y-regular-8mm.json)) |
| No perforations, but a printed frame line | Marks on the frame line for vertical movement ([printed-frame-line-y](../presets/printed-frame-line-y.json)) |
| Frame line plus the picture's printed side edges | Frame line for vertical, separate marks on the side edges for horizontal ([frame-line-y-picture-edge-x](../presets/frame-line-y-picture-edge-x.json)) |
| A cut reel or trailer printed at different positions per shot | Add a per-shot reference ([cut-reel-per-shot-reference](../presets/cut-reel-per-shot-reference.json)) |
| A print that slips more than the search distance | Recentring and named shots ([slipping-print-full-reel](../presets/slipping-print-full-reel.json)) |
| Silent print with clear side margins and dark frame lines | Mixed border tone and the perforation strip ([silent-35mm-print-perforation-strip](../presets/silent-35mm-print-perforation-strip.json)) |
| Very little weave, or you are not sure the marks are reliable | `"exterior_mark_gain": "auto"` ([low-weave-auto-strength](../presets/low-weave-auto-strength.json)) |

Some rules that always apply:

- Never place a mark on the scanner's own black mask. It does not move with the
  film.
- Each mark and its whole search area must stay on the film margin on every
  frame. Make `gate_box` cover the area the picture occupies throughout the
  clip, so marks stay outside it.
- When the picture moves relative to the perforations (common on duplicated
  prints), track the frame line instead. It is the edge the audience sees.
- Check the result at playback speed. Use something the analyzer did not
  measure, such as an untracked perforation or the opposite frame line, to judge
  it.

## Settings

Older setting names from earlier versions are still accepted.

### Frame-edge mode

| Setting | Default | What it does |
|---|---|---|
| `gate_box` | required | `[left, top, right, bottom]` of the frame, in pixels. |
| `border_tone` | `"dark"` | Colour of the surround: `"dark"`, `"bright"`, `["bright", "dark"]` (horizontal edges, vertical edges) or a map such as `{"left": "bright", "right": "bright", "top": "dark", "bottom": "dark"}`. |
| `tracked_edges` | all four | Which edges to measure: any of `"left"`, `"right"`, `"top"`, `"bottom"`. |
| `stabilize_axes` | `"xy"` | `"xy"`, `"x"` or `"y"`. |
| `search_range` | `16` | How far, in pixels, to search around each edge. A number or `[x, y]`. |
| `slip_recovery_range` | `0` | A wider search for large slips at splices. Only used when opposite edges agree. |
| `max_correction` | `24` | Largest allowed correction in pixels. Frames beyond it are left uncorrected. |
| `edge_fallback` | `"strict"` | `"strict"` needs every selected edge. `"use_visible_edges"` solves each axis from the edges that can be read. |
| `allow_single_axis` | `false` | Correct one axis when only that axis can be read. |
| `grain_averaging` | `1` | Average this many neighbouring lines along each edge. Use 8–16 for heavy grain. |
| `refinement_window` | `0` | Coarse-to-fine search window in pixels. Makes wide searches safer. |
| `soft_edge_window` | `0` | Measure the halfway point of soft edges (8–16). For blurred prints or exposure changes. |
| `edge_profile_match` | `0` | Match each line against the reference edge profile (10–24). For soft or grainy scans. |
| `min_visible_edge` | `0` | Minimum share of an edge that must be readable (for example `0.3`), so a dark subject touching one edge does not discard it. |
| `per_shot_gate_size` | `false` | Find cuts and measure the frame size of each shot. Improves single-edge solves. |
| `per_shot_gate_size_spread` | `0` | With `per_shot_gate_size`: how far a frame's size may differ from its shot's before it is treated as single-edge. |
| `bridge_gaps` | `0` | Fill unreadable runs of up to this many frames inside a shot (2–3 is typical). |
| `ignore_regions` | `[]` | Rectangles `[x0, y0, x1, y1]` to ignore: scratches, splices, scanner marks. |
| `sprocket_strip`, `sprocket_pitch` | `[]`, `0` | A vertical perforation strip used when the top and bottom edges are hidden, and the perforation pitch in pixels. |
| `shot_sprocket_registration` | `false` | With `per_shot_gate_size`: register vertical movement to the perforations and frame lines. Each shot keeps its own median framing. The strip must contain two full pitches after leaving `max_correction` at each end. |

### Exterior-mark mode

Set `"tracked_edges": []` and list the marks.

| Setting | Default | What it does |
|---|---|---|
| `film_margin_patches` | `[]` | Two or more rectangles `[x0, y0, x1, y1]` on the film outside the picture. |
| `sprocket_search` | `[48, 96]` | How far each mark is searched, horizontally and vertically, in pixels. |
| `sprocket_tolerance` | `2` | Largest disagreement between marks, in pixels. |
| `exterior_mark_continuity` | `true` | When a mark fails, solve the frame from the other marks or from neighbouring frames instead of leaving it uncorrected. |
| `exterior_mark_gap`, `exterior_mark_fade` | `48`, `8` | Longest unreadable run that is filled in, and how many frames the correction fades out beyond it. `0`, `0` leaves those frames uncorrected. |
| `exterior_mark_gain` | `1` | Strength of the correction from `0` to `1`, or `"auto"`. `"auto"` compares the film's movement with the marks' own measurement noise and applies only the part that rises above the noise. If the marks are about as noisy as the movement, it applies nothing. |
| `exterior_mark_min_snr` | `1.5` | With `"auto"`: the movement-to-noise ratio below which nothing is applied. |
| `exterior_mark_patches_x`, `exterior_mark_search_x` | `[]`, as `sprocket_search` | A second set of marks used only for horizontal movement, for example on the picture's printed side edges. The main marks then give vertical movement only (`"stabilize_axes": "y"`). |
| `exterior_mark_shot_reference` | `false` | Find cuts and keep each shot at its own median position. For cut reels and trailers. |
| `exterior_mark_shots` | `[]` | Shot start frames (from 0), each a number or `[start, reference]`. |
| `exterior_mark_recentre` | `false` | Measure failed marks again with the search moved to where neighbouring frames predict. For prints that slip further than the search. |
| `exterior_mark_picture_fallback` | `false` | Place frames whose marks could not be read by matching the picture to the nearest measured frames, only when those matches agree. |
| `exterior_mark_similarity` | `false` | Experimental: also correct rotation and uniform scale from two marks. Needs the Metal or CPU renderer. |

`review.txt` reports the movement-to-noise ratio for every run of exterior
marks. When it is below 2, it suggests `"auto"`. On worn 8 mm the holes
themselves vary, which makes the marks look noisy; there, keep the strength at 1
or set a fixed value and check by eye.

## Reading review.txt

`review.txt` lists:

- **Bypassed frames.** Left uncorrected. If the film slipped on such a frame it
  will look like a jump.
- **Frames solved from one edge, filled in, held or corrected on one axis.**
  Usually fine, but look at them.
- **Cuts** found by the analyzer.
- For exterior marks: frames solved from the remaining marks or from
  neighbours, and the movement-to-noise ratio.

Always watch the result at playback speed.

## Using the plugin

Add **FilmGate Stabilizer** (group **FabioColor**) to the clip and select the
tracking file.

**Where to place it.** On the full-resolution source, before any resize, crop,
retime, dissolve or optical flow. A dissolved or blended frame has no single
source frame, so the plugin passes it through unchanged with a warning. In
Fusion, if you add optical flow after the plugin, turn on **Clamp Edges** on
TimeStretcher.

**Find Tracking Frame.**

- **Match by Image** recognises each frame from its edges and a few picture
  samples. Trimmed clips and page changes stay in sync. In Resolve, set
  **Playback → Timeline Proxy Resolution** to **Full** and turn off
  **Performance Mode**, so the plugin sees the original pixels.
- **Use Frame Numbers** maps tracking frame = timeline frame + offset. It is
  required for exterior-mark analyses. If the analysis starts at frame 1 and the
  first timeline frame is 1, the offset is 0; if the timeline starts at 0, it
  is 1.

**Borders.** **Fill Exposed Edges** (on by default) keeps opaque scans opaque
where the shift uncovers an edge. This stops Resolve's Color page from showing
uncorrected pixels in that thin border. Turn it off if you want transparent
edges. Existing alpha is moved with the picture.

**Nuke.** Crops and full-resolution retimes work. Half-size proxies pass
through unchanged; analyse at the resolution you will render.

## Native curves for Nuke and Fusion

The analyzer also writes the correction as keyframed curves, if you would
rather use native nodes:

- **Nuke:** run [`hosts/import_film_gate_stabilizer_nuke.py`](../hosts/import_film_gate_stabilizer_nuke.py)
  in the Script Editor and pick `FilmGateStabilizer.nk`.
- **Fusion:** copy [`hosts/FilmGateStabilizerShift.fuse`](../hosts/FilmGateStabilizerShift.fuse)
  to Fusion's Fuses folder and restart Resolve. Then run
  [`hosts/Import_FilmGateStabilizer.lua`](../hosts/Import_FilmGateStabilizer.lua)
  from Workspace → Scripts → Comp and pick `FilmGateStabilizer.setting`.
  Without the Fuse, the importer uses a standard Transform, which softens grain
  slightly.

Fuses folder: `~/Library/Application Support/Blackmagic Design/DaVinci Resolve/Fusion/Fuses/`
(macOS), `%APPDATA%\Blackmagic Design\DaVinci Resolve\Support\Fusion\Fuses\`
(Windows), `~/.local/share/DaVinciResolve/Fusion/Fuses/` (Linux).

## Plugin log

The plugin writes a log with the loaded tracking file, the GPU path used and any
frames it left uncorrected:

- macOS and Linux: `$TMPDIR/film-gate-stabilizer-ofx.log` (or `/tmp/` when
  `TMPDIR` is not set)
- Windows: `%TEMP%\film-gate-stabilizer-ofx.log`

Set `FGS_OFX_LOG` to another path, or to `off`. `FGS_OFX_TIMING=1` adds
timings.
