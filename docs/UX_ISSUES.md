# User-experience issues

Problems found by using the plugin the way a new user would, what was done about
each one, and how the fix was checked. Newest first.

| # | What a user sees | Affects | State |
|---|---|---|---|
| 1 | FilmGate is missing from Resolve's effects list | Resolve on Linux | Fixed and verified |
| 2 | The effect does nothing and says nothing | Resolve, all pages | Fixed: **Status** line |
| 3 | A tracking file in a folder with accented letters "cannot be found" | Windows | Fixed |
| 4 | Status shows text from an earlier session or flips while scrubbing | Resolve | Fixed |
| 5 | A clip whose shape differs from the timeline is not corrected | Resolve Edit and Color pages | Documented |
| 6 | Tracking file path entry varies by page | Resolve | Documented |
| 7 | An already steady scan moves very slightly | All hosts | Documented |
| 8 | Proxy playback looks slightly different from the render | Resolve | Documented |
| 9 | 4K does not play in real time | Computers without Metal or an NVIDIA GPU | Documented |
| 10 | Interlaced material | Hosts that send separate fields | Documented |
| 11 | A tracking file with Match by Image leaves frames uncorrected | Footage with one readable edge | Documented |
| 12 | A whole reel in one clip: later shots are pushed sideways or left uncorrected | All hosts, `fgs_cli` | Documented |
| 13 | A movie file cannot be given to `fgs_cli` | `fgs_cli` | Documented |
| 14 | One frame line holds still and the other moves | Shrunk or warped prints | Fixed: **Correct Frame Size** |
| 15 | The picture jumps at a cement splice | All hosts | Improved, some frames remain |
| 16 | A flash fogs the border and the picture jolts | All hosts | Open |
| 17 | Dark shots are left unchanged | All hosts | Documented |
| 18 | Heavy weave over damaged borders: nothing to follow | All hosts | New tool: SceneLock |

## 1. FilmGate is missing from Resolve's list on Linux

Resolve scans plugins in a separate helper that loads each plugin, unloads it and
exits. The Linux release build left its cleanup registered after unloading, so
the helper crashed on exit and Resolve skipped the plugin. Version 1.3.0 had the
same fault.

**Fix:** the plugin runs its cleanup when it is unloaded.
**Checked:** `ofx/tests/unload_test.c` loads, unloads and exits; the first 1.4.0
Linux build crashes there and this build exits normally. The full test matrix
passes with the release toolchain. Verified inside DaVinci Resolve Studio 21.2
on Ubuntu 24.04: `OFXLoader` exited 0 on three consecutive runs, FilmGate
appeared under **Open FX → Filters → FabioColor**, Status updated across frame
edges and perforations, and the 24-frame 2368 × 1712 night export reduced right
picture-edge movement from 4.77 to 0.63 pixels (matching Windows Resolve).

## 2. The effect does nothing and says nothing

When FilmGate cannot follow a clip it leaves it unchanged and explains why. Nuke
and Natron show that message on the node; Resolve shows plugin messages nowhere.
A user only saw an unchanged picture.

**Fix:** a read-only **Status** line at the top of the controls in Resolve, for
example *Following all 4 edges*, *Following left perforations* or *No frame edge
found*. It fits the Inspector's default width.
**Checked:** in Resolve 21.1.2 on Windows on the Edit, Color and Fusion pages,
including after saving and reopening the project and in a Quick Export.

## 3. Accented folder names (Windows)

Resolve passes file paths as UTF-8. The plugin opened them with the Windows
system code page, so `C:\...\Películas de prueba\FilmGateStabilizer.ofx.txt`
was reported missing.

**Fix:** paths are converted to UTF-16 before opening on Windows.
**Checked:** in Resolve on Windows, the first 1.4.0 build reported the file
missing and this build loaded it.

## 4. Stale or flickering Status

Resolve saves the Status text with the project, and its 312 × 176 timeline
thumbnails also run through the plugin.

**Fix:** Status starts from *Shown after a frame is rendered* on every load, only
renders at least 480 pixels wide update it, and it changes only when what the
plugin follows changes, never per frame.

## 5. Clips of another shape than the timeline

Resolve fits the scan to the timeline before FilmGate sees it on the Edit and
Color pages. A different aspect ratio can add fixed black bars around the film.
In 1.5, **Status** warns when it detects bars on opposite sides. Match the
timeline to the scan or remove the digital padding before applying FilmGate.
Keep the film's own borders and perforations visible.

## 6. Tracking file path in Resolve

The available file controls vary by page and version. Resolve Studio 21.2.1.7
shows a **Browse** button in Fusion. You can also paste the full file path into
**Tracking File**.

