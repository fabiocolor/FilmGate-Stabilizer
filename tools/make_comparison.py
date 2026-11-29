#!/usr/bin/env python3
"""Make before/after material from an original clip and its stabilized render.

    python3 tools/make_comparison.py ORIGINAL STABILIZED OUT_PREFIX \
        --start 120 --frames 60 [--slice-x 1024] [--slice-y 700] [--log]

Writes:
  OUT_PREFIX.gif         original and stabilized side by side, looping
  OUT_PREFIX-slice.png   time slice: one pixel column (and/or row) per frame,
                         original above, stabilized below. Gate weave shows as
                         a wavy line; a steady picture gives straight lines.

Both inputs must have the same size and frame numbering. --log applies a simple
display contrast for log scans (Cineon, ACEScct), identical on both sides.
Needs ffmpeg and ffprobe on PATH.
"""
import argparse
import json
import subprocess

import cv2
import numpy as np


def probe(path):
    out = subprocess.check_output(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                                   'stream=width,height,r_frame_rate', '-of', 'json', path])
    s = json.loads(out)['streams'][0]
    return s['width'], s['height'], s['r_frame_rate']


def frames(path, start, count, width, height):
    """Yield float32 RGB frames in 0..1, decoded at 16 bits."""
    cmd = ['ffmpeg', '-nostdin', '-v', 'error', '-i', path, '-vf', f'select=gte(n\\,{start})', '-vsync', '0',
           '-frames:v', str(count), '-f', 'rawvideo', '-pix_fmt', 'rgb48le', '-']
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    size = width * height * 6
    while True:
        buf = proc.stdout.read(size)
        if len(buf) < size:
            break
        yield np.frombuffer(buf, '<u2').reshape(height, width, 3).astype(np.float32) / 65535
    proc.wait()


def display(img, lo, hi, log):
    if log:
        img = np.clip((img - lo) / (hi - lo), 0, 1) ** 1.1
    return np.clip(img * 255 + 0.5, 0, 255).astype(np.uint8)


def label(img, text):
    cv2.putText(img, text, (14, 34), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (0, 0, 0), 4, cv2.LINE_AA)
    cv2.putText(img, text, (14, 34), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (255, 255, 255), 2, cv2.LINE_AA)
    return img


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('original')
    ap.add_argument('stabilized')
    ap.add_argument('out')
    ap.add_argument('--start', type=int, default=0)
    ap.add_argument('--frames', type=int, default=60)
    ap.add_argument('--panel-width', type=int, default=400, help='width of each side of the GIF')
    ap.add_argument('--gif-fps', default=None, help='GIF frame rate (default: source rate)')
    ap.add_argument('--slice-x', type=int, default=None, help='column for the vertical time slice')
    ap.add_argument('--slice-y', type=int, default=None, help='row for the horizontal time slice')
    ap.add_argument('--slice-frames', type=int, default=None, help='frames in the time slice (default: --frames)')
    ap.add_argument('--slice-range', default=None,
                    help='a,b: only rows a..b of the column slice (or columns a..b of the row slice), enlarged')
    ap.add_argument('--log', action='store_true', help='display contrast for log scans')
    ap.add_argument('--crop', default=None, help='x0,y0,x1,y1 region shown in the GIF (default: whole frame)')
    a = ap.parse_args()

    w, h, rate = probe(a.original)
    if probe(a.stabilized)[:2] != (w, h):
        raise SystemExit('original and stabilized clips differ in size')
    first = next(frames(a.original, a.start, 1, w, h))
    lo, hi = (np.percentile(first, 1), np.percentile(first, 99.5)) if a.log else (0, 1)
    x0, y0, x1, y1 = map(int, a.crop.split(',')) if a.crop else (0, 0, w, h)
    pw = a.panel_width
    ph = round((y1 - y0) * pw / (x1 - x0) / 2) * 2

    gif = subprocess.Popen(['ffmpeg', '-nostdin', '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24',
                            '-video_size', f'{pw * 2 + 8}x{ph}', '-framerate', a.gif_fps or rate, '-i', '-',
                            '-vf', 'split[s0][s1];[s0]palettegen=max_colors=128:stats_mode=full[p];'
                            '[s1][p]paletteuse=dither=sierra2_4a', '-loop', '0', a.out + '.gif'],
                           stdin=subprocess.PIPE)
    r0, r1 = map(int, a.slice_range.split(',')) if a.slice_range else (0, None)
    n_slice = a.slice_frames or a.frames
    cols = {'before': [], 'after': []}
    rows = {'before': [], 'after': []}
    pairs = zip(frames(a.original, a.start, max(a.frames, n_slice), w, h),
                frames(a.stabilized, a.start, max(a.frames, n_slice), w, h))
    for i, (b, s) in enumerate(pairs):
        if i < a.frames:
            sides = []
            for img, text in ((b, 'Original'), (s, 'Stabilized')):
                small = cv2.resize(img[y0:y1, x0:x1], (pw, ph), interpolation=cv2.INTER_AREA)
                sides.append(label(display(small, lo, hi, a.log), text))
            gap = np.zeros((ph, 8, 3), np.uint8)
            gif.stdin.write(np.hstack([sides[0], gap, sides[1]]).tobytes())
        if i < n_slice:
            for key, img in (('before', b), ('after', s)):
                if a.slice_x is not None:
                    cols[key].append(img[r0:r1, a.slice_x - 1:a.slice_x + 2].mean(axis=1))
                if a.slice_y is not None:
                    rows[key].append(img[a.slice_y - 1:a.slice_y + 2, r0:r1].mean(axis=0))
    gif.stdin.close()
    gif.wait()

    panels = []
    for series in (cols, rows):
        for key in ('before', 'after'):
            if not series[key]:
                continue
            strip = np.stack(series[key], axis=1)
            # Each frame becomes a 3-pixel-wide column. Short ranges are enlarged so
            # that a pixel of weave stays visible; long ones are reduced to 600 px.
            height = strip.shape[0] * max(1, 600 // strip.shape[0]) if a.slice_range else 600
            strip = cv2.resize(strip, (strip.shape[1] * 3, height),
                               interpolation=cv2.INTER_NEAREST if height >= strip.shape[0] else cv2.INTER_AREA)
            panels.append(label(display(strip, lo, hi, a.log), 'Original' if key == 'before' else 'Stabilized'))
    if panels:
        width = max(p.shape[1] for p in panels)
        spacer = np.full((10, width, 3), 255, np.uint8)
        out = []
        for p in panels:
            out += [np.pad(p, ((0, 0), (0, width - p.shape[1]), (0, 0))), spacer]
        cv2.imwrite(a.out + '-slice.png', cv2.cvtColor(np.vstack(out[:-1]), cv2.COLOR_RGB2BGR))


if __name__ == '__main__':
    main()
