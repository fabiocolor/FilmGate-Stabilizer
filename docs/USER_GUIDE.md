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

When the plugin starts on a clip, it looks at the middle of the clip and a few
frames around it (or at the Reference Frame you choose, and frames near it):

- **Frame Edges.** On each side it finds the edge of the exposed frame: the
  transition from the picture to the dark or clear border around it. An edge has
  to be straight and in the same place on the other frames. Picture details
  move from frame to frame, so they are not taken for an edge. The border of the
  digital image is never used.
- **Perforations.** It finds the strip of sprocket holes on the chosen side: the
  columns whose pattern of holes repeats on every frame. A soundtrack or a plain
  margin does not repeat, so it is not used.
- **Frame lines.** On perforated film, Automatic also looks for the frame lines:
  the thin dark or light bands between frames, running straight across the
  film. Two of them count only when they sit one or a few perforations apart,
  on either side of the picture, and turn up again where the holes put them on
  the other frames. In some prints the picture was printed out of step with the
  holes, so it moves up and down against them. The frame lines move with the
  picture, so Automatic can hold the picture by them vertically. On a dark
  frame where the lines disappear, it uses the holes and the distance from
  the holes to the lines on nearby frames. For sideways movement it usually
  follows the holes. If a row of holes meets the picture edge and both move
  with the opposite edge, that opposite edge can give a cleaner reading.

The reference frame should be an ordinary frame. If it is a splice, a leader
frame or a torn frame (the other frames near it agree with each other but all
sit well away from it, or its holes look unlike theirs), the plugin measures
against an ordinary frame next to it instead, and the picture is held where the
ordinary frames sit.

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

The default correction shifts the frame horizontally and vertically with a
32-lobe windowed-sinc filter. FilmGate leaves the scan uncropped. Turn on
**Correct Rotation** to correct small changes in angle as well.

## Adding the plugin

**First, check for black bars.** Work on the full scan frame, square or
landscape, with no letterbox or pillarbox. Bars added around the scan skew the
detection: the plugin can take the edge of a bar, which never moves, for the
edge of the film. Crop the bars off before the plugin, or export the scan again
without them. Hiding them after the plugin doesn't help. Crop only
the added bars: the dark border, the frame lines and the perforations are part
of the film and must stay. The plugin shows **Black bars detected** when it sees
bars on opposite sides of the image.

Then add **FilmGate Stabilizer** (group **FabioColor**) to the clip.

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
outside the picture: the frame edge, the frame line or the perforations. A thin
sliver on one side is enough. Don't use the plugin on a transfer cropped to the
picture, including one inside letterbox or pillarbox bars added digitally; use
the overscanned source. Straight lines in the picture (a door frame, a window, a
horizon) can otherwise pass for frame edges, and the plugin would follow the
camera instead of the film.

## Controls

The main controls are the only ones most scans need. The **Edges**, **Custom Region** and **Advanced** groups are closed by default.

**Status** (DaVinci Resolve only). What the plugin is following on this clip, for
example *Following all 4 edges* or *Following left perforations*, or why it
leaves the clip as it is, for example *No frame edge found*. It updates after a
frame is shown. Resolve does not display plugin messages anywhere else, so look
here first when nothing seems to change. *Black bars detected: crop them* comes
before any other message.

**Track.** **Automatic** (default) follows the perforations when it finds a
clear row of holes on either side, and otherwise the frame edges. On perforated
film it holds the picture vertically by the frame lines when it finds them. If
there are none and the picture frame moves up and down against steady
perforations near the reference, it follows the top and bottom of the picture
instead, and says so. When a hole and the adjacent picture edge are hard
to tell apart, Automatic checks the opposite picture edge as well.
**Frame Edges** follows the exposed frame. **Perforations** follows the
sprocket holes. Use it when the picture runs
into the border, in dark scenes, or when you want the film strip itself held
still even where the picture frame moves inside it. **Custom Region** follows
1 or 2 user-placed regions on any visible film border, aperture corner or
perforation (open the **Custom Region** group to place them).

**Perforation Side.** Left, right or Automatic (default), which picks the side
whose holes read consistently. When both sides carry matching perforations,
Automatic measures each row at its own height. Keep both rows visible on
tilted scans. With **Track** set to **Automatic**, FilmGate can also use the
two sides of the picture to bridge a missing row if both sides agree and
have moved with the perforations.

