# Host compatibility

## Version 1.4.0 (in preparation)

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
