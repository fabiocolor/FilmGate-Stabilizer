#!/usr/bin/env python3
"""Parity check: fgs_cli against the FilmGate Stabilizer plugin binary.

For each case, fgs_cli renders the target frames; then fgs_parity_host renders the same frames
through the built plugin (FilmGateStabilizer.ofx) with the same settings and the same frame files,
and writes them with the same encoder. The two output folders must match byte for byte, and the
corrections fgs_cli reports must match the plugin's own log line for every frame.

    python3 ofx/tests/cli_parity.py --build BUILD_DIR --fixtures FIXTURE_DIR --work WORK_DIR [--plugin PATH]
                                    [--report results.json] [--case NAME ...]

BUILD_DIR holds fgs_cli, fgs_parity_host and FilmGateStabilizer.ofx.bundle (or pass --plugin).
FIXTURE_DIR holds the sequences named in CASES (made by make_cli_fixtures.sh from the film
examples). Standard library only. Exit status 0 when every case matches.
"""
import argparse
import filecmp
import hashlib
import json
import math
import os
import re
import subprocess
import sys
import time
from pathlib import Path

# name, input (relative to the fixtures), fgs_cli arguments
CASES = [
    ("night-defaults", "night/dpx10", ["--frames", "86400-86410,86459,86510-86519"]),
    ("muralla-defaults", "muralla/dpx10", ["--frames", "86400-86412,86445-86449,86494-86495"]),
    ("rightedge-defaults", "rightedge/dpx10", ["--frames", "86450-86468"]),
    ("night-rotation", "night/dpx10", ["--correct-rotation", "on", "--frames", "86400-86415"]),
    ("night-upper", "night/dpx10", ["--frame-line", "upper", "--perf-side", "left", "--frames", "86423-86433"]),
    ("night-lower", "night/dpx10", ["--frame-line", "lower", "--frames", "86454-86465"]),
    ("night-custom", "night/dpx10", ["--track", "custom_region", "--region1-mode", "horizontal",
                                     "--region1-size", "12", "--region1-y", "92.5", "--region2-mode", "automatic",
                                     "--region2-size", "14", "--correct-rotation", "on", "--frames", "86400-86410"]),
    ("night-edges-dpx10", "night/dpx10", ["--track", "frame_edges", "--frames", "86410-86440"]),
    ("night-perfs-dpx10-all", "night/dpx10", ["--track", "perforations"]),
    ("muralla-perfs-dpx10", "muralla/dpx10", ["--track", "perforations", "--search", "5", "--fill-gaps", "6",
                                              "--reference", "86430", "--frames", "86420-86450"]),
    ("muralla-edges-dpx10", "muralla/dpx10", ["--track", "frame_edges", "--frames", "86400-86430"]),
    ("rightedge-edges-options", "rightedge/dpx10", ["--track", "frame_edges", "--axes", "horizontal", "--strength", "0.75", "--lobes", "16",
                                                    "--edge-bottom", "off", "--frames", "86450-86480"]),
    ("rightedge-perfs-right-missing", "rightedge/dpx10", ["--track", "perforations", "--perf-side", "right",
                                                          "--frames", "86400-86405"]),
    ("night-edges-exr-half-zip", "night/exr_half", ["--track", "frame_edges"]),
    ("night-perfs-exr-float-none", "night/exr_float", ["--track", "perforations"]),
    ("muralla-edges-dpx16-transparent-border", "muralla/dpx16", ["--track", "frame_edges", "--opaque-border", "off", "--search", "4"]),
    ("muralla-perfs-dpx10-to-exr-float", "muralla/dpx10", ["--track", "perforations", "--format", "exr",
                                                           "--exr-pixel-type", "float", "--frames", "86440-86460"]),
    ("rightedge-exr-half-to-dpx10", "rightedge/exr_half", ["--format", "dpx", "--frames", "86400-86420"]),
    ("night-single-frame-with-context", "night/dpx10/night.0086420.dpx", ["--track", "perforations"]),
    ("night-clip-range-start", "night/dpx10", ["--clip-range", "86430-86470", "--frames", "86430-86440", "--fill-gaps", "0"]),
    ("night-vertical-only-ref-outside", "night/dpx10", ["--axes", "vertical", "--reference", "0", "--frames", "86500-86519"]),
    # Tracking file written by fgs_cli itself, applied with Use Frame Numbers (filled in below).
    ("night-tracking-file-frame-numbers", "night/dpx10", ["--analysis", "{export}", "--matching", "frame_numbers",
                                                          "--frames", "86400-86430"]),
    # Correct Frame Size: a vertical scale about the middle of the frame, in the same resample.
    ("night-frame-size", "night/dpx10", ["--frame-size", "on", "--frames", "86400-86430"]),
    ("muralla-frame-size-edges", "muralla/dpx10", ["--frame-size", "on", "--track", "frame_edges", "--frames", "86400-86430"]),
    # Version-4 tracking file (an affine map per frame, as scenelock.py writes), made below.
    ("night-affine-tracking-file", "night/dpx10", ["--analysis", "{affine}", "--matching", "frame_numbers",
                                                   "--frames", "86400-86430"]),
]