**Correct.** Horizontal and vertical (default), or one direction only. Use one
direction when the film does not weave in the other: there is then nothing to
gain from correcting it, only measurement noise to add.

**Correct Rotation.** Off (default) or On. Removes small gate rock/tilt using
matching perforation rows, frame edges, or two custom regions.

**Correct Frame Size.** Off (default) or On. On a shrunk or warped print the
height of the frame changes from frame to frame, by a few pixels on a 2K scan. A
shift can then hold only one frame line: the other one moves. Turn this on to
also scale each frame vertically, so both frame lines, or the top and bottom
frame edges, stay in place. It needs both of them to be followed, changes the
height by 2% at most, and keeps the picture's size on average. The scale is
applied in the same resample as the shift. Leave it off when one line is enough:
it resamples the picture slightly.

**Search Range (%).** How far an edge may move from its place on the reference
frame, as a percentage of the frame width. The default, 2.5%, is about 50 pixels
on a 2K scan. Raise it for prints that jump a lot, such as the Ellis Island
example (5%). A very large range lets the plugin consider more of the picture,
so raise it only as far as needed.

**Reference.** **Automatic** (default) works from the middle of the clip. Splices
are usually at the ends, and a splice makes the film harder to find. It also
tries several frames around the middle, and sets one aside when it disagrees
with the rest, as at a splice in the middle of a shot. The picture is held
where the frame it settles on sits. **Choose Frame** uses the Reference Frame.

**Reference Frame.** The frame whose position is kept. Every other frame is lined
up with it. Changing it sets Reference to Choose Frame. Pick a clean frame away
from splices, with clearly visible edges and the framing you want: the middle of
the shot is usually best. A frame number outside the clip means the first frame.

Use the plugin on one shot at a time. If the clip is a whole reel, or Fusion
gives the plugin the whole media file, the middle may be in another shot: choose
a frame in the middle of yours.

**Projects saved in 1.4.** FilmGate uses an existing nonzero reference
frame number. If the number was 0, **Automatic** selects a reference near
the middle. To use frame 0 again, select **Choose Frame** and set
**Reference Frame** to 0. Compare a few frames with your approved render,
especially around splices. The live tracker has changed since 1.4.

### Edges group

**Left, Right, Top, Bottom Edge.** Which frame edges to use in Frame Edges mode.
An edge the plugin cannot find is skipped by itself. Turn an edge off if it is
not a real frame edge, for example a door frame or a horizon close to the
border.

### Custom Region group

Used when **Track** is set to **Custom Region**.

**Region 1 X / Y / Size (%) and Type.** Places a tracking box on any visible
film border, aperture corner, or perforation (0 = left/top, 100 = right/bottom).
**Automatic** detects whether the region sits on a 2-D corner/hole or a 1-D
horizontal/vertical edge; any axis not covered by a 1-D region automatically
falls back to frame edges.

**Region 2 (Off / Automatic / Type) and X / Y / Size (%).** Optional second
tracking region. Placing Region 1 and Region 2 on opposite borders (for example
top and bottom) holds their midpoint even across aperture-height changes, and
enables 2-point rotation when **Correct Rotation** is On.

If a region touches the edge of the scan, FilmGate uses the part that
remains visible as the film moves. Place the box around a distinct feature.
If the feature itself leaves the scan, choose another one or add a second
region on the opposite side.

For a locked-off shot with a splice across the top, try **2D Feature**
on a stationary corner clear of the splice. Check a different corner as
you play the shot to judge the result. For a pan, choose a mark on the
film itself so the camera movement stays in the picture.

### Advanced group

**Frame Line.** On perforated film, chooses whether to follow **Automatic (Both)**
frame dividers, **Upper Only**, or **Lower Only**. Use Upper Only or Lower Only
when a cement splice or tear hits one divider.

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
the [command-line analyzer](ANALYZER.md), by `fgs_cli` or by
[SceneLock](SCENELOCK.md); when one is chosen, it replaces the
plugin's own measurement. In Resolve, paste the full path into **Tracking
File**. Some versions also show a **Browse** button.
**Find Tracking Frame → Match by Image** needs at least two
readable gate edges; for footage with only one, choose **Use Frame Numbers**.

## When the result is not steady

