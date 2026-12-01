# FilmGate Stabilizer

FilmGate Stabilizer steadies overscanned film in DaVinci Resolve, Nuke, Natron and DustBuster+. Add it to a clip with a visible frame edge and play it. On scans where the sprocket holes are easier to see, switch **Track** to **Perforations**.

## Before and after

### Ellis Island landing

A 1903 transfer with no sprocket holes. Only thin strips of the frame edge survive. Watch the railings half a second in. The largest jump falls from 52 pixels to under 9. Vertical movement of the scene fell from 10.4 to 4.5 pixels between frames.

![Ellis Island transfer, original and stabilized](assets/examples/ellis-island-lower-edge.webp)

Settings: Search Range 5%, because the jump is large. Everything else is at its default. · [Play the comparison](assets/examples/ellis-island-lower-edge.mp4)

### Steam whistle, Westinghouse works

The right edge of the frame survives above the roof. FilmGate finds it and removes the sideways weave. Watch the rim of the whistle. Sideways movement of the scene fell from 9.9 to 1.2 pixels between frames.

![Steam whistle, original and stabilized](assets/examples/steam-whistle-right-edge.webp)

Settings: all defaults. · [Play the comparison](assets/examples/steam-whistle-right-edge.mp4)

### *Al son de los diablos*, street dance on 16 mm colour

Dancers in devil masks cross a street while the picture drifts from side to side. FilmGate holds the frame edges. The perforations, which it does not measure, moved 4.2 pixels between frames in the scan and 0.9 pixels after.

![Street dance, original and stabilized](assets/examples/al-son-de-los-diablos-right-edge.webp)

Settings: Correct set to Horizontal Only. · [Play the comparison](assets/examples/al-son-de-los-diablos-right-edge.mp4)

### *La muralla verde*, 35 mm trailer

The top of the picture bobs up and down while a man crosses the frame. FilmGate follows the perforations. The upper frame line, shown in the detail, moved 15.1 pixels between frames in the scan and 2.1 pixels after.

![Trailer scan, original and stabilized, with a detail of the top edge](assets/examples/la-muralla-verde.webp)

Settings: Track set to Perforations. · [Play the comparison](assets/examples/la-muralla-verde.mp4)

### *Al son de los diablos*, night scene on 16 mm

The dark sky blends into the border, but the perforations stay visible. FilmGate follows them. The right edge of the picture, shown in the detail, moved 4.1 pixels between frames in the scan and 0.9 pixels after.

![Night scene, original and stabilized, with a detail of the right picture edge](assets/examples/al-son-de-los-diablos.webp)

Settings: Track set to Perforations. · [Play the comparison](assets/examples/al-son-de-los-diablos.mp4) · [How these were measured, and more examples](docs/EXAMPLES.md)

## Install

Choose the package for your system from the [downloads page](https://github.com/fabiocolor/FilmGate-Stabilizer/releases). Choose version 1.4 or later for the workflow below. Close your host application before installing, then reopen it.

| System | Installer |
|---|---|
| macOS, Apple Silicon or Intel | Open the `.pkg`. The installer is not notarized. |
| Windows x64 | Run the `.exe`. The installer is unsigned. |
| Linux x86-64 | Extract the `.tar.gz` and run `sudo ./install.sh` inside the extracted folder. |

[Host compatibility and DustBuster+ setup](docs/TESTED.md)

## Use it

1. Add **FabioColor → FilmGate Stabilizer** to the clip. Put it before any resize, retime or dissolve.
2. Play the clip.

Most scans need nothing more. If something looks wrong:

- **Dark scene, or the picture runs into the border:** set **Track** to **Perforations** and choose the side they are on.
- **The film jumps a lot:** raise **Search Range**.
- **One direction does not weave:** set **Correct** to the other direction only.
- **One edge is not a real frame edge** (for example a door frame close to the border): turn that edge off in the **Edges** group.
- **You want another frame's framing:** set **Reference Frame** to that frame.
- **Nothing seems to change in Resolve:** check the **Status** line at the top of the controls.

## Plugin controls

| Control | What it does |
|---|---|
| Track | **Frame Edges** follows the edges of the exposed frame. **Perforations** follows the sprocket holes. |
| Perforation Side | Which side the perforations are on. |
| Correct | Horizontal and vertical, or one direction only. |
| Search Range (%) | How far an edge may move from frame to frame, as a percentage of the frame width. |
| Reference Frame | The frame whose position is kept. Every other frame is lined up with it. |
| **Edges** group | Left, Right, Top and Bottom Edge: which frame edges to use. An edge that is not visible is skipped by itself. |
| **Advanced** group | Strength, Fill Gaps, Fill Exposed Edges and Resampling Lobes. The defaults suit almost every scan; see the [user guide](docs/USER_GUIDE.md#controls). |

[User guide](docs/USER_GUIDE.md) · [Examples](docs/EXAMPLES.md) · [Command-line analyzer](docs/ANALYZER.md) · [Build from source](docs/BUILD.md) · [Release notes](docs/RELEASE_NOTES.md) · [Report an issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues)

The software uses the [MIT licence](LICENSE). The [OpenFX headers](ofx/vendor/openfx/LICENSE.md) have their own licence. The film excerpts are shown as demonstrations. Their rights remain with their respective owners.
