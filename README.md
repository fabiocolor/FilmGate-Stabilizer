# FilmGate Stabilizer

[![Version](https://img.shields.io/badge/version-1.5.0-blue?style=flat-square)](https://github.com/fabiocolor/FilmGate-Stabilizer/releases)
[![Licence](https://img.shields.io/badge/licence-MIT-green?style=flat-square)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-macOS%20%7C%20Windows%20%7C%20Linux-lightgrey?style=flat-square)](#install)

Free, open-source OFX plugin that removes gate weave from overscanned film, for
DaVinci Resolve, Nuke, Natron, DustBuster+ and other OFX hosts. Built for
archives, educators and small restoration projects.

**1.5.0 is the current release.** Download it from the [latest release](https://github.com/fabiocolor/FilmGate-Stabilizer/releases/latest).
The [release notes](docs/RELEASE_NOTES.md) list what changed since 1.4.

![FilmGate Stabilizer 1.4 in DaVinci Resolve](assets/documentation/demo-1.4.webp)

[Watch the 1.4 demo in Resolve (1080p, 70 s)](assets/documentation/demo-1.4.mp4).
It covers Edit, Color and Fusion, followed by three before-and-after comparisons.

FilmGate follows the sprocket holes, frame lines or edges of the exposed
picture. This keeps intentional camera movement in the shot. By default it
shifts each frame back to the reference position with a 32-lobe windowed-sinc
filter. It leaves the scan uncropped. You can also turn on **Correct Rotation**
to reduce gate rock.

FilmGate supports Apple Metal, NVIDIA CUDA and CPU rendering.

## What's in it

One effect does everything, with no separate analysis pass needed:

- **Automatic (default):** follows the perforations when it can read them,
  otherwise the frame edges. It starts from the middle of the clip, away from
  splices.
- **Frame edges:** finds the straight exposed-frame edges on each side and
  ignores digital borders and picture movement.
- **Perforations:** finds the repeating sprocket-hole strip and ignores optical
  soundtracks and plain margins.
- **Custom Region** follows one or two features that you position on the scan.
  Use **Correct Rotation** when the gate rocks, or select a single **Frame
  Line** if one of the dividers is damaged.
- **Correct Frame Size (optional):** on a shrunk or warped print the frame
  changes height from frame to frame. This also scales each frame vertically so
  both frame lines hold still.
- **Continuity and gap filling:** checks every frame against its neighbours to
  reject single-edge misreads while keeping real slips at splices, and bridges
  short unreadable gaps.
- **Status line (DaVinci Resolve):** a read-only **Status** line at the top of
  the controls tells you which edges or perforations are followed, or why the
  clip is left unchanged.
- **Linear, log, 8/16-bit and float:** finds edges the same way on linear-light
  and gamma/log scans, and supports float buffers as well as packed 8-bit and
  16-bit images in DustBuster+.
- **Optional tracking files:** existing projects and tricky reels can still use
  tracking files written by the included [command-line analyzer](docs/ANALYZER.md).
- **Headless command line:** `fgs_cli` runs the plugin's own tracking and shift
  on DPX and OpenEXR sequences or single frames without an OFX host, with every
  plugin control as a flag and a JSON summary for batch work
  ([docs/CLI.md](docs/CLI.md)).
- **SceneLock (experimental):** a separate tool for the shots with no border
  FilmGate can read. It stabilizes on the picture, keeps the camera move, and
  writes a restore file that puts the original movement back
  ([docs/SCENELOCK.md](docs/SCENELOCK.md)).

## What it does

All five examples were rendered in DaVinci Resolve Studio with the plugin
measuring the weave itself. Each links to the full-quality MP4.

**Ellis Island landing (1903).** No sprocket holes; thin strips of the frame
edge survive. Watch the railings half a second in: the largest jump falls from
52 pixels to under 9, and vertical scene movement falls from 10.4 to 4.5 pixels
between frames. Settings: **Search Range** 5%.

![Ellis Island transfer, original and stabilized](assets/examples/ellis-island-lower-edge.webp)

[MP4, 4 s](assets/examples/ellis-island-lower-edge.mp4)

**Steam whistle, Westinghouse works.** Only the right frame edge survives above
the roof. FilmGate follows it and removes the sideways weave. Watch the rim of
the whistle: sideways movement falls from 9.9 to 1.2 pixels between frames.
Settings: all defaults.

![Steam whistle, original and stabilized](assets/examples/steam-whistle-right-edge.webp)

[MP4, 5 s](assets/examples/steam-whistle-right-edge.mp4)

***Al son de los diablos*, street dance (16 mm colour).** Dancers cross the
street while the picture drifts sideways. FilmGate holds the frame edges;
perforation movement (which it does not measure) falls from 4.2 to 0.9 pixels
between frames. Settings: **Correct** set to **Horizontal Only**.

![Street dance, original and stabilized](assets/examples/al-son-de-los-diablos-right-edge.webp)

[MP4, 5 s](assets/examples/al-son-de-los-diablos-right-edge.mp4)

***Al son de los diablos*, night scene (16 mm colour).** The dark sky runs into
the border, while the perforations remain visible on the left. Right
picture-edge movement (shown in the detail) falls from 4.1 to 0.9 pixels
between frames. Settings: **Track** set to **Perforations**.

![Night scene, original and stabilized, with a detail of the right picture edge](assets/examples/al-son-de-los-diablos.webp)

[MP4, 5 s](assets/examples/al-son-de-los-diablos.mp4)

Sources: [SOURCES.md](assets/examples/SOURCES.md) · [How these were measured](docs/EXAMPLES.md)

> **New in 1.5.** Most shots should need no settings: FilmGate picks what to
> follow, starts from the middle of the clip, and warns about black bars.
> [Changelog](CHANGELOG.md) · [What was tested](docs/TESTED.md) · [UX issues](docs/UX_ISSUES.md)

## Install

The macOS and Windows installers are unsigned. Check the download against
`SHA256SUMS.txt` from the same release before opening it. The
[installation guide](docs/INSTALL.md) covers OS warnings, manual installation
and removal.

Close your host application before installing, then reopen it.

**macOS.** Download `FilmGateStabilizer-1.5.0-macos.zip` from the
[releases page](https://github.com/fabiocolor/FilmGate-Stabilizer/releases),
unzip it and open the `.pkg`. macOS will block it the first time:

- macOS 15 and later: System Settings → Privacy & Security → **Open Anyway**.
- macOS 14 and earlier: right-click the `.pkg` → **Open** → **Open**.

Or remove the quarantine flag in Terminal and open it normally:

```sh
xattr -dr com.apple.quarantine ~/Downloads/FilmGateStabilizer-1.5.0-macOS.pkg
```

**Windows.** Download `FilmGateStabilizer-1.5.0-windows-x64.exe` (or
`FilmGateStabilizer-1.5.0-windows-x64.zip` and extract it) and run it. When
SmartScreen says "Windows protected your PC", click **More info** → **Run
anyway**. It needs administrator rights for the shared OFX folder.

**Linux.**

```sh
tar -xzf FilmGateStabilizer-1.5.0-linux-x86_64.tar.gz
cd FilmGateStabilizer-1.5.0-linux-x86_64
sudo ./install.sh
```

The plugin goes in the standard OFX folder: `/Library/OFX/Plugins` (macOS),
`C:\Program Files\Common Files\OFX\Plugins` (Windows) or `/usr/OFX/Plugins`
(Linux). For DustBuster+ 15 on Windows, see the [whitelist note](docs/TESTED.md#dustbuster-15-for-windows).

## Use it

1. Check that the clip shows the full scan frame, with no black letterbox or
   pillarbox bars. If it has bars, crop them off first. Crop only the added bars:
   the dark border, frame lines and perforations are part of the film, and
   FilmGate needs them.
2. Add **FabioColor → FilmGate Stabilizer** to the clip. Put it on the
   full-resolution source, before any resize, retime or dissolve.
3. Play the clip.

Most scans need nothing more. If something looks wrong:

- **Nothing changes in Resolve:** read the **Status** line at the top of the
  controls.
- **Dark scene, or the picture runs into the border:** set **Track** to
  **Perforations** and choose the side they are on.
- **The film jumps a lot:** raise **Search Range**.
- **One direction does not weave:** set **Correct** to the other direction only.
- **One edge is not a real frame edge** (for example a door frame close to the
  border): turn that edge off in the **Edges** group.
- **You want another frame's framing:** set **Reference Frame** to that frame.
  Choose a clean one, away from splices.
- **One frame line holds and the other moves:** turn on **Correct Frame Size**.
- **The clip runs across a cut:** use FilmGate on one shot at a time.
- **The picture slides along with the camera:** the scan probably shows no film
  border. FilmGate can't follow this clip. [SceneLock](docs/SCENELOCK.md) may.

Still not steady? [Tell us](docs/FEEDBACK.md). A report about a real scan is the
most useful thing you can send.

## Plugin controls

| Control | What it does |
| --- | --- |
| Status (Resolve) | Read-only line showing what FilmGate follows on this clip, or why it leaves the clip unchanged. |
| Track | **Automatic** (default) follows the perforations or frame edges it can verify. When the picture frame moves vertically relative to the perforations, Automatic follows the verified picture edge. **Frame Edges** and **Perforations** force one or the other. |
| Perforation Side | Which side the perforations are on, or Automatic. |
| Correct | Horizontal and vertical, or one direction only. |
| Correct Rotation | Off (default) or on: also removes small gate rotation. |
| Correct Frame Size | Off (default) or on: also scales each frame vertically so both frame lines hold still when the frame height varies. |
| Search Range (%) | How far an edge may move from the reference frame, as a percentage of the frame width. |
| Reference | **Automatic** (default) works from the middle of the clip, away from the splices at its ends. **Choose Frame** uses the Reference Frame. |
| Reference Frame | The frame whose position is kept. Every other frame is lined up with it. Changing it sets Reference to Choose Frame. |
| **Edges** group | Left, Right, Top and Bottom Edge: turn off any edge that is not a real frame edge. |
| **Custom Region** group | Where to look when Track is **Custom Region**: one or two boxes placed on a border, corner or perforation. |
| **Advanced** group | Frame Line, Strength (animatable), Fill Gaps, Fill Exposed Edges and Resampling Lobes (2–32). |
| **Tracking File (Optional)** | Leave empty for live tracking, or paste a path to a `FilmGateStabilizer.ofx.txt` from the [CLI analyzer](docs/ANALYZER.md), `fgs_cli` or [SceneLock](docs/SCENELOCK.md). |

Full details are in the [user guide](docs/USER_GUIDE.md).

## Limits

- **Overscanned film required:** the scan must show at least one frame edge,
  frame line or perforation strip. A crop inside the picture can leave FilmGate
  with nothing to follow or cause it to lock onto a straight line in the scene.
- **Timeline shape in Resolve:** on Edit and Color, Resolve fits clips to the
  timeline before the plugin sees them. Set the timeline to the scan's size
  where you can so letterbox bars don't mask a cropped scan.
- **Interlaced material:** hosts that send whole frames (such as Resolve) work;
  hosts that send separate fields require deinterlacing first.
- **Playback speed** depends on scan size, the amount of damage and the host.
  FilmGate uses Metal on supported Macs and CUDA when the host supplies NVIDIA
  image buffers. CPU rendering is available on all three platforms. For
  smoother playback, cache the shot after you choose the settings.
- See [host compatibility](docs/TESTED.md) for the versions and pages checked
  in Resolve, Nuke Indie, Natron and DustBuster+. Premiere Pro
  and After Effects aren't supported since they don't load OFX plugins.

The plugin writes a diagnostic log (edges found, per-frame shifts, GPU path,
errors). Its location is in the [user guide](docs/USER_GUIDE.md#plugin-log).
Please attach it when reporting a problem.

## Feedback and footage

FilmGate is tested on the scans we have, and yours are different. If a shot is
not steady, or the plugin or `fgs_cli` is awkward to use,
[open an issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues/new/choose).
There is a form for each kind of report.

[Feedback and footage](docs/FEEDBACK.md) says what to include, how to send
measurements without any picture, and how to share a few seconds of a scan
privately. Footage sent privately stays private.

## Headless command line

`fgs_cli` stabilizes DPX and OpenEXR frames without an OFX host. It shares the
plugin’s tracking and resampling code. The [parity tests](docs/CLI_PARITY.md)
compare the resulting files with CPU renders from the compiled plugin.

```sh
fgs_cli /scans/reel1/reel1.%07d.dpx -o /renders/reel1_fgs --frames 1001-1100
```

Neighbouring frames are read for tracking, only the target frames are written,
the input folder is never written to, and a JSON summary (settings, per-frame
corrections, timings, warnings) goes to stdout. Download the `fgs-cli` archive
for your platform from the [releases page](https://github.com/fabiocolor/FilmGate-Stabilizer/releases).
See [docs/CLI.md](docs/CLI.md).

## Build from source

```sh
cmake -S ofx -B ofx/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build ofx/build/native --config Release --parallel
```

This also builds `fgs_cli` when zlib is found.

Platform options (macOS universal builds, Windows NSIS, Linux glibc 2.28
packaging and test suites) are in [docs/BUILD.md](docs/BUILD.md). There is no
CI service; releases are built and checked locally.

See all five [free film restoration tools](https://fabiocolor.github.io/experimental-film-restoration-ml/tools/), and which one to use for which problem.

## Support

FilmGate Stabilizer is free and open source. Developing it is not free, though:
inference, AI subscriptions and compute all cost money. If it is useful to you,
you can support the work on [Ko-fi](https://ko-fi.com/fabiocolor) or
[PayPal](https://paypal.me/fabiocolor). Any help is welcome, and thank you. You
can also report a bug or contribute a fix.

- Issues: [GitHub Issues](https://github.com/fabiocolor/FilmGate-Stabilizer/issues) · [Feedback and footage](docs/FEEDBACK.md)
- Docs: [User guide](docs/USER_GUIDE.md) · [Install guide](docs/INSTALL.md) · [Examples](docs/EXAMPLES.md) · [CLI analyzer](docs/ANALYZER.md) · [Headless CLI](docs/CLI.md) · [SceneLock](docs/SCENELOCK.md) · [Release notes](docs/RELEASE_NOTES.md)

## Licence

- **Source code:** MIT. See [LICENSE](LICENSE).
- **OpenFX headers** in `ofx/vendor/openfx`: BSD 3-Clause, see
  [ofx/vendor/openfx/LICENSE.md](ofx/vendor/openfx/LICENSE.md).
- **Film excerpts** in `assets/examples/`: shown as demonstrations; rights
  remain with their respective owners.

<div align="center">
  <sub>Film restoration tools for archives, educators and preservation projects</sub>
</div>
