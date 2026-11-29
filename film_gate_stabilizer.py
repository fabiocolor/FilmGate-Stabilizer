#!/usr/bin/env python3
"""FilmGate Stabilizer: physical camera-gate weave analysis for DaVinci Resolve and Nuke.

Analyzes a video file (.mov/.mp4/.mxf) or full-resolution image sequence, tracks physical film
aperture borders without scene-content tracking, and exports:
  - FilmGateStabilizer.ofx.txt  (tracking sidecar for the FilmGate Stabilizer OFX plugin)
  - FilmGateStabilizer.nk / FilmGateStabilizer_transform.nk  (native Nuke nodes)
  - FilmGateStabilizer.setting  (native Fusion transform splines)
  - analysis.json & review.txt  (full diagnostics and review log)

Exterior-mark rotate-and-scale exports the OFX sidecar and diagnostics.
"""
from gatelock import (
    Analyzer,
    Config,
    CONFIG_ALIASES,
    export_fusion,
    export_nuke,
    export_nuke_transform,
    export_ofx,
    find_shots,
    format_polarity_header,
    is_video_path,
    iter_video_frames,
    main as _run_main,
    probe,
    probe_video,
    read_video_frame,
    side_polarity,
    solve_shots,
)


def main():
    _run_main(canonical_names=True)


if __name__ == '__main__':
    main()
