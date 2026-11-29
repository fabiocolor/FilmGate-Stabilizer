"""Wrap the Win64 OFX bundle in a machine-wide NSIS installer."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("build", type=Path)
parser.add_argument("version")
parser.add_argument("out", type=Path)
parser.add_argument("--makensis", default="makensis")
args = parser.parse_args()
bundle = (args.build / "FilmGateStabilizer.ofx.bundle").resolve()
if not (bundle / "Contents/Win64/FilmGateStabilizer.ofx").is_file():
    parser.error("Win64 OFX binary is missing")
args.out.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory() as temp:
    manifest = Path(temp) / "analyzer-files.nsh"
    paths = sorted((bundle / "Contents/Resources/Analyzer").rglob("*"))
    with manifest.open("w", encoding="utf-8") as output:
        for path in paths:
            if path.is_file():
                relative = str(path.relative_to(bundle).as_posix()).replace("/", "\\")
                output.write(f'Delete "$OUTDIR\\{relative}"\n')
    notices = Path(temp) / "Runtime-licences.txt"
    with notices.open("w", encoding="utf-8") as output:
        for notice in sorted((Path(__file__).resolve().parents[1] / "notices/windows").glob("*.txt")):
            output.write(f"{notice.stem}\n\n{notice.read_text(encoding='utf-8')}\n\n")
    flag = "/D" if os.name == "nt" else "-D"
    defines = {"VERSION": args.version, "BUNDLEDIR": bundle, "OUTDIR": args.out.resolve(), "FILELIST": manifest, "NOTICES": notices}
    subprocess.run([args.makensis, *(f"{flag}{k}={v}" for k, v in defines.items()),
                    str(Path(__file__).with_name("package.nsi").resolve())], check=True)