def write_affine_file(path, first, count, width, height):
    """A version-4 tracking file with a different small shift, rotation, stretch and shear on every frame."""
    px, py = 0.5 * (width - 1), 0.5 * (height - 1)
    lines = ["film-gate-stabilizer-ofx 4", "# written by cli_parity.py", f"size {width} {height}", "border_tone dark",
             f"gate 0 0 {width} {height}", f"centers 0.000000 {width:.6f} 0.000000 {height:.6f}", "probe_radius 24",
             f"frames {count}", f"pivot {px:.12g} {py:.12g}"]
    for k in range(count):
        t = 0.008 * math.sin(0.9 * k)
        sx, sy, shear = 1 + 0.012 * math.sin(0.5 * k + 1), 1 + 0.015 * math.cos(0.7 * k), 0.006 * math.sin(1.3 * k)
        a11, a12 = sx * math.cos(t), -math.sin(t) + shear
        a21, a22 = math.sin(t), sy * math.cos(t)
        dx, dy = 3.7 * math.sin(0.8 * k), 2.9 * math.cos(1.1 * k)
        lines.append(f"{first + k} {first + k} {dx:.9f} {dy:.9f} 1 nan nan nan nan {a11:.12g} {a12:.12g} {a21:.12g} {a22:.12g}")
    path.write_text("\n".join(lines) + "\n")

CHOICES = {
    "track": {"frame_edges": 0, "perforations": 1, "automatic": 2, "custom_region": 3},
    "perf_side": {"left": 0, "right": 1, "automatic": 2},
    "correct_rotation": {"off": 0, "on": 1},
    "frame_size": {"off": 0, "on": 1},
    "frame_line": {"automatic": 0, "upper": 1, "lower": 2},
    "reference_mode": {"automatic": 0, "choose_frame": 1},
    "region1_mode": {"automatic": 0, "feature": 1, "horizontal": 2, "vertical": 3},
    "region2_mode": {"off": 0, "automatic": 1, "feature": 2, "horizontal": 3, "vertical": 4},
    "axes": {"both": 0, "horizontal": 1, "vertical": 2},
    "matching": {"image": 0, "frame_numbers": 1},
}
DOUBLES = {"search", "strength", "region1_x", "region1_y", "region1_size", "region2_x", "region2_y", "region2_size"}


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def sequence_files(pattern, first, last):
    """Frame files of `pattern` (dir/name.%07d.ext) between first and last."""
    directory, name = os.path.split(pattern)
    m = re.fullmatch(r"(.*)%0(\d+)d(.*)", name)
    if not m:
        return {}
    prefix, pad, suffix = m.group(1), int(m.group(2)), m.group(3)
    rx = re.compile(re.escape(prefix) + r"(\d+)" + re.escape(suffix) + r"\Z")
    out = {}
    for entry in os.listdir(directory):
        mm = rx.match(entry)
        if mm and (len(mm.group(1)) == pad or (len(mm.group(1)) > pad and mm.group(1)[0] != "0")):
            n = int(mm.group(1))
            if first <= n <= last:
                out[n] = os.path.join(directory, entry)
    return out


