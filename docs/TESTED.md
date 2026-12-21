# Host compatibility

## Version 1.5.0 (unreleased)

These checks used the release candidate with the default settings unless a
control is named. We used overscans with visible film borders and a crop
without borders to test manual tracking.

| System | Host | What was checked |
| --- | --- | --- |
| Windows x64 | DaVinci Resolve Studio 21.2.1.7 | Fusion exported 24 film shots and a black-bars test, once with FilmGate bypassed and once with it enabled. All 50 ProRes 422 HQ exports matched the source dimensions, rate, duration and frame count, covering 2,880 frames in each pass. |
| Windows x64 | Resolve Edit and Color | Edit rendered the steam-whistle scan. All 120 decoded frames matched Fusion. Color rendered Ellis Island and a 2048 × 1556 scan with two rows of perforations. The two pages agreed on framing. Some 10-bit samples differed by up to three levels. A second Color render of Ellis Island matched the first exactly. |
| macOS, Apple silicon | Nuke Indie 17.1v2 | Metal rendered the steam-whistle scan and a 16 mm night scene at their original sizes. Both tests compared 24 frames with FilmGate bypassed and enabled. |
| macOS, Apple silicon | Natron 2.6.0 | The native renderer exported both 24-frame shots with FilmGate bypassed and enabled at 1440 × 1080 and 2368 × 1712. |
| Linux x86-64 | Natron 2.5.0 | The renderer completed both 24-frame tests and a 120-frame night scene at 2368 × 1712, then exited normally. The node editor also ran manual edge, perforation, reference, two-region and rotation controls. |

### What changed on the scans

- Resolve reported **Correcting horizontal only** on the steam-whistle shot and
  **Correcting vertical only** on Ellis Island. The available edges supported
  one direction on each scan.
- On two 96-frame shots with fixed scanner borders, the standard deviation of
  the top picture edge fell from 1.59 to 0.43 pixels and from 1.66 to 0.55 pixels.
- Setting a 1440 × 1080 scan on a 1920 × 1080 timeline produced the **Black bars
  detected** warning on the Edit page. Matching the timeline to the scan let
  FilmGate follow the film edge.
- On the 120-frame night shot in Natron, movement of the right picture edge
  fell from 4.10 to 0.63 pixels at the 95th percentile over 119 frame pairs.
- On the shorter night excerpt, the same measurement fell from 4.77 to
  0.28 pixels in Nuke Indie and from 4.79 to 0.32 pixels in Natron on
  both macOS and Linux. Each test covered 23 frame pairs.
- In Natron on Linux, we added known shifts and tilts to a 1440 × 1080
  crop with no film borders. Automatic left all 49 frames unchanged. With
  two custom regions on the left and **Correct Rotation** enabled, the
  added movement at the centre fell from 15.28 to 1.12 pixels at the 95th
  percentile. We compared the result with the same settings on the original
  crop, measuring features outside both tracking regions.

### Projects saved in 1.4

Resolve reopened three timelines saved in 1.4. A saved tracking file reproduced
all 120 frames exactly. The live tracker retained a reference frame of 27.
An old reference value of zero now selects **Automatic**, which can change
framing. To hold the first frame again, use **Choose Frame** and enter its
number. Check a few frames around splices before replacing a previous render.

### Automated and installation checks

The CPU tests passed 174 scenarios on Windows, Linux and Apple silicon.
They covered simultaneous shifts on both axes, sloping frame lines, a
missing row of perforations, soft borders at the search limit and rotation
with two off-centre marks. The Intel Mac build passed the same tests under
Rosetta. CUDA on Windows and Metal on Apple silicon each passed 158 GPU
scenarios, including a 6221 × 4704 render. The Linux CPU suite also passed
with AddressSanitizer and UndefinedBehaviorSanitizer enabled.

The Linux installer passed a clean install and an upgrade from 1.4 in separate
plugin directories. In isolated Wine environments, the Windows installer
passed a clean install, an upgrade from 1.4 and an uninstall after each.
All 26 installed bundle files matched the Windows build. The macOS package
was unpacked and the universal plugin matched the tested build. Native
installer runs on Windows and macOS remain unverified for 1.5.

Resolve on macOS and Linux, DustBuster+ and physical Intel Mac hardware have
not been verified with this version. Earlier host checks are listed below.

### Changes since those checks

The tracking changes for cement splices and gate slips, **Correct Frame Size**,
version-4 tracking files and [SceneLock](SCENELOCK.md) were added after the
checks above. As of 21 December 2026 they have been checked on Linux x86-64
only, on the CPU:

- The three CTest cases and the synthetic tracking tests pass.
- The plugin binary and `fgs_cli` produce identical files in all 25
  [parity cases](CLI_PARITY.md), 669 files, including **Correct Frame Size**
  and a version-4 tracking file. The 36 command-line checks pass.
