#!/usr/bin/env python3
"""Contract checks for fgs_cli: refusals, exit codes, dry run, single frames and exports.

    python3 ofx/tests/cli_contract.py --cli BUILD/fgs_cli --sequence FIXTURES/night/dpx10 --work WORK_DIR

--sequence is a folder holding one numbered DPX sequence of at least 30 frames. The checks copy
nothing into it and never write there. Standard library only. Exit status 0 when all pass.
"""
import argparse
import csv
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

failures = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what, flush=True)
    if not ok:
        failures.append(what)


def run(cli, *args):
    r = subprocess.run([str(cli), *map(str, args), "--compact"], capture_output=True, text=True)
    try:
        summary = json.loads(r.stdout) if r.stdout.strip().startswith("{") else None
    except json.JSONDecodeError:
        summary = None
    return r.returncode, summary, r.stderr


def tree_digest(folder):
    h = hashlib.sha256()
    for p in sorted(Path(folder).iterdir()):
        h.update(p.name.encode())
        h.update(str(p.stat().st_size).encode())
        h.update(str(p.stat().st_mtime_ns).encode())
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli", required=True, type=Path)
    ap.add_argument("--sequence", required=True, type=Path)
    ap.add_argument("--work", required=True, type=Path)
    a = ap.parse_args()
    cli, seq, work = a.cli, a.sequence, a.work
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    before = tree_digest(seq)
    frames = sorted(p for p in seq.iterdir() if p.suffix.lower() == ".dpx")
    first = int(frames[0].stem.split(".")[-1])
    pick = frames[20]

    code, _, _ = run(cli, "--help")
    check(code == 0, "--help exits 0")
    r = subprocess.run([str(cli), "--list-params"], capture_output=True, text=True)
    params = json.loads(r.stdout)["params"]
    names = {p["name"] for p in params}
    check(names == {"track", "perf_side", "axes", "search", "reference", "edge_left", "edge_right", "edge_top", "edge_bottom",
                    "strength", "fill_gaps", "opaque_border", "lobes", "analysis", "matching", "offset"},
          "--list-params lists every plugin control by its plugin name")

    code, s, _ = run(cli, seq, "-o", seq)
    check(code == 2 and s and s["status"] == "error" and "input folder" in s["errors"][0], "refuses the input folder as output (exit 2)")
    code, s, _ = run(cli, seq, "-o", str(seq) + "/../" + seq.name)
    check(code == 2, "refuses the input folder written another way")
    code, s, _ = run(cli, seq, "--search", "20", "--dry-run")
    check(code == 2 and "range" in s["errors"][0], "rejects a value outside the plugin's range (exit 2)")
    code, s, _ = run(cli, seq, "--track", "sprockets", "--dry-run")
    check(code == 2, "rejects an unknown choice (exit 2)")
    code, s, _ = run(cli, seq, "--bogus", "--dry-run")
    check(code == 2, "rejects an unknown option (exit 2)")
    code, s, _ = run(cli, seq, "--frames", "1-3", "--dry-run")
    check(code == 2 and "not on disk" in s["errors"][0], "rejects target frames that are not on disk (exit 2)")
    code, s, _ = run(cli, seq)
    check(code == 2, "requires an output folder unless --dry-run or --analyze-only")

    out = work / "dry"
    code, s, _ = run(cli, seq, "-o", out, "--dry-run", "--set", "track=1", "--set", "fill_gaps=5")
    check(code == 0 and s["status"] == "dry_run" and not out.exists(), "dry run writes nothing, not even the output folder")
    check(s["params"]["track"] == "perforations" and s["params"]["fill_gaps"] == 5, "--set NAME=VALUE sets plugin controls")
    check(s["derived"]["reference_frame"] == first, "the default reference is the first frame of the clip")

    out = work / "single"
    code, s, _ = run(cli, pick, "-o", out, "--track", "perforations")
    written = sorted(p.name for p in out.iterdir())
    check(code == 0 and written == [pick.name], "a numbered file writes only that frame")
    check(s["counts"]["frames_decoded"] > 1, "a numbered file reads its neighbours for context")
    code, s, _ = run(cli, pick, "-o", out, "--track", "perforations")
    check(code == 2 and "already exist" in s["errors"][0], "never overwrites without --overwrite (exit 2)")
    code, s, _ = run(cli, pick, "-o", out, "--track", "perforations", "--overwrite")
    check(code == 0 and s["counts"]["written"] == 1, "--overwrite replaces earlier outputs")
    code, s, _ = run(cli, pick, "-o", work / "alone", "--single")
    check(code == 0 and s["counts"]["frames_decoded"] == 1 and s["clip"]["first"] == s["clip"]["last"], "--single uses the file alone")

    exports = work / "exports"
    exports.mkdir()
    code, s, _ = run(cli, seq, "--analyze-only", "--frames", f"{first}-{first + 9}", "--export-tracking", exports / "t.csv")
    rows = list(csv.DictReader(open(exports / "t.csv")))
    check(code == 0 and len(rows) == 10 and s["output"]["writes_frames"] is False, "--analyze-only measures and exports CSV")
    for name in ("t.json", "t.ofx.txt"):
        code, s, _ = run(cli, seq, "--analyze-only", "--frames", f"{first}-{first + 9}", "--export-tracking", exports / name)
        check(code == 0 and (exports / name).stat().st_size > 0, f"--export-tracking {name}")
    # The exported tracking file is applied exactly: same shifts as live tracking.
    code, live, _ = run(cli, seq, "--analyze-only", "--frames", f"{first}-{first + 9}")
    code, applied, _ = run(cli, seq, "--analyze-only", "--frames", f"{first}-{first + 9}", "--analysis", exports / "t.ofx.txt",
                           "--matching", "frame_numbers")
    same = all(abs(x["dx"] - y["dx"]) < 1e-8 and abs(x["dy"] - y["dy"]) < 1e-8 for x, y in zip(live["frames"], applied["frames"]))
    check(code == 0 and same, "an exported .ofx.txt applied with --matching frame_numbers gives the same shifts")

    code, s, _ = run(cli, seq, "-o", work / "strict", "--track", "frame_edges", "--edge-left", "off", "--edge-right", "off",
                     "--edge-top", "off", "--edge-bottom", "off", "--frames", f"{first}", "--strict")
    check(code == 3 and s["counts"]["left_unchanged"] == 1, "--strict exits 3 when frames are left unchanged")

    check(tree_digest(seq) == before, "the input folder is untouched")
    print(f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
