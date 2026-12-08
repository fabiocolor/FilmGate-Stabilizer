# FilmGate Stabilizer

[![Version](https://img.shields.io/badge/version-1.4.0-blue?style=flat-square)](https://github.com/fabiocolor/FilmGate-Stabilizer/releases)
[![Licence](https://img.shields.io/badge/licence-MIT-green?style=flat-square)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-macOS%20%7C%20Windows%20%7C%20Linux-lightgrey?style=flat-square)](#install)

Free, open-source OFX plugin that removes gate weave from overscanned film, for
DaVinci Resolve, Nuke, Natron, DustBuster+ and other OFX hosts. Built for
archives, educators and small restoration projects.

![La muralla verde 35 mm trailer scan, original and stabilized, with a detail of the top edge](assets/examples/la-muralla-verde.webp)

[*La muralla verde*, 35 mm trailer — Track: Perforations. Full-quality MP4 (5 s)](assets/examples/la-muralla-verde.mp4)

It follows part of the film strip itself — the exposed frame edges by default,
or the sprocket holes when the picture blends into the border — rather than
picture content, so camera pans, actors crossing the frame and grain do not
fool it. Every frame is shifted back to the reference frame with a 32-lobe
windowed-sinc filter that preserves grain and fine detail, with no zoom, crop
or rotation.

Runs on the GPU (Apple Metal and NVIDIA CUDA) with a CPU fallback. Every
backend produces matching results across machines.

## What's in it

One effect does everything, with no separate analysis pass needed:

- **Frame edges (default):** automatically finds the straight exposed-frame
  edges on each side and ignores digital borders and picture movement.
- **Perforations:** switch **Track** to **Perforations** for dark scenes where
  the picture meets the border. It finds the repeating sprocket-hole strip and
  ignores optical soundtracks and plain margins.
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
  plugin control as a flag and a JSON summary, for batch work and agents
  ([docs/CLI.md](docs/CLI.md)).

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

> **New in 1.4.** Add FilmGate to an overscanned clip and play it — the plugin
> now measures frame edges and perforations directly inside the host, adds a
> **Status** line in DaVinci Resolve, supports linear-light and DustBuster+
> packed 8/16-bit buffers, and fixes Linux Resolve plugin scanning and Windows
> accented folder paths.
> [Changelog](CHANGELOG.md) · [What was tested](docs/TESTED.md) · [UX issues](docs/UX_ISSUES.md)

## Install

The installers are unsigned. I don't pay for an Apple Developer ID or a Windows
code-signing certificate, so the first time you'll get a warning. This is how
to get past it. Full details, manual installation and uninstalling are in
[docs/INSTALL.md](docs/INSTALL.md).

Close your host application before installing, then reopen it.

**macOS.** Download `FilmGateStabilizer-1.4.0-macos.zip` from the
[releases page](https://github.com/fabiocolor/FilmGate-Stabilizer/releases),
unzip it and open the `.pkg`. macOS will block it the first time:

- macOS 15 and later: System Settings → Privacy & Security → **Open Anyway**.
- macOS 14 and earlier: right-click the `.pkg` → **Open** → **Open**.

Or remove the quarantine flag in Terminal and open it normally:

```sh
xattr -dr com.apple.quarantine ~/Downloads/FilmGateStabilizer-1.4.0-macOS.pkg
```

**Windows.** Download `FilmGateStabilizer-1.4.0-windows-x64.exe` (or
`FilmGateStabilizer-1.4.0-windows-x64.zip` and extract it) and run it. When
SmartScreen says "Windows protected your PC", click **More info** → **Run
anyway**. It needs administrator rights for the shared OFX folder.

**Linux.**

```sh
tar -xzf FilmGateStabilizer-1.4.0-linux-x86_64.tar.gz
cd FilmGateStabilizer-1.4.0-linux-x86_64
sudo ./install.sh
```

The plugin goes in the standard OFX folder: `/Library/OFX/Plugins` (macOS),
`C:\Program Files\Common Files\OFX\Plugins` (Windows) or `/usr/OFX/Plugins`
(Linux). For DustBuster+ 15 on Windows, see the [whitelist note](docs/TESTED.md#dustbuster-15-for-windows).

## Use it

1. Add **FabioColor → FilmGate Stabilizer** to the clip. Put it on the
   full-resolution source, before any resize, crop, retime or dissolve.
2. Play the clip.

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

## Plugin controls

| Control | What it does |
| --- | --- |
| Status (Resolve) | Read-only line showing what FilmGate follows on this clip, or why it leaves the clip unchanged. |
| Track | **Frame Edges** follows the edges of the exposed frame. **Perforations** follows the sprocket holes. |
| Perforation Side | Which side the perforations are on (**Left** or **Right**). |
| Correct | Horizontal and vertical, or one direction only. |
| Search Range (%) | How far an edge may move from the reference frame, as a percentage of the frame width. |
| Reference Frame | The frame whose position is kept. Every other frame is lined up with it. |
| **Edges** group | Left, Right, Top and Bottom Edge: turn off any edge that is not a real frame edge. |
| **Advanced** group | Strength (animatable), Fill Gaps, Fill Exposed Edges and Resampling Lobes (2–32). |
| **Tracking File (Optional)** | Leave empty for live tracking, or paste a path to a `FilmGateStabilizer.ofx.txt` from the [CLI analyzer](docs/ANALYZER.md). |

Full details are in the [user guide](docs/USER_GUIDE.md).

## Limits

- **Overscanned film required:** the scan must show at least one frame edge,
  frame line or perforation strip. A clip cropped inside the picture passes
  through unchanged.
- **Timeline shape in Resolve:** on Edit and Color, Resolve fits clips to the
  timeline before the plugin sees them. Set the timeline to the scan's size
  where you can so letterbox bars don't mask a cropped scan.
- **Interlaced material:** hosts that send whole frames (such as Resolve) work;
  hosts that send separate fields require deinterlacing first.
- **GPU backends:** Metal on macOS and CUDA on NVIDIA GPUs run in real time at
  2K; systems without Metal or an NVIDIA GPU fall back to the CPU (~35 ms per
  2K frame, ~330 ms at 4K on 16 cores). Use the render cache or proxies on CPU.
- Tested on DaVinci Resolve Studio 21 (macOS, Windows, Linux), Nuke Indie 17
  (macOS), Natron 2.5 (macOS, Linux) and DustBuster+ 15 (Windows). Premiere Pro
  and After Effects aren't supported since they don't load OFX plugins.

The plugin writes a diagnostic log (edges found, per-frame shifts, GPU path,
errors). Its location is in the [user guide](docs/USER_GUIDE.md#plugin-log).
Please attach it when reporting a problem.

## Headless command line

`fgs_cli` stabilizes DPX or EXR frames without a host, using the plugin's own
code; its output is byte-identical to the plugin's CPU render
([parity results](docs/CLI_PARITY.md)).

```sh
fgs_cli /scans/reel1/reel1.%07d.dpx -o /renders/reel1_fgs --frames 1001-1100 --track perforations
```

Neighbouring frames are read for tracking, only the target frames are written,
the input folder is never written to, and a JSON summary (settings, per-frame
corrections, timings, warnings) goes to stdout. See [docs/CLI.md](docs/CLI.md).

## Build from source

```sh
cmake -S ofx -B ofx/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build ofx/build/native --config Release --parallel
```

This also builds `fgs_cli` when zlib is found.

Platform options (macOS universal builds, Windows NSIS, Linux glibc 2.28
packaging and test suites) are in [docs/BUILD.md](docs/BUILD.md). There is no
CI service; releases are built and checked locally.

## Support

FilmGate Stabilizer is free and open source, and I make it in my own time. If
it saves you work, you can support it on [Ko-fi](https://ko-fi.com/fabiocolor).
Contributions, bug reports and test footage are welcome too.

- Issues: [GitHub Issues](https://github.com/fabiocolor/FilmGate-Stabilizer/issues)
- Docs: [User guide](docs/USER_GUIDE.md) · [Install guide](docs/INSTALL.md) · [Examples](docs/EXAMPLES.md) · [CLI analyzer](docs/ANALYZER.md) · [Headless CLI](docs/CLI.md) · [Release notes](docs/RELEASE_NOTES.md)

Results from hosts, systems and GPUs I haven't tested are very welcome.

## Licence

- **Source code:** MIT. See [LICENSE](LICENSE).
- **OpenFX headers** in `ofx/vendor/openfx`: BSD 3-Clause, see
  [ofx/vendor/openfx/LICENSE.md](ofx/vendor/openfx/LICENSE.md).
- **Film excerpts** in `assets/examples/`: shown as demonstrations; rights
  remain with their respective owners.

<div align="center">
  <sub>Film restoration tools for archives, educators and preservation projects</sub>
</div>
