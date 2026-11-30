"""Edge cases for the plugin's default live tracking, in the scenario format.

python3 ofx/tests/make_live_edge_cases.py OUT_DIR
Writes one directory per case; run them with run_scenarios.py --existing or scenario_host.
Each case is a synthetic overscanned film strip (scanner border, film base with
perforations, dark frame surround, changing picture) moved by a known weave. The
expected output is the source moved back with the reference renderer.
"""
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from render import shift_sinc


def box(a, b, x):
    return np.clip(np.minimum(b, x + 1) - np.maximum(a, x), 0, None)


def frame(w, h, dx, dy, rng, border=True):
    # Geometry is proportional to a 360x280 layout so any size keeps the same film.
    sx, sy = w / 360, h / 280
    x = np.arange(w)[None, :].astype(float)
    y = np.arange(h)[:, None].astype(float)
    pic = 0.45 + 0.25 * np.sin(x / (7 * sx) + rng.uniform(0, 6)) * np.cos(y / (9 * sy) + rng.uniform(0, 6))
    if not border:  # a crop of the picture only: nothing for the plugin to follow
        v = pic + rng.normal(0, 0.005, pic.shape)
        return np.repeat(v[..., None], 3, axis=2).astype(np.float32)
    v = np.full((h, w), 0.55)
    holes = box(20 * sx + dx, 44 * sx + dx, x) * sum(
        box(k * 60 * sy + 10 * sy + dy, k * 60 * sy + 40 * sy + dy, y) for k in range(-2, int(h // (60 * sy)) + 3))
    v = v * (1 - holes) + 0.95 * holes
    surround = box(70 * sx + dx, w + 100, x)
    v = v * (1 - surround) + 0.04 * surround
    L, R, T, B = 90 * sx + dx, w - 60 * sx + dx, 40 * sy + dy, h - 40 * sy + dy
    cov = box(L, R, x) * box(T, B, y)
    v = v * (1 - cov) + pic * cov
    v[:, :max(1, int(6 * sx))] = 0.0
    v += rng.normal(0, 0.005, v.shape)
    return np.repeat(v[..., None], 3, axis=2).astype(np.float32)


def strip(w, h, n, amplitude, seed=5, border=True):
    rng = np.random.default_rng(seed)
    moves = [(0.0, 0.0)] + [tuple(rng.uniform(-amplitude, amplitude, 2) * (w / 360, h / 280)) for _ in range(n - 1)]
    src = np.stack([frame(w, h, dx, dy, rng, border) for dx, dy in moves])
    exp = np.stack([shift_sinc(f, -dx, -dy) for f, (dx, dy) in zip(src, moves)]).astype(np.float32)
    return src, exp, np.array(moves)


def write(out, name, src, exp, *, times=None, track=0, search=3.0, fill=3, tolerance=0.01, warning=-1,
          scale=1.0, markers=(), depth='OfxBitDepthFloat', mode=0, sign=1, pad=0, repeats=1, declared=0,
          extra_params=None, note=''):
    d = out / name
    d.mkdir(parents=True, exist_ok=True)
    n, h, w, c = src.shape
    if times is None:
        times = list(range(1001, 1001 + n))
    spec = [w, h, c, n, sign, pad, 0, 0, mode, 0, 32, 0, warning, repeats, declared, scale]
    (d / 'case.txt').write_text(' '.join(map(str, spec)) + f'\nOfxFieldNone {depth}\n' + ' '.join(map(str, times)) + '\n')
    (d / 'live.txt').write_text(f'{track} {search} {fill} {tolerance}\n')
    if extra_params:
        (d / 'params.json').write_text(json.dumps(extra_params) + '\n')
    for m in markers:
        (d / m).touch()
    np.asarray(src, np.float32).tofile(d / 'source.f32')
    np.asarray(exp, np.float32).tofile(d / 'expected.f32')
    return {'case': name, 'note': note}


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rec = []
    src, exp, moves = strip(360, 280, 16, 2)
    for k in (1, 2, 3):
        rec.append(write(out, f'live_short_{k}', src[:k], exp[:k], note=f'{k}-frame clip'))
    order = np.arange(15, -1, -1)
    rec.append(write(out, 'live_reverse_playback', src[order], exp[order], times=[1001 + int(i) for i in order],
                     note='frames rendered last to first'))
    perm = np.random.default_rng(3).permutation(16)
    rec.append(write(out, 'live_scrub_random', src[perm], exp[perm], times=[1001 + int(i) for i in perm],
                     note='frames rendered in random order (scrubbing)'))
    rec.append(write(out, 'live_concurrent', src, exp, markers=['concurrent'], note='all frames rendered at once on threads'))
    rec.append(write(out, 'live_repeated', src, exp, repeats=3, note='every frame rendered three times (render cache off)'))
    rec.append(write(out, 'live_declared_only', src, exp, declared=1, note='host provides only declared frames (Nuke)'))
    rec.append(write(out, 'live_perf_reverse', src[order], exp[order], times=[1001 + int(i) for i in order], track=1,
                     note='perforations, reverse playback'))
    # Timecode-style frame numbers and a negative start.
    rec.append(write(out, 'live_timecode_frames', src, exp, times=list(range(86400, 86416)), note='frames numbered from 86400'))
    # Frame 0 is inside this clip, so it is the default reference: the output lines up with it.
    ref = moves[8]
    exp0 = np.stack([shift_sinc(f, -(dx - ref[0]), -(dy - ref[1])) for f, (dx, dy) in zip(src, moves)]).astype(np.float32)
    rec.append(write(out, 'live_negative_frames', src, exp0, times=list(range(-8, 8)),
                     note='frames numbered from -8; frame 0 is the default reference'))
    # Proxy / half-resolution playback: the same film at half size.
    for scale in (0.5, 0.25):
        w, h = int(360 * scale * 2), int(280 * scale * 2)
        s2, e2, _ = strip(w, h, 16, 2)
        # Small frames (quarter-resolution proxies) measure less precisely.
        rec.append(write(out, f'live_size_{w}x{h}', s2, e2, tolerance=0.01 if w >= 360 else 0.015, note=f'{w}x{h} frame'))
    for w, h in [(361, 283), (1440, 1080), (720, 486), (2048, 858)]:
        s2, e2, _ = strip(w, h, 12, 2, seed=w)
        rec.append(write(out, f'live_size_{w}x{h}', s2, e2, note=f'{w}x{h} frame'))
    # A frame that is too small to hold the layout reasonably.
    s2, e2, _ = strip(96, 72, 12, 1, seed=9)
    rec.append(write(out, 'live_tiny_96x72', s2, e2, tolerance=0.02, note='very small frame'))
    # No weave: the plugin must not add movement.
    still, still_exp, _ = strip(360, 280, 16, 0)
    # Frame-edge measurement has a floor of about 0.1 px on a clean scan; this bounds it.
    rec.append(write(out, 'live_no_weave', still, still_exp, tolerance=0.004, note='perfectly registered scan'))
    rec.append(write(out, 'live_no_weave_perfs', still, still_exp, track=1, tolerance=0.002, note='registered scan, perforations'))
    # Picture-only crop: nothing to follow; frames must pass through with a warning.
    crop, _, _ = strip(360, 280, 8, 2, border=False)
    rec.append(write(out, 'live_no_border', crop, crop, tolerance=0.0, note='picture-only crop'))
    # Extreme settings.
    rec.append(write(out, 'live_search_min', src, exp, search=0.1, note='Search Range at its minimum'))
    rec.append(write(out, 'live_search_max', src, exp, search=15, note='Search Range at its maximum'))
    rec.append(write(out, 'live_fill_0', src, exp, fill=0, note='Fill Gaps 0'))
    rec.append(write(out, 'live_fill_12', src, exp, fill=12, note='Fill Gaps 12'))
    big, big_exp, _ = strip(360, 280, 16, 6, seed=11)
    rec.append(write(out, 'live_large_weave', big, big_exp, search=5, note='weave of about 1.7% of the width, Search Range 5%'))
    rec.append(write(out, 'live_large_weave_default_search', big, big_exp, search=2.5,
                     note='same large weave at the default Search Range'))
    # Packed images (DustBuster+ sends 8- and 16-bit).
    for depth, codes in (('OfxBitDepthByte', 255), ('OfxBitDepthShort', 65535)):
        rgba = np.concatenate([src, np.ones(src.shape[:3] + (1,), np.float32)], -1)
        q = np.round(np.clip(rgba, 0, 1) * codes) / codes
        e = np.concatenate([exp, np.ones(exp.shape[:3] + (1,), np.float32)], -1)
        rec.append(write(out, f'live_dustbuster_{depth[11:].lower()}', q, e, depth=depth, markers=['dustbuster'],
                         tolerance=0.012, note=f'packed {depth[11:]} RGBA as DustBuster+ sends it'))
    # Partly transparent alpha.
    rgba = np.concatenate([src, np.full(src.shape[:3] + (1,), .5, np.float32)], -1)
    e = np.stack([shift_sinc(f, -dx, -dy) for f, (dx, dy) in zip(rgba, moves)]).astype(np.float32)
    rec.append(write(out, 'live_half_alpha', rgba, e, note='alpha 0.5 everywhere'))
    # Bottom-up and padded buffers.
    rec.append(write(out, 'live_negative_stride', src, exp, sign=-1, pad=9, note='negative row bytes with padding'))
    (out / 'live_manifest.json').write_text(json.dumps(rec, indent=2) + '\n')
    print(f'wrote {len(rec)} live edge cases to {out}')


if __name__ == '__main__':
    main()
