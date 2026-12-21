#!/usr/bin/env python3
"""Package the fgs_cli command-line tool for one platform as a release download.

The archive holds one folder, fgs-cli-VERSION-PLATFORM/, with the program, the
licences and the CLI guide. Entries have a fixed order, dates and permissions,
so the same inputs always give the same archive. Linux and macOS get a .tar.gz
(the program keeps its executable bit), Windows a .zip. Never uploads anything.

  python3 tools/package_cli.py --version 1.5.0 --platform linux-x86_64 \
      --program ofx/build/native/fgs_cli --output-dir dist
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NOTICES = ROOT / "installers" / "notices"
# Archive type, and the notices for the libraries linked into that program.
PLATFORMS = {
    "macos-universal": ("tar.gz", []),
    "linux-x86_64": ("tar.gz", ["zlib.txt", "linux/libcxx.txt", "linux/libcxxabi.txt", "linux/libunwind.txt"]),
    "windows-x64": ("zip", ["zlib.txt"]),
}
STAMP = 1767225600  # 2026-01-01 00:00:00 UTC


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def contents(version: str, platform: str, program: Path) -> list[tuple[str, bytes, int]]:
    exe = "fgs_cli.exe" if platform == "windows-x64" else "fgs_cli"
    files = [(exe, program, 0o755), ("LICENSE", ROOT / "LICENSE", 0o644), ("CLI.md", ROOT / "docs" / "CLI.md", 0o644)]
    files += [(f"notices/{Path(n).name}", NOTICES / n, 0o644) for n in PLATFORMS[platform][1]]
    out = [(name, path.read_bytes(), mode) for name, path, mode in files]
    if version.encode() not in out[0][1]:
        raise ValueError(f"{program} does not carry version {version}")
    readme = (f"FilmGate Stabilizer {version} command-line tool ({platform})\n\n"
              f"Run `{exe} --help` for every option, or read CLI.md.\n"
              "It needs no installation, GPU, Python or FFmpeg.\n\n"
              "SHA-256\n" + "".join(f"{digest(d)}  {n}\n" for n, d, _ in out))
    out.append(("README.txt", readme.encode(), 0o644))
    return out


def package(version: str, platform: str, program: Path, output_dir: Path) -> Path:
    kind = PLATFORMS[platform][0]
    top = f"fgs-cli-{version}-{platform}"
    target = output_dir / f"{top}.{kind}"
    files = contents(version, platform, program)
    output_dir.mkdir(parents=True, exist_ok=True)
    if kind == "zip":
        with zipfile.ZipFile(target, "x", compression=zipfile.ZIP_DEFLATED) as archive:
            for name, data, mode in files:
                entry = zipfile.ZipInfo(f"{top}/{name}", date_time=(2026, 1, 1, 0, 0, 0))
                entry.compress_type = zipfile.ZIP_DEFLATED
                entry.external_attr = (0o100000 | mode) << 16
                archive.writestr(entry, data)
    else:
        raw = io.BytesIO()
        with tarfile.open(fileobj=raw, mode="w", format=tarfile.PAX_FORMAT) as archive:
            for name, data, mode in files:
                info = tarfile.TarInfo(f"{top}/{name}")
                info.size, info.mode, info.mtime = len(data), mode, STAMP
                archive.addfile(info, io.BytesIO(data))
        with open(target, "xb") as stream, gzip.GzipFile(fileobj=stream, mode="wb", mtime=STAMP, filename="") as gz:
            gz.write(raw.getvalue())
    return target


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", required=True)
    parser.add_argument("--platform", required=True, choices=sorted(PLATFORMS))
    parser.add_argument("--program", type=Path, required=True, help="the built fgs_cli (fgs_cli.exe on Windows)")
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    target = package(args.version, args.platform, args.program, args.output_dir)
    print(f"{digest(target.read_bytes())}  {target}")


if __name__ == "__main__":
    main()