def manifest(summary, out_dir, defaults=False):
    p = summary["params"]
    lines = ["defaults"] if defaults else []
    for name, value in p.items():
        if name in CHOICES:
            lines.append(f"param {name} int {CHOICES[name][value]}")
        elif isinstance(value, bool):
            lines.append(f"param {name} int {int(value)}")
        elif name == "analysis":
            lines.append("param analysis string " + (value or ""))
        elif name in DOUBLES:
            lines.append(f"param {name} double {value!r}")
        else:
            lines.append(f"param {name} int {int(value)}")
    clip = summary["clip"]
    lines.append(f"range {clip['first']} {clip['last']}")
    for n, path in sorted(sequence_files(summary["input"]["pattern"], clip["first"], clip["last"]).items()):
        lines.append(f"frame {n} {path}")
    for f in summary["frames"]:
        lines.append(f"target {f['frame']}")
    out = summary["output"]
    exr_type = 2 if out.get("pixel_type") == "float" else 1
    compression = {"none": 0, "zips": 2, "zip": 3}.get(out.get("compression", "zip"), 3)
    bits = int(out.get("bit_depth", "10-bit").split("-")[0]) if out["format"] == "dpx" else 10
    lines.append(f"output {json.dumps(str(out_dir), ensure_ascii=False)} {out['format']} {exr_type} {compression} {bits}")
    return "\n".join(lines) + "\n"


def plugin_corrections(log_path):
    out = {}
    rx = re.compile(r"live: frame (-?\d+) correction ([+-]\d+\.\d+) ([+-]\d+\.\d+) px")
    if os.path.exists(log_path):
        for line in open(log_path, encoding="utf-8", errors="replace"):
            m = rx.search(line)
            if m:
                out[int(m.group(1))] = (m.group(2), m.group(3))
    return out


