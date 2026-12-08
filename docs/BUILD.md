# Building and testing

Run all commands from the repository root.

## Requirements

- CMake 3.16 or later and a C++17 compiler: Xcode command-line tools on macOS,
  Visual Studio 2022 on Windows, GCC or Clang on Linux.
- Python 3.9 or later with `requirements.txt` installed, for the analyzer and
  the tests.
- No CUDA toolkit is needed. The NVIDIA kernels are committed as PTX and loaded
  through the driver. The Metal shader is compiled at run time.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

On Windows use `.venv\Scripts\python.exe`.

## Build the plugin

macOS (Apple Silicon and Intel):

```sh
cmake -S ofx -B ofx/build/macos -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0
cmake --build ofx/build/macos --config Release --parallel
```

Windows or Linux:

```sh
cmake -S ofx -B ofx/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build ofx/build/native --config Release --parallel
```

The result is `FilmGateStabilizer.ofx.bundle`. Copy the whole bundle to the OFX
folder (see the [README](../README.md#install)) and restart the host.

**macOS:** CMake signs the bundle ad hoc, which is enough for your own machine.
It is not notarized.

**Linux:** build for x86-64 against the oldest glibc you intend to support.
The 1.3.0 installer targets glibc 2.28. A binary built directly on a newer
distribution can require a later glibc. Before packaging, check that the binary
survives being loaded, unloaded and exited, as Resolve's plugin scan does:

```sh
cc -O1 -o unload_test ofx/tests/unload_test.c -ldl
./unload_test ofx/build/native/FilmGateStabilizer.ofx.bundle/Contents/Linux-x86-64/FilmGateStabilizer.ofx
```

It must exit with code 0.

**CUDA kernels:** regenerate the PTX only after changing
`ofx/src/gatelock_kernels.cu`:

```sh
pip install nvidia-cuda-nvrtc-cu12
python3 ofx/tools/build_ptx.py
```

## Make an installer

Start with an empty build directory. The bundle includes both licences and a
copy of the analyzer and presets under `Contents/Resources/Analyzer`. The build
does not install Python or FFmpeg.

**macOS** uses the system's `pkgbuild`:

```sh
sh installers/macos/package.sh ofx/build/macos 1.4.0 dist
```

**Windows** uses NSIS 3. Run from a 64-bit Visual Studio developer shell with
`makensis` on the search path. Pass `-A x64` when configuring a Visual Studio
generator.

```powershell
py -3 installers/windows/package.py ofx/build/native 1.4.0 dist
```

**Linux** packages a completed x86-64 build:

```sh
sh installers/linux/package.sh ofx/build/native 1.4.0 dist
```

The scripts write to the output directory supplied as the last argument. Only
the macOS bundle has an ad hoc signature.

## Tests

Analyzer tests:

```sh
.venv/bin/python -m unittest discover -s tests -v
```

Tracking tests. These run the plugin's own measurement on synthetic film with
known weave (frame edges, perforations, a dark passage):

```sh
c++ -std=c++17 -O2 -Iofx/src ofx/tests/live_test.cpp -o live_test && ./live_test
```

`ofx/tests/live_cli.cpp` runs the same measurement on any clip piped in from
`ffmpeg`, and prints the correction of every frame.

Plugin tests. These load the built plugin in a small test host and check the
corrected pixels against the Python reference renderer, including four cases
where the plugin measures the weave itself. Use a new output folder each time.

```sh
python3 ofx/tests/run_scenarios.py --build ofx/build/macos --out outputs/scenarios
python3 ofx/tests/identity_cases.py outputs/identity
python3 ofx/tests/run_scenarios.py --build ofx/build/macos --out outputs/identity --existing
```

On a Mac, also test the Metal path with GPU buffers:

```sh
python3 ofx/tests/run_metal_scenarios.py --build ofx/build/macos --cases outputs/scenarios --out outputs/metal
```

`ofx/tests/replay_cases.py --help` replays saved cases on another machine, and
its `--cuda` option runs the CUDA cases.

Headless command-line tests. `cli_parity.py` renders real film-scan sequences
through `fgs_cli` and through the built plugin (loaded by `fgs_parity_host`) and
requires byte-identical files; `cli_contract.py` checks refusals, exit codes and
exports. Both use the standard library only; the fixtures need FFmpeg:

```sh
sh ofx/tests/make_cli_fixtures.sh outputs/cli_fixtures
python3 ofx/tests/cli_parity.py --build ofx/build/native --fixtures outputs/cli_fixtures --work outputs/cli_parity --report outputs/cli_parity/results.json
python3 ofx/tests/cli_contract.py --cli ofx/build/native/fgs_cli --sequence outputs/cli_fixtures/night/dpx10 --work outputs/cli_contract
```

## Rendering without a host

`fgs_cli` ([CLI.md](CLI.md)) runs the plugin's live tracking and shift on DPX
and EXR frames without a host.

`render.py` applies an analysis with the same windowed-sinc filter as the
plugin and writes EXR or 16-bit TIFF files. It is useful for checking results
and for batch work:

```sh
python3 render.py ANALYSIS_DIR NEW_OUTPUT_DIR --jobs 8
```

## Diagnostics

`FGS_OFX_LOG` sets the plugin's log file (`off` disables it).
`FGS_OFX_TIMING=1` adds filter timings. `GATELOCK_OFX_BACKEND=cpu` turns off Metal on
macOS, for comparison with the CPU path.

