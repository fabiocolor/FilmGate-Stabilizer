# FilmGate Stabilizer

FilmGate Stabilizer corrects gate weave in overscanned film. Choose a part of the film that should stay steady, such as a perforation, a printed frame line or the edge of the aperture. The analyzer measures how it moves. The OpenFX plugin applies the correction in DaVinci Resolve or Nuke.

## Before and after

### Ellis Island landing

A narrow strip of the lower frame edge survives in this transfer. There are no visible sprocket holes. FilmGate follows that strip vertically while the passengers step onto the dock. Watch the horizontal railings above them about half a second in, when the whole frame jumps.

![Full frames of the Ellis Island transfer with the plugin bypassed and enabled](assets/examples/ellis-island-lower-edge.webp)

[Play the four-second comparison](assets/examples/ellis-island-lower-edge.mp4) · [Source and settings](docs/EXAMPLES.md#ellis-island-landing)

### Using a surviving film edge

Follow the right edge of a steam-whistle scan to correct sideways weave, then follow the right edge of the colour picture in *Al son de los diablos* to steady a street dance. Each example shows where to place the search area before playing the full frames side by side.

[Watch the 32-second walkthrough](assets/examples/using-a-surviving-film-edge.mp4) · [Follow along with the settings](docs/EXAMPLES.md#using-a-surviving-film-edge)

### A moving shot on a 35 mm trailer

In *La muralla verde*, a man crosses the frame while the top of the picture bobs up and down. The analyzer follows two perforations. Watch the upper frame line in the detail view and the movement of the man in the full picture.

![Original and stabilized trailer scan, with a detail of the top edge](assets/examples/la-muralla-verde.webp)

[Play the trailer comparison at 24 fps](assets/examples/la-muralla-verde.mp4)

### A night scene on 16 mm

In *Al son de los diablos*, the dancers move against a dark background. Two perforations remain visible on the left. The analyzer follows them to steady the shot. The detail shows the right edge of the picture, away from both tracking marks.

![Original and stabilized night scene, with a detail of the right picture edge](assets/examples/al-son-de-los-diablos.webp)

[Play the dance comparison at 24 fps](assets/examples/al-son-de-los-diablos.mp4) · [More examples and settings](docs/EXAMPLES.md)

## Install

| Platform | Download |
|---|---|
| macOS, Apple Silicon and Intel | [Mac installer (.pkg)](https://github.com/fabiocolor/FilmGate-Stabilizer/releases/download/v1.3.0/FilmGateStabilizer-1.3.0-macOS.pkg) |
| Windows x64 | [Windows installer (.exe)](https://github.com/fabiocolor/FilmGate-Stabilizer/releases/download/v1.3.0/FilmGateStabilizer-1.3.0-windows-x64.exe) |
| Linux x86-64 | [Linux installer (.tar.gz)](https://github.com/fabiocolor/FilmGate-Stabilizer/releases/download/v1.3.0/FilmGateStabilizer-1.3.0-linux-x86_64.tar.gz) |

Close the host and run the installer. On Linux, extract the archive and run `sudo ./install.sh` inside the extracted folder. Reopen Resolve or Nuke and look for **FabioColor → FilmGate Stabilizer**.

The installers include the plugin, the Python analyzer and the [presets](presets/). To analyze a scan, set up Python and FFmpeg once. See [Analyzer setup](docs/USER_GUIDE.md#analyzer-setup) and [tested systems](docs/TESTED.md). The Mac package is unnotarized and the Windows installer is unsigned.

## Use it on a scan

1. Copy a [preset](presets/README.md) and set its coordinates in pixels from the top-left corner of your scan. For clear aperture edges, set `gate_box` to the left, top, right and bottom edges of the picture. For a dark scene, place the tracking rectangles on visible perforations.
2. Run the analyzer on the full-resolution clip. From a source checkout with the dependencies installed, use the command below. For an installed copy, use the [commands for your system](docs/USER_GUIDE.md#analyzer-setup).

   ```sh
   python3 film_gate_stabilizer.py --input clip.mov --config my-scan.json --output analysis
   ```

3. Open `analysis/review.txt` to see which frames need a look.
4. Add the plugin before resizing, retiming or dissolving the shot. Choose `analysis/FilmGateStabilizer.ofx.txt` under **Scan Analysis File**. For a perforation or frame-line preset, select **Use Frame Numbers** and set **Tracking Frame Offset**. If analysis frame 1 belongs to host frame 0, enter 1.

## Plugin controls

| Control | What it does |
|---|---|
| Scan Analysis File | Opens the tracking file written by the analyzer. |
| Find Tracking Frame | **Match by Image** recognises a frame from its borders and picture. **Use Frame Numbers** matches it by timeline frame number. |
| Tracking Frame Offset | Adds this number to the host frame to get the analysis frame. |
| Fill Exposed Edges | Fills the uncovered edge of an opaque scan with black. Turn it off for transparency. |
| Resampling Lobes | Sets the length of the windowed-sinc filter, from 2 to 32 lobes. The default is 32. |

## Which scans work

Keep the film edge, perforations or printed frame line in the scan. Use the printed frame line if the picture slips relative to the perforations. For dark scenes, a clear perforation is often easier to follow than the picture edge. A scanner mask stays fixed and gives a false reading.

If the picture fills the scan and no film mark is visible, FilmGate has no reference for measuring gate weave. An edge in the scene, such as a door frame, can give a false reading. The normal correction is a horizontal or vertical shift. Bent film and local warping need a different treatment. The plugin leaves the framing and crop to you.

[User guide](docs/USER_GUIDE.md) · [Examples](docs/EXAMPLES.md) · [Build from source](docs/BUILD.md) · [Release notes](docs/RELEASE_NOTES.md) · [Report an issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues)

The software uses the [MIT licence](LICENSE). The [OpenFX headers](ofx/vendor/openfx/LICENSE.md) have their own licence. The film excerpts are shown as demonstrations. Their rights remain with their respective owners.