| What you see | What to change |
|---|---|
| Dark scene, the picture blends into the border | Track: Perforations |
| The film jumps further than the plugin follows | Raise Search Range |
| Small extra movement in a direction that did not weave | Correct: the other direction only |
| The frame follows something in the picture | Turn off the edge next to it (Edges group), or use Perforations |
| The framing is not the one you want | Choose another Reference Frame |
| Black letterbox or pillarbox bars around the scan | Crop the bars off before the plugin; keep the film's own border |
| The scan shows no film border, only the picture (or the picture inside black bars) | Nothing to lock onto: don't use the plugin on this clip |
| Nothing changes at all (Resolve) | Read **Status** at the top of the controls |
| Status names edges, but the picture still weaves (Resolve) | Match the timeline to the scan. Disable any edge that belongs to the picture or use Perforations if the holes are visible |
| One frame line holds still while the other moves | The frame height varies along the print. Turn on **Correct Frame Size** |
| The clip runs across a cut and the second shot is pushed to one side | Use the plugin on one shot at a time |
| Heavy weave and no border FilmGate can read | Try [SceneLock](SCENELOCK.md) on that shot |
| A scan that was already steady moves very slightly | Measurement has a floor of about a tenth of a pixel. Lower **Strength**, correct one direction only, or leave such scans without the plugin |

## Messages

Resolve shows a short form of these in **Status**. Nuke and Natron show them on the node.

- **Black bars detected.** The image has letterbox or pillarbox bars. Crop them
  off before the plugin, but keep the film's own edges, frame lines and
  perforations. Until then the result may be wrong. This message comes before
  any other.
- **No frame edge found.** Turn on more edges, choose another reference frame,
  or track the perforations. The clip passes through unchanged.
- **No left (right, top, bottom) frame edge found; the other edges are used.**
  The clip is still corrected with the remaining edges. In Resolve, Status shows
  the edges in use, for example *Following right edge*.
- **No perforations found (on the left or right side).** Choose the other side, or
  track the frame edges.
- **No frame edge clear enough to follow for sideways (vertical) movement, so
  it is left as it is.** The only "edge" on that axis fades or disappears on
  frames near the reference, which usually means it is a line in the picture.
  If the film does move in that direction, try Track: Perforations or another
  Reference Frame. If the scan shows no film border at all, the plugin cannot
  help with it.
- **The picture frame moves relative to the perforations (vertical), so that
  direction follows the frame lines (or the frame edges).** Near the reference
  frame, the picture moved up and down against the holes, so Automatic holds
  the picture in that direction. To hold the perforations instead, set Track to
  Perforations.
- **The picture frame moves relative to the perforations; the perforations are
  held.** FilmGate has a more dependable reading from the holes. A soundtrack
  or a line in the picture can look like a frame edge. To hold the picture
  frame instead, set **Track** to **Frame Edges**.
- **Tracking file not found.** Check the path. Folder names with accents and
  spaces work.
- **Interlaced: deinterlace first.** The host sent separate fields. Deinterlace
  before the plugin. Resolve sends whole frames, so its interlaced clips work as
  they are.

## Speed

The first frame can take longer while FilmGate finds the gate in a few
sample frames. It then measures strips along the edges or perforations and
checks nearby frames when a reading is uncertain. Changing the tracking
settings, moving the reference or changing the input can repeat that setup.

FilmGate can use Metal on macOS or CUDA when the host supplies NVIDIA image
buffers. Other hosts use the CPU. A large scan, a wide search or frequent gaps
can make playback slower. For a smoother preview, use the host’s render cache
or reduce **Resampling Lobes**. Restore **32** for the final render. When using
proxies, check the full-resolution image before export. A thin edge or a small
perforation can disappear in the proxy.

## Plugin log

The plugin writes a log with the edges it found, the correction of each frame,
any frames it treated as misreads or filled in, and the GPU path used:

- macOS and Linux: `$TMPDIR/film-gate-stabilizer-ofx.log` (or `/tmp/` when
  `TMPDIR` is not set)
- Windows: `%TEMP%\film-gate-stabilizer-ofx.log`

Set `FGS_OFX_LOG` to another path, or to `off`. `FGS_OFX_TIMING=1` adds timings.
Please attach the log to issue reports. [Feedback and footage](FEEDBACK.md)
explains what else helps and how to send frames.
