# Checking the command line against the plugin

Version 1.5.0 was tested on 21 December 2026 with the released Windows x64,
macOS and Linux x86-64 builds. The [build guide](BUILD.md)
explains how to run the checks. The [command-line guide](CLI.md) covers
settings, file formats and limits.

## Film scans

The test host loads the compiled OFX module, describes its controls, supplies
source frames and renders the requested targets on the CPU. The command line
reads the same frames with the same clip range and settings. The three default cases
read all 27 controls from the plugin descriptor and compare them with the
command-line defaults before rendering. Both paths use
the same image decoder and encoder. Each target must produce an identical
file in both output folders. The test also compares live translations with
the plugin log at its precision of 0.001 pixels.

| Test | Result |
| --- | --- |
| Three examples from this repository, 25 cases | All 669 files matched on Windows, macOS and Linux |
| Live translations with a usable measurement | All 601 log comparisons matched |
| Four additional scans at 1440 × 1080, 2048 × 1556 and 2368 × 1712 (15 December candidate) | All 72 files matched |
| Input protection, parameter handling, dry runs, exports and exit status | All 36 checks passed on Windows, macOS and Linux |

The first 22 cases cover automatic and manual tracking, frame edges, perforations,
custom regions, rotation, selecting a frame line, changing axes and strength,
limited clip ranges and using a tracking file. Formats include 10- and 16-bit
DPX, half- and full-precision OpenEXR and conversions in both directions.
Of their 576 files, the 37 without a live comparison comprise 31 tracking-file
frames and six frames passed through when the selected row of perforations
was missing.

The other three cases cover **Correct Frame Size** on two scans, one of which
scales all 31 target frames (by 0.05% to 0.41%), and a version-4 tracking file
with a different shift, rotation, stretch and shear on every frame. Their 93
files matched, and so did the 62 live translations.

On Linux the plugin under test was the one unpacked from the release archive.
On Windows and macOS it was the module that went into the installer. The
additional scans were checked on the 15 December candidate only, with nine
target frames per scan at each of two settings. Recreating those checks
requires separate full-resolution scans.

## Rotation and playback

The CTest case `cli_rotation` produces 13 known angles from −0.012 to +0.012
radians, exports the corrections, and applies them again using frame numbers.
Each replay must reproduce its live render. The test also checks that the
interior picture matches the level frame more closely after correction and
that the maximum residual rotation at the image corners is below half a pixel.

This check passed with the Windows x64, macOS Apple silicon and Linux x86-64
modules. The synthetic target uses 10-bit RGB DPX at 480 × 360. The largest
angular error on Linux was 0.001040 radians, or 0.312 pixels at a corner.

Two more runs place both tracking regions on the left edge or both at the
top. The target rotates without translating. On Linux the largest shift
at the picture centre was 0.115 pixels for the left pair and 0.081 pixels
for the top pair. All 26 replayed frames matched the live renders exactly.

These results cover the tested CPU renders. See [host compatibility](TESTED.md)
for separate Metal, CUDA and application tests.
