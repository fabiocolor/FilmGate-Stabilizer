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
| 6 | No Browse button for the tracking file | Resolve | Documented |
| 7 | An already steady scan moves very slightly | All hosts | Documented |
| 8 | Proxy playback looks slightly different from the render | Resolve | Documented |
| 9 | 4K does not play in real time | Computers without Metal or an NVIDIA GPU | Documented |
| 10 | Interlaced material | Hosts that send separate fields | Documented |
| 11 | A tracking file with Match by Image leaves frames uncorrected | Footage with one readable edge | Documented |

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

On the Edit and Color pages Resolve gives the plugin the clip already fitted to
the timeline. A picture-only crop in a 1440 × 1080 timeline arrived with black
bars, and the plugin followed those bars, which never move. Where the scan has
real frame edges, the plugin takes the edges nearest the picture, so the bars
only win when nothing else is visible.

**Advice in the user guide:** set the timeline to the scan's size, check Status,
turn off edges that are not the film's, or use Perforations.

## 6. Tracking file path in Resolve

Resolve shows the file parameter as a text box without a Browse button. The user
guide says to paste the full path.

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

The CPU shift takes about 35 ms per frame at 2K and about 330 ms at 4K on 16 cores.
The user guide suggests the render cache, proxies or fewer resampling lobes.

## 10. Interlaced material

Resolve sends interlaced clips as whole frames, and a 1080i ProRes clip worked.
A host that sends separate fields gets the message *Interlaced: deinterlace
first* and the frame is not rendered.

## 11. Tracking file with Match by Image

Match by Image identifies a frame from at least two readable gate edges. On the
steam-whistle footage only the right edge is readable, so frames were left
uncorrected and Status showed *Tracking file: no match here*. Use **Find Tracking
Frame → Use Frame Numbers** for such footage, or leave the tracking file empty.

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