def run_case(name, rel_input, args, build, plugin, fixtures, work):
    cli = build / "fgs_cli"
    host = build / "fgs_parity_host"
    case_dir = work / name
    cli_out, plugin_out = case_dir / "cli", case_dir / "plugin"
    case_dir.mkdir(parents=True)
    summary_path = case_dir / "cli_summary.json"
    cmd = [str(cli), str(fixtures / rel_input), "-o", str(cli_out), "--json", str(summary_path), "--quiet", "--compact"] + args
    started = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True)
    cli_seconds = time.time() - started
    if r.returncode != 0:
        return {"case": name, "ok": False, "reason": f"fgs_cli exit {r.returncode}: {r.stderr.strip()[-400:]}"}
    summary = json.loads(summary_path.read_text())
    manifest_path = case_dir / "manifest.txt"
    manifest_path.write_text(manifest(summary, plugin_out, defaults=name.endswith("-defaults")))
    log_path = case_dir / "plugin.log"
    env = dict(os.environ, FGS_OFX_LOG=str(log_path))
    started = time.time()
    h = subprocess.run([str(host), str(plugin), str(manifest_path)], capture_output=True, text=True, env=env)
    host_seconds = time.time() - started
    if h.returncode != 0:
        return {"case": name, "ok": False, "reason": f"parity host exit {h.returncode}: {(h.stderr or h.stdout).strip()[-400:]}"}
    files = sorted(p.name for p in cli_out.iterdir())
    plugin_files = sorted(p.name for p in plugin_out.iterdir())
    identical, different = 0, []
    for f in files:
        if f in plugin_files and filecmp.cmp(cli_out / f, plugin_out / f, shallow=False):
            identical += 1
        else:
            different.append(f)
    missing = sorted(set(plugin_files) ^ set(files))
    logged = plugin_corrections(log_path)
    correction_mismatch = []
    live = summary["derived"]["mode"] == "live" and summary.get("tracking", {}).get("usable", False)
    for f in summary["frames"]:
        if not live:
            continue
        want = logged.get(f["frame"])
        got = ("%+.3f" % f["dx"], "%+.3f" % f["dy"])
        # The plugin logs to 3 decimals; compare as numbers so -0.000 equals +0.000.
        if want is None or tuple(float(v) for v in want) != tuple(float(v) for v in got):
            correction_mismatch.append({"frame": f["frame"], "cli": got, "plugin": want})
    dx = [f["dx"] for f in summary["frames"]]
    dy = [f["dy"] for f in summary["frames"]]
    ok = not different and not missing and not correction_mismatch and identical == len(summary["frames"])
    return {
        "case": name,
        "ok": ok,
        "input": rel_input,
        "cli_args": args,
        "input_description": summary["input"]["description"],
        "output": summary["output"],
        "tracking_status": summary.get("tracking", {}).get("status"),
        "targets": len(summary["frames"]),
        "identical_files": identical,
        "different_files": different[:10],
        "missing_files": missing[:10],
        "corrections_checked": sum(1 for f in summary["frames"] if f["frame"] in logged),
        "correction_mismatches": correction_mismatch[:10],
        "dx_range_px": [min(dx), max(dx)],
        "dy_range_px": [min(dy), max(dy)],
        "cli_warnings": summary["warnings"],
        "plugin_host": h.stdout.strip(),
        "cli_seconds": round(cli_seconds, 2),
        "plugin_seconds": round(host_seconds, 2),
        "output_sha256_first": sha256(cli_out / files[0]) if files else None,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", required=True, type=Path)
    ap.add_argument("--fixtures", required=True, type=Path)
    ap.add_argument("--work", required=True, type=Path)
    ap.add_argument("--plugin", type=Path)
    ap.add_argument("--report", type=Path)
    ap.add_argument("--case", action="append")
    a = ap.parse_args()
    plugin = a.plugin or next(a.build.glob("FilmGateStabilizer.ofx.bundle/Contents/*/FilmGateStabilizer.ofx"), None)
    if plugin is None:
        plugin = a.build / "FilmGateStabilizer.ofx"
    if a.report and (a.report.exists() or a.report.is_symlink() or a.fixtures.resolve() in a.report.resolve().parents):
        ap.error("--report must be a new file outside the fixtures")
    if a.work.exists() and any(a.work.iterdir()):
        ap.error("--work must be a new or empty folder")
    a.work.mkdir(parents=True, exist_ok=True)
    export = a.work / "night-perfs-tracking.ofx.txt"
    # A tracking file for the tracking-file case, written by fgs_cli itself.
    subprocess.run([str(a.build / "fgs_cli"), str(a.fixtures / "night/dpx10"), "--track", "perforations", "--analyze-only",
                    "--export-tracking", str(export), "--quiet", "--compact"], check=True, capture_output=True)
    affine = a.work / "night-affine.ofx.txt"
    night = json.loads(subprocess.run([str(a.build / "fgs_cli"), str(a.fixtures / "night/dpx10"), "--dry-run", "--quiet", "--compact"],
                                      check=True, capture_output=True, text=True).stdout)["input"]
    write_affine_file(affine, night["first"], night["count"], night["width"], night["height"])
    results = []
    for name, rel, args in CASES:
        if a.case and name not in a.case:
            continue
        args = [x.replace("{export}", str(export)).replace("{affine}", str(affine)) for x in args]
        res = run_case(name, rel, args, a.build, plugin, a.fixtures, a.work)
        results.append(res)
        status = "MATCH" if res["ok"] else "DIFFER"
        detail = res.get("reason") or f"{res['identical_files']}/{res['targets']} files identical, corrections checked {res['corrections_checked']}"
        print(f"{status:6} {name}: {detail}", flush=True)
    report = {
        "plugin": str(plugin),
        "plugin_sha256": sha256(plugin),
        "cli_sha256": sha256(next(p for p in (a.build / "fgs_cli", a.build / "fgs_cli.exe") if p.is_file())),
        "date": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "all_match": bool(results) and all(r["ok"] for r in results),
        "cases": results,
    }
    if a.report:
        a.report.write_text(json.dumps(report, indent=2) + "\n")
    print("ALL MATCH" if report["all_match"] else "MISMATCH", flush=True)
    return 0 if report["all_match"] else 1


if __name__ == "__main__":
    sys.exit(main())
