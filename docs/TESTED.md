# Host compatibility

## Version 1.4.0 (in preparation)

The plugin's own measurement (no tracking file) was tested on the five example
clips in these hosts. Each one steadied the clips by the same amount, within
measurement noise.

| Host | System | Result |
|---|---|---|
| DaVinci Resolve Studio 21.1.1, Fusion page | macOS, M5 Pro, Metal | All five clips |
| Nuke Indie 17.1v2 | macOS, M5 Pro, Metal | All five clips |
| Natron 2.5.0 (Intel build under Rosetta) | macOS, M5 Pro | All five clips. Natron passes linear-light pixels; the plugin handles both linear and encoded input. |

The Windows x64 build passed the plugin test suite using the CPU. In
DustBuster+ 15 for Windows, FilmGate appeared in the filter menu after we
enabled OFX and added FilmGate to the whitelist. The host supplied fewer
bytes per image row than its reported float format requires. FilmGate
rejected all 120 MP4 frames and all 24 DPX frames, so DustBuster+ is
unsupported in this build.

Resolve's Edit and Color pages, other Windows host tests and Linux still
need to be checked with this version.

## Version 1.3.0

| Platform | Package | Verified use |
|---|---|---|
| macOS | Universal installer for Apple Silicon and Intel, minimum macOS 12 | On an M5 Pro, Resolve Studio 21.1.1 rendered the two film examples on the Fusion page using Metal. Nuke Indie 17.1v2 loaded the packaged plugin and rendered three frames. Intel hardware still needs a host test. |
| Windows x64 | Windows installer, 64-bit OFX bundle | The plugin extracted from the installer rendered on Windows using the CPU. Testing this package inside Resolve or Nuke is still pending. |
| Linux x86-64 | Tar archive with an install script, built for glibc 2.28 | The install script and installed plugin were tested on x86-64 Linux. The plugin rendered using the CPU. Testing this package inside Resolve or Nuke is still pending. |

Earlier builds ran in Resolve Studio 21.0.4 on Windows and Ubuntu 24.04, and
in Nuke Indie 17.1v2 on Ubuntu. The plugin can use CUDA on NVIDIA hardware,
Metal on macOS or its CPU renderer. Hosts must provide full-resolution float
images for the correction.

On macOS the install location is `/Library/OFX/Plugins`. On Windows it is
`Common Files\OFX\Plugins` under 64-bit Program Files. Linux defaults to
`/usr/OFX/Plugins`. To install into another Linux OFX search directory, pass
that directory to `install.sh`.

[Report a host issue](https://github.com/fabiocolor/FilmGate-Stabilizer/issues)
