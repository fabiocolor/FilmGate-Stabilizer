# SceneLock

SceneLock stabilizes a shot on the picture itself. It is for the shots FilmGate
cannot follow: heavy weave over damaged borders, film curl, or a scan with no
usable frame edge or perforation.

It is experimental, and separate from the plugin's own tracking. FilmGate
follows the film: frame edges, frame lines and perforations, never the picture.
Use that first. Reach for SceneLock one shot at a time, when the film's own
references fail.

- [What it does](#what-it-does)
- [What you need](#what-you-need)
- [Stabilize a shot](#stabilize-a-shot)
- [Put the original movement back](#put-the-original-movement-back)
- [Options](#options)
- [The report](#the-report)
- [What was checked](#what-was-checked)
- [Limits](#limits)

## What it does

`scenelock.py` reads the frames of one shot, works out how each frame moved, and
writes two tracking files. The plugin or `fgs_cli` then applies them, resampling
each frame once from the source.

**It keeps the shot's own movement.** Each frame stays, on average, where and how
it sits on the scan: its position, its tilt and the camera's pan. SceneLock takes
out only:

- the shake, which is the fast part of the movement;
- the rotation wobble;
- the warp from film curl, up to 3.2%.

**It can be undone.** Every run also writes a restore file, the exact inverse of
each frame's correction. Apply it to the stabilized frames and the original
movement comes back. You can stabilize a shot, clean it while it is steady, then
restore the movement.

`--mode locked` holds the scene completely still instead, removing the camera
move as well. Use it for a shot filmed from a fixed position.

## What you need

- Python 3.9 or later with NumPy and OpenCV: `pip install -r requirements.txt`.
- The frames of **one shot** as PNG or TIFF files, 8-bit or 16-bit, in one
  folder. Do not run it across a cut.
- The same frames as DPX or OpenEXR for `fgs_cli`, or the clip in an OFX host.
  They must have the same size and the same frame numbers as the PNG or TIFF
  files: the corrections are in pixels and are matched by frame number.

SceneLock holds the whole shot in memory. Expect a quarter of an hour or more
for a hundred frames at around 1 K.

FFmpeg can make the PNG copies from a DPX sequence, keeping the numbers:

```sh
ffmpeg -start_number 1001 -i /scans/shot/shot.%07d.dpx -start_number 1001 /work/shot_png/shot.%07d.png
```

## Stabilize a shot

```sh
# 1. Measure. Writes shot.ofx.txt and shot.restore.ofx.txt.
python3 scenelock.py --input-dir /work/shot_png --output /work/shot.ofx.txt --report /work/shot.json

# 2. Apply it to the scan.
fgs_cli /scans/shot -o /renders/shot_steady --analysis /work/shot.ofx.txt --matching frame_numbers
```

In an OFX host, choose `shot.ofx.txt` under **Tracking File (Optional)** and set
**Find Tracking Frame** to **Use Frame Numbers**. Set **Tracking Frame Offset** to
the file's frame number minus the timeline's frame number.

The output keeps the source's size. Nothing is cropped or zoomed.

## Put the original movement back

Apply the restore file to the stabilized frames:

```sh
fgs_cli /renders/shot_steady -o /renders/shot_restored --analysis /work/shot.restore.ofx.txt --matching frame_numbers
```

The restore is exact only if the stabilized frames still have the source's size
and position. Do not crop, zoom or reframe them in between. The picture passes
through two resamples, one each way.

## Options

Most shots need none.

| Option | What it does | Default |
|---|---|---|
| `--mode follow` or `locked` | Keep the shot's movement, or hold the scene still. | `follow` |
| `--sigma-x`, `--sigma-y` | How many frames the kept sideways and vertical movement is smoothed over. Larger values remove slower movement. | 10, 14 |
| `--sigma-rotation` | The same for the frame's tilt. | 14 |
| `--ref-frame N` | The anchor frame, counted from 0. Choose a clean one. | the middle frame |
| `--no-curl-unwarp` | Shift and rotation only: leave the warp alone. | off |
| `--level-horizon` | Level a far shore or tree line. Locked mode only. | off |
| `--template-from N` | Build the first template from frame N on, to keep a destroyed stretch at the head out of it. | 0 |
| `--restore FILE` | Where to write the restore file. | next to `--output` |
| `--glob PATTERN` | Which files to read. | `*.png` |

**The anchor frame is the one setting worth checking.** On a shot with damaged
frames, the default middle frame gave a different framing from a hand-picked
clean frame.

**Picture area.** SceneLock masks the borders, perforations and neighbouring
frames out of its matching. This never changes the correction, only what it is
measured on.

- `--aperture-mode full` (default): the picture fills the frame.
- `--aperture-mode filmstrip`: an overscan with frame lines and perforations.
  Give `--pitch` (frame pitch in pixels), `--aperture-w` and `--aperture-h`. If
  the frame lines are not found, add `--line-columns`, `--top-line-search`,
  `--left-side-search`, `--right-side-search` and `--side-width`.
- `--aperture-mode box`: a fixed rectangle, `--aperture-box x0,y0,x1,y1`.

`python3 scenelock.py --help` lists everything.

## The report

`--report` writes a JSON file with the settings, the statistics of each stage,
the map of every frame and, under `removed`, what was taken out of each frame:

| Field | Meaning |
|---|---|
| `shift_x_px`, `shift_y_px` | Shake removed, in pixels |
| `rotation_deg` | Rotation removed, in degrees |
| `warp_pct` | Warp removed, as a percentage of the frame size |

`given_back_x_y_px_rotation_deg` lists the movement that was kept.

## What was checked

Two shots so far, of different kinds. Neither has a ground truth, so these are
measurements on scenery that does not move in the scene.

| | Shot with heavy damage and a slow pan | Fast pan, another print |
|---|---|---|
| Frames, size | 129, 1184 × 856 | 120, 1280 × 960 |
| Settings | Anchor frame and picture area set by hand | Defaults |
| Pan across the shot | −329 px (source −331 px) | 7.7 px a frame (source 7.3) |
| Shake removed, at most | 36 px sideways, 21 px vertically | 13 px |
| Rotation removed, at most | 1.0° | 0.19° |
| Sideways jitter between frames, median | not measured this way | 0.81 → 0.14 px |
| Vertical jitter between frames, median | not measured this way | 1.24 → 0.12 px |
| Restore against the source | within 0.002 px | within 0.001 px |

On the first shot, the locked mode was compared with a stabilization made by
hand for that shot and approved by eye: the corrections matched on every frame.

Both shots were applied and restored with `fgs_cli`. The plugin reads the same
files with the same code: the [parity check](CLI_PARITY.md) renders a version-4
file through the plugin binary and through `fgs_cli` and gets identical frames.
Replay inside an editing application has not been checked yet.

## Limits

- **Two shots are not many.** It has not been run at 2 K or larger, on a shot
  with little movement, or on a shot where most of the picture moves. Check the
  result by eye, and [tell us](FEEDBACK.md) what you find.
- **It follows the picture.** A large moving subject, a zoom or a change of
  focus can mislead it. The frame-edge tracking in the plugin cannot be misled
  this way, which is why it stays the default.
- **One shot at a time,** all frames in memory.
- **PNG or TIFF in.** It does not read DPX, OpenEXR or movie files.
- **It is a separate tool.** There is no SceneLock setting in the plugin yet;
  the plugin applies the tracking files it writes.