## 7. Steady scans

On a perfectly steady synthetic scan, frame-edge tracking measured up to about
0.13 pixel of movement per frame. The user guide suggests a lower Strength, one
direction only, or no plugin for scans that are already steady.

## 8. Proxies

With proxies or a smaller timeline the plugin measures a smaller picture. On a
synthetic scan measured at half size, the correction was off by up to about half
a full-size pixel, against about a tenth of a pixel at full size. The final
render uses the full-size picture.

## 9. CPU speed

Some 4K scans play below the timeline frame rate. FilmGate 1.5 filters narrow
strips of the image and limits CPU workers across simultaneous renders.
The [user guide](USER_GUIDE.md#speed) explains how to cache a preview.

## 10. Interlaced material

Resolve sends interlaced clips as whole frames, and a 1080i ProRes clip worked.
A host that sends separate fields gets the message *Interlaced: deinterlace
first* and the frame is not rendered.

## 11. Tracking file with Match by Image

Match by Image identifies a frame from at least two readable gate edges. On the
steam-whistle footage only the right edge is readable, so frames were left
uncorrected and Status showed *Tracking file: no match here*. Use **Find Tracking
Frame → Use Frame Numbers** for such footage, or leave the tracking file empty.

## Reports from outside footage

Issues 12 to 18 come from the first scans sent by someone outside the project:
four reels, 38 shots, run shot by shot and reviewed by eye. They are the reason
for the [feedback guide](FEEDBACK.md).

## 12. A whole reel in one clip

FilmGate lines every frame up with one reference frame. On a reel with ten
shots, the reference came from one shot. Another shot was printed about 45
pixels to the side, so FilmGate moved it over, and its bright frames were left
uncorrected. Run shot by shot, the same shot was corrected on every frame.

**Documented:** use the plugin on one shot at a time; in `fgs_cli`, give each
shot its own `--clip-range`. Neither finds the cuts for you. Whether `fgs_cli`
should detect cuts itself is open: tell us if you need it.

## 13. Movie files and `fgs_cli`

The reels arrived as movie files. `fgs_cli` reads DPX and OpenEXR only,
so each reel had to be converted first.

**Documented:** the [command-line guide](CLI.md#reels-cuts-and-movie-files) gives
the FFmpeg command. Reading movie files directly is open.

## 14. One frame line holds, the other moves

On two reels the height between the top and bottom frame lines changed by up to
5 pixels from frame to frame in the scan itself, while the width held. A shift
cannot hold both lines. FilmGate held the top one and the bottom one moved more
than before.

**Fix:** **Correct Frame Size**, off by default, also scales each frame
vertically so both lines stay in place.
**Checked:** in `fgs_cli` and in the plugin through the parity host, which
produce identical frames. Judged by eye on one shot.

## 15. Cement splices

A shot opened on a cement splice that blurred the frame lines for seven frames.
FilmGate rejected those readings and the picture jumped.

**Improved:** a blurred frame edge is looked for again where the neighbouring
frames predict it, and a frame whose top and bottom edges disagree slightly is
held by its middle. The shot is steadier, but several frames near the splice
still move. The frame is also warped there, which no shift can undo:
**Correct Frame Size** helps.

## 16. Flashes

A light flash fogged the dark border beside one picture edge for two frames.
The edge reading slid about 6 pixels and the picture jolted.

**Open.** Every rule tried so far either missed the flash or made another scan
worse, so none was kept. Reports with other examples would help.

## 17. Dark shots

Three dark shots show no frame edge that can be told from the border. FilmGate
leaves them unchanged and says so.

**Documented:** this is the intended behaviour. FilmGate does not guess from the
picture.

## 18. Heavy weave over damaged borders

Some shots have no film reference worth following at all.

**New tool:** [SceneLock](SCENELOCK.md) stabilizes such a shot on the picture,
keeps the camera move and can be undone. It is experimental and separate from
the plugin's own tracking.

## Edge cases that behaved correctly

Checked with the contract test host (`ofx/tests/make_live_edge_cases.py`, 31 cases
on the default live tracking, plus the 83-case matrix): clips of 1, 2 and 3 frames;
reverse playback; random scrubbing; all frames rendered at once on threads;
repeated renders; a host that provides only the frames the plugin asks for;
frame numbers from 86400 and from −8; frame sizes from 96 × 72 to 2048 × 858,
including odd sizes; packed 8-bit and 16-bit images; half-transparent alpha;
bottom-up buffers with padding; Search Range at 0.1% and 15%; Fill Gaps 0 and 12;
a weave of 1.7% of the frame width; a picture-only crop (left unchanged with a
message).
