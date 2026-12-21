# Feedback and footage

FilmGate is tested on the scans we have. Yours are different: another scanner,
another gauge, another kind of damage. A report about a shot that FilmGate does
not hold is the most useful thing you can send, and so is a note that it worked
on material we have not tried.

- [Where to write](#where-to-write)
- [What to include](#what-to-include)
- [Measurements without pictures](#measurements-without-pictures)
- [Sending footage](#sending-footage)
- [What happens to your report](#what-happens-to-your-report)

## Where to write

Open an [issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues/new/choose)
and pick the form that fits:

- **A shot is not steady**: FilmGate leaves a shot unchanged, corrects it badly
  or makes it worse.
- **Installing, loading or crashing**: the installer, a host that does not list
  the plugin, a failed render, an error from the command line.
- **Suggestion or comment**: anything that would make the plugin or `fgs_cli`
  easier to use, and notes on how you work with it.

Issues are public. Describe the problem there even when the footage is not
public: the description and the measurements below contain no picture.

## What to include

For a shot that is not steady:

1. **What you see and on which frames.** "Jumps sideways at 505 to 517" is
   enough.
2. **The scan:** gauge, frame size in pixels, file format, and which film
   borders are visible (perforations on one or both sides, frame lines, picture
   edges).
3. **Where you ran it:** the host and its version, or `fgs_cli`; your operating
   system and GPU; the FilmGate version.
4. **Status and settings:** the Status line in Resolve, or the message on the
   node in other hosts, and any control you changed.
5. **The plugin log** (below), or the command-line summary.
6. **One whole frame**, borders included, as a screenshot. A frame where it
   works and a frame where it fails is better.

Before reporting, check that the clip is one shot. FilmGate lines every frame up
with one reference frame, so a clip that runs across a cut will push the second
shot to the first one's position. Split the reel at its cuts, or give
`fgs_cli` one shot at a time with `--clip-range`.

## Measurements without pictures

Both of these hold numbers only: the edges and perforations found, the
correction on each frame, frames treated as misreads or filled in. Neither
contains any part of the picture. They do contain file and folder names.

**Plugin log.** Written whenever the plugin renders:

- macOS and Linux: `$TMPDIR/film-gate-stabilizer-ofx.log` (or `/tmp/` when
  `TMPDIR` is not set)
- Windows: `%TEMP%\film-gate-stabilizer-ofx.log`

Play or render the shot, then attach the file.

**Command line.** On a DPX or OpenEXR sequence, this measures the shot and
writes no frames:

```sh
fgs_cli /scans/shot --clip-range 1001-1240 --analyze-only \
  --json shot_report.json --export-tracking shot_weave.csv
```

Attach both files. `--clip-range` keeps the measurement inside one shot; leave
it out when the folder holds a single shot.

## Sending footage

Numbers show what FilmGate did. To find out why, we usually need the frames.

**What to send**

- The original scan, not a render through FilmGate: the frames as they came off
  the scanner, at full size, with every film border left in.
- DPX, OpenEXR or the ProRes or other movie file you work from. Please do not
  resize, crop or re-encode.
- A few seconds is enough: the frames where it goes wrong and about a second on
  each side. If the whole shot is short, send the whole shot.
- The frame numbers you care about, and what you see there.

**How to send it**

Scans are too large to attach to an issue. Put the files on a transfer service
you already use (Filemail, WeTransfer, Dropbox, Google Drive and similar all
work) and send the link.

- If the footage may be public, paste the link in your issue.
- If it may not, tick **I can send a few seconds of the original scan
  privately** in the form, or say so in the issue. We reply with a private way
  to send the link. Do not paste a private link in an issue.

**How it is used**

- Footage sent privately stays private. It is used to reproduce the problem and
  to check that later versions still handle it.
- It is not published, shown in the documentation or passed on. Examples in
  this repository come only from public sources or from owners who agreed in
  writing.
- Results may be described in an issue or in the notes for a release as
  numbers and frame ranges ("a 16 mm shot with a cement splice"), without
  pictures and without naming you, unless you say otherwise.
- Ask at any time and your files are deleted.

Send only footage you have the right to share.

## What happens to your report

Each report is tried on the current build. You get an answer in the issue: a
setting that fixes it, a fix in the next version, or a plain statement that
FilmGate cannot follow that material and why.

Problems that other users are likely to meet are written up in
[UX_ISSUES.md](UX_ISSUES.md), with what was done about each one. Reports about
`fgs_cli` count as much as reports about the plugin: which options were hard to
find, which input you had to convert first, what the summary did not tell you.
