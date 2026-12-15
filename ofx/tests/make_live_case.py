"""Synthetic film case with known weave for the plugin's live tracking, in the scenario format.

python3 ofx/tests/make_live_case.py NEW_DIR [edges|perforations][-middle|-saved] [rgb|rgba]
Frames: fixed scanner border, film base with perforations, dark frame surround and a picture
whose content changes every frame. The film moves by a known amount; expected.f32 is the
source moved back with the reference renderer, so a perfect measurement reproduces it.
"""
import sys
from pathlib import Path
import numpy as np
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from render import shift_sinc

def box(a, b, x):
    return np.clip(np.minimum(b, x + 1) - np.maximum(a, x), 0, None)

def frame(w, h, dx, dy, rng):
    x = np.arange(w)[None, :].astype(float); y = np.arange(h)[:, None].astype(float)
    v = np.full((h, w), 0.55)
    holes = box(20 + dx, 44 + dx, x) * sum(box(k * 60 + 10 + dy, k * 60 + 40 + dy, y) for k in range(-2, h // 60 + 3))
    v = v * (1 - holes) + 0.95 * holes
    sx = box(70 + dx, w + 100, x); v = v * (1 - sx) + 0.04 * sx
    L, R, T, B = 90 + dx, w - 60 + dx, 40 + dy, h - 40 + dy
    pic = 0.45 + 0.25 * np.sin(x / 7 + rng.uniform(0, 6)) * np.cos(y / 9 + rng.uniform(0, 6))
    cov = box(L, R, x) * box(T, B, y); v = v * (1 - cov) + pic * cov
    v[:, :6] = 0.0
    v += rng.normal(0, 0.005, v.shape)
    return np.repeat(v[..., None], 3, axis=2).astype(np.float32)

def with_alpha(f):
    return np.concatenate([f, np.ones(f.shape[:2] + (1,), np.float32)], axis=2)

out = Path(sys.argv[1]); mode = sys.argv[2] if len(sys.argv) > 2 else 'edges'
rgba = len(sys.argv) > 3 and sys.argv[3] == 'rgba'
out.mkdir(parents=True)
w, h, n = 360, 280, 16
rng = np.random.default_rng(5)
# About 0.5% of the width either way, a strong but realistic weave.
moves = [(0.0, 0.0)] + [tuple(rng.uniform(-2, 2, 2)) for _ in range(n - 1)]
src = np.stack([frame(w, h, dx, dy, rng) for dx, dy in moves])
# -middle: Reference: Automatic, which holds the framing of the middle frame.
middle = mode.endswith('-middle')
# -saved: a 1.4 project with its own Reference Frame and no Reference setting.
saved = mode.endswith('-saved')
rx, ry = moves[(n - 1) // 2] if middle else moves[3] if saved else (0.0, 0.0)
exp = np.stack([shift_sinc(f, rx - dx, ry - dy) for f, (dx, dy) in zip(src, moves)])
if rgba:
    src = np.stack([with_alpha(f) for f in src]); exp = np.stack([with_alpha(f) for f in exp])
src.tofile(out / 'source.f32'); exp.astype(np.float32).tofile(out / 'expected.f32')
times = list(range(1001, 1001 + n))
spec = [w, h, 4 if rgba else 3, n, 1, 0, 0, 0, 0, 0, 32, 0, -1, 1, 0, 1.0]
(out / 'case.txt').write_text(' '.join(map(str, spec)) + '\nOfxFieldNone OfxBitDepthFloat\n' + ' '.join(map(str, times)) + '\n')
(out / 'live.txt').write_text(f"{1 if mode.startswith('perf') else 0} 3.0 3 0.01" + (' 0 0' if middle else f' 0 0 {times[3]}' if saved else '') + '\n')
print('wrote', out, 'moves', [tuple(round(v, 2) for v in m) for m in moves[:4]], '...')
