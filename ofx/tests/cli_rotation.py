#!/usr/bin/env python3
"""Exercise nonzero rotation and tracking-file playback without external footage."""
import json
import math
import struct
import sys
import tempfile
from pathlib import Path

from cli_parity import run_case


def write_tilt(path, angle):
    # Mirror the analytic aperture in make_live_edge_cases.py in a 10-bit RGB DPX.
    w, h = 480, 360
    data = bytearray(2048 + 4 * w * h)
    struct.pack_into(">4sI8sI", data, 0, b"SDPX", 2048, b"V2.0", len(data))
    struct.pack_into(">II", data, 24, 1664, 384)
    struct.pack_into(">I", data, 660, 0xffffffff)
    struct.pack_into(">HHII", data, 768, 0, 1, w, h)
    struct.pack_into(">I", data, 792, 1023)
    struct.pack_into(">4BHHI", data, 800, 50, 2, 2, 10, 1, 0, 2048)
    c, s = math.cos(angle), math.sin(angle)
    for j in range(h):
        y = j + 0.5 - h / 2
        for i in range(w):
            x = i + 0.5 - w / 2
            u, v = x * c - y * s, y * c + x * s
            edge = min(1., max(0., 185.5 - abs(u))) * min(1., max(0., 135.5 - abs(v)))
            detail = 0.46 + 0.15 * math.cos(u / 4) + 0.10 * math.sin(v / 3)
            base = 0.04 + 0.006 * math.cos(u * .81) * math.sin(v * .72)
            code = round(1023 * (base + edge * detail))
            struct.pack_into(">I", data, 2048 + 4 * (j * w + i), code * ((1 << 22) + (1 << 12) + 4))
    path.write_bytes(data)


def verify(build, plugin, work):
    source = work / "source"
    source.mkdir()
    angles = [i * .002 for i in range(-6, 7)]
    for i, angle in enumerate(angles):
        write_tilt(source / f"tilt.{i:04d}.dpx", angle)
    path = work / "tilt.ofx.txt"
    live = run_case("live", "source", ["--track", "frame_edges", "--correct-rotation", "on",
                                       "--export-tracking", str(path)], build, plugin, work, work)
    if not live["ok"]:
        raise AssertionError(live)
    summary = json.loads((work / "live/cli_summary.json").read_text())
    estimated = [frame["rotation_radians"] for frame in summary["frames"]]
    error = max(abs(a - b) for a, b in zip(angles, estimated))
    # The outermost point is 300 pixels from the centre. Bound residual
    # displacement at this radius to half a pixel, including DPX quantisation.
    if len(estimated) != len(angles) or error * 300 >= 0.5:
        raise AssertionError(f"expected a sweep from -0.012 to +0.012 radians, got {estimated}")
    # Compare actual output pixels to the level frame, excluding the exposed edges.
    def interior(frame):
        data = frame.read_bytes()
        return [(struct.unpack_from(">I", data, 2048 + 4 * (y * 480 + x))[0] >> 22)
                for y in range(54, 306, 3) for x in range(69, 411, 3)]

    truth = interior(source / "tilt.0006.dpx")
    def distance(folder):
        return sum(abs(a - b) for frame in sorted(folder.glob("*.dpx")) for a, b in zip(interior(frame), truth))

    before, after = distance(source), distance(work / "live/cli")
    if after * 4 >= before:
        raise AssertionError(f"interior pixel error went from {before} to {after}")
    print(f"Interior pixel error decreased by {100 * (1 - after / before):.1f}%.")
    playback = run_case("playback", "source", ["--analysis", str(path), "--matching", "frame_numbers"],
                        build, plugin, work, work)
    if not playback["ok"]:
        raise AssertionError(playback)
    for frame in source.iterdir():
        if (work / "live/cli" / frame.name).read_bytes() != (work / "playback/cli" / frame.name).read_bytes():
            raise AssertionError(f"rotation changed on playback for {frame.name}")
    print(f"All {len(angles)} live and replayed frames match the plugin. Maximum error {error:.6f} radians.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="fgs-rotation-") as tmp:
        verify(Path(sys.argv[1]), Path(sys.argv[2]), Path(tmp))