- With the default settings, 19 reference shots were compared frame by frame
  with the build before these changes. One frame differs: on the Ellis Island
  example, frame 87 sits 6 pixels below its neighbours in the scan. Its reading
  used to be rejected and the jump left in; it is now corrected.

Windows, macOS, the CUDA and Metal renderers and the editing applications have
not been run again with these changes.

## Version 1.4.0

The macOS, Windows x64 and Linux x86-64 installers were checked on a clean installation and as an upgrade from 1.3.

| System | Host | What worked |
|---|---|---|
| macOS, Apple Silicon | DaVinci Resolve Studio 21.1.1 | Fusion rendered all five [film examples](EXAMPLES.md). The Edit page ran the steam-whistle and Ellis Island clips. The 36-frame Ellis Island export was checked against the original. FilmGate used Metal. |
| macOS, Apple Silicon | Nuke Indie 17.1v2 and Natron 2.5.0 | Both rendered all five examples; Nuke Indie also rendered the 24-frame night shot with Metal on the final 1.4.0 universal build. Natron ran under Rosetta. |
| Windows 11 x64 | DaVinci Resolve Studio 21.1.2 | Edit steadied the steam-whistle clip with the defaults. Color steadied the night shot with **Track → Perforations**. Fusion rendered the Ellis Island shot with **Search Range** at 5%. A project saved in 1.3 with a tracking file gave identical pixels when reopened in 1.4. In a hands-on session on an NVIDIA card with 6 GB, the plugin was added from the Effects library on the Edit, Color and Fusion pages to an 8-bit H.264 file, a picture-only crop and a 1080i ProRes clip. Playback, reverse playback, copying and pasting the node, undo and redo, saving and reopening the project and a Quick Export all worked, and Status showed what was followed on each page. |
| Windows x64 | DustBuster+ 15 | Rendered an 8-bit MP4 and two 10-bit DPX sequences using frame edges and perforations. |
| Linux x86-64 | DaVinci Resolve Studio 21.2 | Loaded cleanly in Resolve’s plugin scan and appeared under **Open FX → Filters → FabioColor**. On the Edit page, **Status** reported the tracked frame edges and updated to left perforations when **Track** changed. Exported the 24-frame night shot at 2368 × 1712. |
| Linux x86-64 | Natron 2.5.0 | Rendered the steam-whistle and night shots at their scan dimensions. In the Write node, choose **Format Type → Input Format** to keep the full scan. |

On the same 24-frame night excerpt, the right picture edge moved 4.77 pixels between frames before stabilization, 0.62 pixels in macOS Nuke Indie, 0.63 pixels in Windows Resolve, Linux Resolve and DustBuster+, and 0.55 in Linux Natron. These figures are the 95th percentile across 23 frame transitions.

Resolve’s macOS Color page and Intel Mac hardware still need a native 1.4 check (the universal macOS binary’s `x86_64` slice passed the OFX contract and Resolve Status checks under Rosetta). On Linux, Natron 2.5’s command-line renderer crashed on exit after writing the complete sequences. A render with FilmGate absent also crashed on exit.

### DustBuster+ 15 for Windows

Open **Configuration → General** and enable **OFX plugins**. Under **Edit OFX whitelist**, add `FilmGateStabilizer` under `[bundles]` and `com.fabiocolor.filmgatestabilizer` under `[plugins]`. Restart DustBuster+ and choose **FabioColor → FilmGate Stabilizer** in the filter menu.

## Version 1.3.0

| Platform | Package | Verified use |
|---|---|---|
| macOS | Universal installer for Apple Silicon and Intel, minimum macOS 12 | On an M5 Pro, Resolve Studio 21.1.1 rendered the two film examples on the Fusion page using Metal. Nuke Indie 17.1v2 loaded the packaged plugin and rendered three frames. Intel hardware still needs a host test. |
| Windows x64 | Windows installer, 64-bit OFX bundle | Resolve Studio 21.1.2 on Windows 11 loaded the installed plugin. Both 12-frame Fusion renders completed. The test frame moved 14 pixels horizontally and 12 vertically with the effect off and stayed still with it on. |
| Linux x86-64 | Tar archive with an install script, built for glibc 2.28 | The install script and installed plugin were tested on x86-64 Linux. The plugin rendered using the CPU. Testing this package inside Resolve or Nuke is still pending. |

Earlier builds ran in Resolve Studio 21.0.4 on Windows and Ubuntu 24.04, and
in Nuke Indie 17.1v2 on Ubuntu. The plugin can use CUDA on NVIDIA hardware,
Metal on macOS or its CPU renderer. The 1.3.0 build requires full-resolution float images.

On macOS the install location is `/Library/OFX/Plugins`. On Windows it is
`Common Files\OFX\Plugins` under 64-bit Program Files. Linux defaults to
`/usr/OFX/Plugins`. To install into another Linux OFX search directory, pass
that directory to `install.sh`.

[Report a host issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues)
