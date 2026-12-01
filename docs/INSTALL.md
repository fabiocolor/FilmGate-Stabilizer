# Install FilmGate Stabilizer

Each installer adds the **FilmGate Stabilizer** OFX plugin (plus the optional
command-line analyzer and presets inside the bundle) for DaVinci Resolve, Nuke,
Natron, DustBuster+ and other OFX hosts. Close your host application before
installing, then reopen it.

The installers are not signed. I don't pay for an Apple Developer ID or a
Windows code-signing certificate, so macOS and Windows will warn you the first
time. The steps below get past those warnings. If you prefer, you can check the
download against `SHA256SUMS.txt` from the same release, or build the plugin
yourself ([BUILD.md](BUILD.md)).

Downloads are on the
[releases page](https://github.com/fabiocolor/FilmGate-Stabilizer/releases).

## macOS

1. Download `FilmGateStabilizer-1.4.0-macos.zip` and unzip it (or download
   `FilmGateStabilizer-1.4.0-macOS.pkg` directly).
2. Open `FilmGateStabilizer-1.4.0-macOS.pkg`.
3. macOS will say it can't check the package for malicious software. Close that
   message and allow it:
   - **macOS 15 and later:** open System Settings → Privacy & Security, scroll
     down to the message about the package and click **Open Anyway**. Confirm
     with your password.
   - **macOS 14 and earlier:** right-click (or Control-click) the package in
     Finder, choose **Open**, then **Open** again.
4. Follow the installer. Upgrading over an older version replaces the bundle
   in place.

From Terminal you can also remove the quarantine flag first, then open the
package normally:

```sh
xattr -dr com.apple.quarantine ~/Downloads/FilmGateStabilizer-1.4.0-macOS.pkg
open ~/Downloads/FilmGateStabilizer-1.4.0-macOS.pkg
```

Only do this for a file you downloaded from this repository's releases page.

Installed to: `/Library/OFX/Plugins/FilmGateStabilizer.ofx.bundle`

Uninstall: delete `/Library/OFX/Plugins/FilmGateStabilizer.ofx.bundle` (needs
an administrator password).

## Windows

1. Download `FilmGateStabilizer-1.4.0-windows-x64.exe` (or
   `FilmGateStabilizer-1.4.0-windows-x64.zip` and extract it).
2. Run the setup program. It needs administrator rights, because the OFX folder
   is shared by all users.
3. SmartScreen will show "Windows protected your PC". Click **More info**, then
   **Run anyway**.

Installed to:
`C:\Program Files\Common Files\OFX\Plugins\FilmGateStabilizer.ofx.bundle`

Uninstall: Settings → Apps → FilmGate Stabilizer → Uninstall.

### DustBuster+ 15 on Windows

DustBuster+ uses an explicit OFX whitelist. Open **Configuration → General**,
enable **OFX plugins**, click **Edit OFX whitelist**, and add:

- `FilmGateStabilizer` under `[bundles]`
- `com.fabiocolor.filmgatestabilizer` under `[plugins]`

Restart DustBuster+ and choose **FabioColor → FilmGate Stabilizer** in the
filter menu.

## Linux

```sh
tar -xzf FilmGateStabilizer-1.4.0-linux-x86_64.tar.gz
cd FilmGateStabilizer-1.4.0-linux-x86_64
sudo ./install.sh
```

Installed to: `/usr/OFX/Plugins/FilmGateStabilizer.ofx.bundle`. DaVinci Resolve
looks there, so use `sudo` for Resolve.

To install into another folder without `sudo`:

```sh
./install.sh "$HOME/OFX/Plugins"
```

Then start your host with `OFX_PLUGIN_PATH="$HOME/OFX/Plugins"`.

Uninstall: `sudo rm -rf /usr/OFX/Plugins/FilmGateStabilizer.ofx.bundle` (or
remove the custom directory you installed into).

## Manual installation

Copy the whole `FilmGateStabilizer.ofx.bundle` folder into your OFX plugin
folder:

| System | OFX plugin folder |
| --- | --- |
| macOS | `/Library/OFX/Plugins/` |
| Windows | `C:\Program Files\Common Files\OFX\Plugins\` |
| Linux | `/usr/OFX/Plugins/` |

Most hosts also read any folder listed in the `OFX_PLUGIN_PATH` environment
variable. On macOS, if you copied the bundle from a download, run
`xattr -dr com.apple.quarantine` on it before starting the host.

## Upgrading from 1.3

Install 1.4 directly over 1.3. Saved projects from 1.3 and existing
`FilmGateStabilizer.ofx.txt` (or legacy `GateLock.ofx.txt`) tracking files keep
working without changes.

## Requirements

- macOS 12 or later (Apple Silicon or Intel universal binary), Windows 10/11
  x64, or Linux x86-64 with glibc 2.28 or newer (Rocky/Alma Linux 8 and later,
  Ubuntu 20.04 and later).
- GPU acceleration uses Apple Metal on macOS or NVIDIA CUDA on Windows/Linux
  (no CUDA toolkit install required — the PTX kernels are embedded and loaded
  through the NVIDIA driver). Systems without Metal or an NVIDIA GPU use the
  multi-threaded CPU fallback automatically.
- No Python or FFmpeg installation is needed to use the OFX plugin. Python 3.9+
  and the packages in `requirements.txt` are only needed if you run the
  optional command-line analyzer.

## Licences

FilmGate Stabilizer is licensed under the MIT licence ([LICENSE](../LICENSE)).
The OpenFX headers are under BSD 3-Clause
([ofx/vendor/openfx/LICENSE.md](../ofx/vendor/openfx/LICENSE.md)). Both notices
are installed inside `Contents/Resources/` and attached to each release.
