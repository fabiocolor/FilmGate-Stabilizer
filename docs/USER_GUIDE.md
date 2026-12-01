# User guide

- [How it works](#how-it-works)
- [Adding the plugin](#adding-the-plugin)
- [Controls](#controls)
- [When the result is not steady](#when-the-result-is-not-steady)
- [Messages](#messages)
- [Speed](#speed)
- [Plugin log](#plugin-log)

## How it works

Gate weave is the movement of the whole film strip in the gate. Everything on
the strip moves together: the picture, the frame line and the perforations.
FilmGate Stabilizer follows part of the film itself, not the picture content,
and moves each frame back to where it sat on the reference frame.

When the plugin starts on a clip, it looks at the reference frame and a few
frames near it:

- **Frame Edges.** On each side it finds the edge of the exposed frame: the
  transition from the picture to the dark or clear border around it. An edge has
  to be straight and in the same place on the other frames. Picture details
  move from frame to frame, so they are not taken for an edge. The border of the
  digital image is never used.
- **Perforations.** It finds the strip of sprocket holes on the chosen side: the
  columns whose pattern of holes repeats on every frame. A soundtrack or a plain
  margin does not repeat, so it is not used.

Then, on every frame, it measures the same edges or holes and works out how far
the film has moved. It also checks each frame against the frames around it:

- When two opposite edges move together, the film moved, and the frame is
  corrected.
- When the two edges disagree, the one that agrees with the frames around is
  used.
- When only one edge is readable and it jumps away from the frames around while
  looking weaker than on the reference frame, it is a misread and is ignored. A
  clear edge that jumps is a real slip, for example at a splice, and is
  corrected.
- A frame that cannot be read, such as a splice or a black frame, takes its
  position from the frames around it (**Fill Gaps**).

The correction is a horizontal and vertical shift with a 32-lobe windowed-sinc
filter, which keeps grain and fine detail. The plugin never zooms, crops or
rotates.

## Adding the plugin

Add **FilmGate Stabilizer** (group **FabioColor**) to the clip.

- **DaVinci Resolve:** Effects → OpenFX → FabioColor, on the Edit, Color or
  Fusion page.
- In Nuke or Natron, press Tab in the node graph, search for **FilmGate Stabilizer** and connect it after the footage reader.
- In DustBuster+, choose **FabioColor → FilmGate Stabilizer** in the filter menu. If the effect is missing, enable it in the [OFX settings](TESTED.md#dustbuster-15-for-windows).

Put it on the full-resolution source, before any resize, crop, retime, dissolve
or optical flow. In Resolve, set the timeline resolution to the scan's size where
you can. On the Edit and Color pages Resolve gives the plugin the clip already
fitted to the timeline, so a scan with another shape arrives with black bars
around it, and a smaller timeline means less detail to measure. In Fusion, if you add optical flow after the plugin, turn on
**Clamp Edges** on TimeStretcher. The scan must show some part of the film
outside the picture, such as a frame edge, frame line or perforation. If the scan has been cropped inside the picture on every side, use the overscanned source.

## Controls

The main controls are the only ones most scans need. The **Edges** and **Advanced** groups are closed by default.

**Status** (DaVinci Resolve only). What the plugin is following on this clip, for
example *Following all 4 edges* or *Following left perforations*, or why it
leaves the clip as it is, for example *No frame edge found*. It updates after a
frame is shown. Resolve does not display plugin messages anywhere else, so look
here first when nothing seems to change.

**Track.** **Frame Edges** (default) follows the edges of the exposed frame.
**Perforations** follows the sprocket holes. Use it when the picture runs into
the border, in dark scenes, or when the perforations are clearer than the frame
edges.

**Perforation Side.** Left or right, in Perforations mode.

**Correct.** Horizontal and vertical (default), or one direction only. Use one
direction when the film does not weave in the other: there is then nothing to
gain from correcting it, only measurement noise to add.

**Search Range (%).** How far an edge may move from its place on the reference
frame, as a percentage of the frame width. The default, 2.5%, is about 50 pixels
on a 2K scan. Raise it for prints that jump a lot, such as the Ellis Island
example (5%). A very large range lets the plugin consider more of the picture,
so raise it only as far as needed.

**Reference Frame.** The frame whose position is kept. Every other frame is lined
up with it. A frame number outside the clip means the first frame. Choose a frame
where the edges are clearly visible and the framing is the one you want.

### Edges group

**Left, Right, Top, Bottom Edge.** Which frame edges to use in Frame Edges mode.
An edge the plugin cannot find is skipped by itself. Turn an edge off if it is
not a real frame edge, for example a door frame or a horizon close to the
border.

### Advanced group

**Strength.** How much of the measured movement is removed, from 0 to 1. It can
be animated.

**Fill Gaps (Frames).** When a frame cannot be measured, its position is taken
from the frames up to this many frames away. 0 leaves such frames as they are.

**Fill Exposed Edges.** Keeps opaque scans opaque where the shift uncovers an
edge. This stops Resolve's Color page from showing uncorrected pixels in that
thin border. Turn it off if you want transparent edges. Existing alpha is moved
with the picture.

**Resampling Lobes.** Length of the windowed-sinc filter, from 2 to 32. The
default, 32, keeps the most detail.

### Tracking File (Optional)

Leave it empty. It is for a tracking file written by
the [command-line analyzer](ANALYZER.md); when one is chosen, it replaces the
plugin's own measurement. Resolve shows this as a text box without a Browse
button: paste the full path of the file. **Find Tracking Frame → Match by Image** needs at least two
readable gate edges; for footage with only one, choose **Use Frame Numbers**.

## When the result is not steady

| What you see | What to change |
|---|---|
| Dark scene, the picture blends into the border | Track: Perforations |
| The film jumps further than the plugin follows | Raise Search Range |
| Small extra movement in a direction that did not weave | Correct: the other direction only |
| The frame follows something in the picture | Turn off the edge next to it (Edges group), or use Perforations |
| The framing is not the one you want | Choose another Reference Frame |
| Nothing changes at all (Resolve) | Read **Status** at the top of the controls |
| Status names edges, but the picture still weaves (Resolve) | The clip may be fitted into a timeline of another shape, and the plugin is following Resolve's black bars. Match the timeline to the scan, turn off those edges, or use Perforations |
| A scan that was already steady moves very slightly | Measurement has a floor of about a tenth of a pixel. Lower **Strength**, correct one direction only, or leave such scans without the plugin |

## Messages

Resolve shows these in **Status**. Nuke and Natron show them on the node.

- **No frame edge found.** Turn on more edges, choose another reference frame,
  or track the perforations. The clip passes through unchanged.
- **No left (right, top, bottom) frame edge found; the other edges are used.**
  The clip is still corrected with the remaining edges. In Resolve, Status shows
  the edges in use, for example *Following right edge*.
- **No perforations found on the left (right) side.** Choose the other side, or
  track the frame edges.
- **Tracking file not found.** Check the path. Folder names with accents and
  spaces work.
- **Interlaced: deinterlace first.** The host sent separate fields. Deinterlace
  before the plugin. Resolve sends whole frames, so its interlaced clips work as
  they are.

## Speed

The first frame takes longer: the plugin reads the reference frame and a few
frames near it to find the edges. After that, each frame reads only the thin
strips around the edges or holes, plus the frames next to it for the checks
described above; measurements are kept, so normal playback reads each frame
once. The picture is moved on the GPU (Metal on macOS, CUDA on NVIDIA) or on the
CPU.

Without Metal or an NVIDIA GPU, the shift runs on the CPU. On a 16-core computer
that takes about 35 ms per frame at 2K and about a third of a second at 4K, so 4K
does not play in real time. Use Resolve's render cache or proxies while you work,
or lower **Resampling Lobes**. With proxies the plugin measures the smaller
picture, so the preview can differ slightly from the full-resolution render.

## Plugin log

The plugin writes a log with the edges it found, the correction of each frame,
any frames it treated as misreads or filled in, and the GPU path used:

- macOS and Linux: `$TMPDIR/film-gate-stabilizer-ofx.log` (or `/tmp/` when
  `TMPDIR` is not set)
- Windows: `%TEMP%\film-gate-stabilizer-ofx.log`

Set `FGS_OFX_LOG` to another path, or to `off`. `FGS_OFX_TIMING=1` adds timings.
Please attach the log to issue reports.
