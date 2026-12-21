# Release notes

## 1.5.0

Released on 21 December 2026. [Host compatibility](TESTED.md) lists what was checked and what was not.

Start with the defaults. Check **Status** to see which edges or perforations FilmGate can follow.

- **Track: Automatic** is the new default. It follows the perforations when it can read them, and otherwise the frame edges. When the picture moves up and down against steady perforations, it holds the picture by the frame lines or by its top and bottom edges.
- **Reference: Automatic** starts from the middle of the clip, away from the splices at its ends, and checks that frame against others around it. Changing **Reference Frame** switches to **Choose Frame**.
- **Warns about black bars.** Letterbox or pillarbox bars around the scan skew the detection. Crop them off before the plugin.
- **Super 8.** The black lines above and below the picture are no longer taken for extra perforations.
- **Thin frame lines** can help when other edges are missing. If the scan cuts off too much of the line, FilmGate may correct only one direction.
- **Scanner borders.** A narrow strip of black padding can stay still while the film moves. The tracker now ignores that strip when looking for the moving frame edge.
- **Resolve Fusion.** FilmGate checks where the clip ends so it can measure the last frame without requesting an extra sample beyond the clip.
- **Custom Region** can follow one or two marks, even when part of a box extends past the scan during a shift. Place one box over a corner or use two widely spaced marks and enable **Correct Rotation** to hold a tilted scan level. Both marks can be on the same side of the scan. Choose details fixed to the film, away from moving subjects.
- **Advanced** includes **Frame Line** for scans where only the upper or lower divider is clear.
- **Tilted scans.** Keep both rows of perforations in view. FilmGate measures each side at its own height and follows the same section of the frame line through sideways movement. If a splice hides the holes, Automatic can use two picture edges that tracked the film together.
- **Soft or cropped borders.** Automatic checks several sides of a soft aperture and can follow a moving strip of film only a few pixels wide. Where both sides have a clear outer wall, FilmGate can hold the picture centre through a change in aperture width.
- **Torn perforations.** If a tight scan shows two partial holes, leave both picture edges visible. When the frame lines and the opposite margin are clear, Automatic can check the hole positions against the sides of the picture. If a tear hides a whole hole, try **Frame Edges** or place a **Custom Region** on an undamaged mark.
- **The picture's own edges.** Where a thin frame line has the next frame showing behind it, FilmGate follows the edge of the picture and not the top of the next frame, which moves separately.
- **Cement splices.** A splice can blur the frame lines for several frames. FilmGate now looks for the blurred edge where the neighbouring frames predict it. Picture content is used only to confirm or reject a frame-edge reading.
- **Correct Frame Size** (off by default). On a shrunk or warped print the frame changes height from frame to frame, and a shift can hold only one frame line. Turn this on to also scale each frame vertically, by 2% at most, so both lines stay in place. It needs both frame lines, or the top and bottom frame edges, to be followed.
- **One shot at a time.** A clip that runs across a cut is lined up with one reference frame, which pushes the next shot to the wrong place. Split a reel at its cuts, or use `--clip-range` in `fgs_cli`.
- **Rendering.** FilmGate can reuse measurements across simultaneous renders of the same frames. CPU shifts use smaller working buffers and retain the default 32-lobe filter.

### Batch rendering

The optional [`fgs_cli`](CLI.md) tool applies the live controls to DPX and
OpenEXR sequences. Use `--dry-run` to check the clip range and output plan.
You can also save a track and apply it by frame number in an OFX host.
The `fgs-cli` downloads hold the program for Windows, macOS and Linux.

### SceneLock (experimental)

[SceneLock](SCENELOCK.md) is a separate tool for the shots with no frame edge or
perforation that FilmGate can read. It stabilizes on the picture, keeps the
camera's pan and the frame's own position, and takes out the shake, the
rotation wobble and the warp from film curl. Every run also writes a restore
file: apply it to the stabilized frames to put the original movement back. The
plugin and `fgs_cli` apply both files. It has been checked on two shots so far.

### Feedback

There are now issue forms for a shot that is not steady, for installing and
loading problems, and for suggestions. [Feedback and footage](FEEDBACK.md)
explains what to include and how to send a few seconds of a scan privately.

### Opening a project saved in 1.4

Saved tracking files and nonzero reference frame numbers still work. When
**Reference Frame** was 0, the new **Automatic** setting can change the
framing. To anchor the shot to its first frame, select **Reference → Choose
Frame** and enter the first frame number. Check the edges before rendering.
Updated live tracking can change individual corrections even with the same
reference. Keep a copy of an approved render if you need an exact match.

## 1.4.0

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
