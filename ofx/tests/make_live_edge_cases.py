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
          extra_params=None, note='', automatic=False):
    d = out / name
    d.mkdir(parents=True, exist_ok=True)
    n, h, w, c = src.shape
    if times is None:
        times = list(range(1001, 1001 + n))
    spec = [w, h, c, n, sign, pad, 0, 0, mode, 0, 32, 0, warning, repeats, declared, scale]
    (d / 'case.txt').write_text(' '.join(map(str, spec)) + f'\nOfxFieldNone {depth}\n' + ' '.join(map(str, times)) + '\n')
    if extra_params is not None:
        changes = ''.join(f'{key} {value}\n' for key, value in extra_params.items())
        (d / 'controls.txt').write_text(f'{tolerance}\n' + changes)
    else:
        options = ' 2 0' if automatic else ''
        (d / 'live.txt').write_text(f'{track} {search} {fill} {tolerance}{options}\n')
    for m in markers:
        (d / m).touch()
    np.asarray(src, np.float32).tofile(d / 'source.f32')
    np.asarray(exp, np.float32).tofile(d / 'expected.f32')
    return {'case': name, 'note': note}


def rotation_target():
    # A rigid aperture rocks around the frame centre. The middle image is level.
    # Use an analytic target with texture, so ignoring rotation visibly fails.
    w, h = 480, 360
    y, x = np.mgrid[:h, :w] + 0.5
    x -= w / 2
    y -= h / 2

    def tilted(angle):
        u, v = x * np.cos(angle) - y * np.sin(angle), y * np.cos(angle) + x * np.sin(angle)
        aperture = box(-185, 185, u - 0.5) * box(-135, 135, v - 0.5)
        detail = 0.46 + 0.15 * np.cos(u / 4) + 0.10 * np.sin(v / 3)
        # Add texture to the film base. A flat surround is digital padding.
        base = 0.04 + 0.006 * np.cos(u * 0.81) * np.sin(v * 0.72)
        rgb = (base + aperture * detail).astype(np.float32)
        return np.stack([rgb, rgb, rgb, np.ones_like(rgb)], axis=2)

    angles = np.linspace(-0.012, 0.012, 13)
    rock = np.stack([tilted(angle) for angle in angles])
    level = np.repeat(tilted(0)[None], len(rock), axis=0)
    return rock, level


def paired_perforations(out):
    """Both axes move at once. The two frame lines can slope across the scan."""
    records = []
    w, h = 800, 600
    x = np.arange(w, dtype=float)[None, :]
    y = np.arange(h, dtype=float)[:, None]
    moves = [(4, 3), (-15, 6), (12, -3), (1, -11), (-4, 7), (-14, 4), (0, 0),
             (8, -3), (16, 4), (-16, -2), (-6, 8), (4, -2), (2, 9)]
    for kind in ('paired_motion', 'tilted_lines', 'missing_row'):
        source, expected = [], []
        for index, (dx, dy) in enumerate(moves):
            u, v = x - dx, y - dy
            holes = (box(22, 72, u) + box(w-72, w-22, u)) * box(25, 69, v % 120)
            # Each side disappears once, on a frame with a large horizontal shift.
            if kind == 'missing_row' and index in (1, 8):
                holes = np.where(u < w / 2 if dx > 0 else u >= w / 2, 0., holes)
            tilt = 0.029 if kind == 'tilted_lines' else 0.
            row = v - tilt * (u - w / 2)
            lines = box(55, 65, row) + box(535, 545, row)
            detail = 0.05 * np.cos((u+index)/9.) * np.sin(v/8.)
            aperture = box(95, w-95, u)
            value = (0.19 + holes * 0.75) * (1. - aperture)
            value += (0.07 + (0.49 + detail) * (1. - lines)) * aperture
            rgb = np.repeat(value[..., None], 3, axis=2).astype(np.float32)
            source.append(rgb)
            expected.append(shift_sinc(rgb, -dx, -dy))
        records.append(write(out, 'live_' + kind, np.array(source), np.array(expected),
                             extra_params={}, tolerance=0.002, note='paired perforations near the picture edge'))
    return records


def aperture_cases(out):
    """Known motion with partial or defocused film borders, and one manual corner."""
    records = []
    # Clip starts at a nonzero host time. The middle frame is the reference.
    moves = [(4, -3), (-2, 1), (1, 3), (-3, -1), (2, 3), (-1, -4), (0, 0),
             (1, -2), (-2, 1), (3, 2), (-1, 4), (2, -3), (-3, 2)]
    for kind in ('cropped_left', 'cropped_right', 'cropped_gate_left', 'cropped_gate_right',
                 'soft_aperture', 'narrow_margin',
                 'clean_aperture', 'full_aperture', 'changing_width', 'custom_margin'):
        w, h = (640, 480) if kind.startswith('cropped') else (896, 672)
        x = np.arange(w, dtype=float)[None, :]
        y = np.arange(h, dtype=float)[:, None]
        rng = np.random.default_rng(709)
        source, expected = [], []
        for dx, dy in moves:
            # Test both signs near the 22-pixel limit. A lone horizontal
            # edge needs a second frame, opposite edges confirm each other.
            if kind in ('clean_aperture', 'full_aperture') and len(source) in (3, 10):
                dx = 20 if len(source) == 3 else -20
                dy = -dx
            if kind == 'clean_aperture' and len(source) in (4, 11):
                dx = 19 if len(source) == 4 else -19
            u, v = x - dx, y - dy
            # Detail inside the picture makes a wrong displacement visible.
            if kind.startswith('cropped'):
                col = u if kind.endswith('left') else w - 1 - u
                holes = (col < 85) & ((v < 95) | (v >= 358))
                value = 0.26 + 0.53 * holes
                if kind.startswith('cropped_gate'):
                    # The entire upper wall is missing on two frames. The dark
                    # margin opposite the holes and the aperture are intact.
                    if len(source) in (3, 10):
                        value = np.where((v < 95) & (col >= 77), 0.26, value)
                    line = (np.abs(v-40) <= 4) | (np.abs(v-426) <= 4)
                    value = np.where((col >= 93) & (col < 586), np.where(line, 0.12, 0.53), value)
                    value = np.where(col >= 607, 0.69, value)
                elif len(source) in (3, 10):
                    # A sharp notch cuts into the softer wall of one perforation.
                    wall = np.where(v < 40, col < 75, 1 / (1 + np.exp((col + 0.5 - 85) / 2)))
                    value = np.where(v < 95, 0.26 + 0.53 * wall, value)
                value += (np.abs(u - w/2) < w*0.28) * 0.11 * np.cos(u/4) * np.sin(v/4)
            elif kind in ('soft_aperture', 'clean_aperture', 'full_aperture'):
                def ramp(z):
                    return np.clip(0.5 + z / 10, 0, 1)
                aperture = ramp(u-98) * ramp(v-69) * ramp(h-71-v)
                detail = 0.11 * np.cos(u/5) * np.sin(v/5) * (u > 135) * (v > 105) * (v < h-110)
                if kind == 'full_aperture':
                    aperture *= ramp(w-98-u)
                    detail *= u < w-135
                value = (0.25 + 0.32 * aperture + detail) ** 2
                if kind == 'soft_aperture':
                    value += rng.normal(0., 0.004, (h, w))
            elif kind == 'changing_width':
                # The emulsion margins move inwards on a damaged frame.
                # Even when both walls move, the centre follows the picture.
                pinch = (11 if len(source) in (3, 10) else -8 if len(source) == 7 else 0)
                left, right = 52 + pinch, w - 50 - pinch
                clear = (u < left - 19) | (u >= right + 14)
                picture = (u >= left) & (u < right) & (v >= 31) & (v < h - 32)
                detail = 0.12 * np.cos(u/5.) * np.sin(v/6.)
                value = 0.12 + 0.6 * clear + picture * (0.36 + detail)
                value += rng.normal(0., .001, (h, w))
            elif kind == 'custom_margin':
                # Printed grid too close to the margin for a complete reference patch.
                aperture = (u >= 7) & (v >= 24) & (v < h-23)
                value = 0.17 + 0.003 * np.sin(0.31*u + 0.21*v)
                value += aperture * (0.36 + 0.15 * np.cos(u/5.) * np.sin(v/6.))
            else:
                aperture = (u >= 7) & (v >= 24) & (v < h-23)
                value = 0.17 + rng.normal(0., 0.005, (h, w))
                # Moving picture detail with no repeated sprocket-like grid.
                detail = 0.15 * np.sin((u + v * 0.23) / 17 + rng.uniform(-3, 3)) * np.cos(v/31)
                value += aperture * (0.36 + detail)
            rgb = np.repeat(value[..., None], 3, axis=2).astype(np.float32)
            source.append(rgb)
            expected.append(shift_sinc(rgb, -dx, -dy))
        settings = {}
        note = 'known gate motion at factory settings'
        if kind == 'custom_margin':
            settings = {'track': 3, 'region1_x': 1, 'region1_y': 3.7, 'region1_size': 10, 'region1_mode': 1}
            note = 'custom region touching the side and top of the scan'
        records.append(write(out, 'live_' + kind, np.array(source), np.array(expected),
                             extra_params=settings, tolerance=0.002, note=note))
    records.extend(paired_perforations(out))
    # Two marks on one side rotate about the centre of the picture.
    # Their midpoint moves even though the picture centre stays fixed.
    rock, level = rotation_target()
    for name, x2, y2 in (('left', 11.5, 87.5), ('top', 88.5, 12.5)):
        controls = dict(track=3, correct_rotation=1,
                        region1_mode=1, region1_x=11.5, region1_y=12.5, region1_size=9,
                        region2_mode=2, region2_x=x2, region2_y=y2, region2_size=9)
        records.append(write(out, 'live_custom_rotation_' + name, rock, level,
                             extra_params=controls, tolerance=0.005,
                             note='off-centre marks hold the picture through a rotation'))
    return records


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rec = []
    src, exp, moves = strip(360, 280, 16, 2)
    # No overrides in the first case. The others exercise individual UI changes.
    ref = moves[(len(moves) - 1) // 2]
    for name, controls, fraction in [
        ('factory', {}, (1, 1)),
        ('horizontal', {'axes': 1}, (1, 0)),
        ('vertical', {'axes': 2}, (0, 1)),
        ('half_strength', {'strength': 0.5}, (0.5, 0.5)),
        ('zero_strength', {'strength': 0}, (0, 0)),
        ('custom_corner', {'track': 3, 'region1_x': 25, 'region1_y': 14.3, 'region1_size': 10,
                           'region1_mode': 1}, (1, 1)),
        ('custom_pair', {'track': 3, 'region1_x': 25, 'region1_y': 14.3, 'region1_size': 10,
                         'region2_x': 83.33, 'region2_y': 85.71, 'region2_size': 10,
                         'region2_mode': 1}, (1, 1)),
        ('right_perfs_absent', {'track': 1, 'perf_side': 1}, (0, 0)),
        ('edges_disabled', {'track': 0, 'edge_top': 0, 'edge_bottom': 0}, (1, 0)),
    ]:
        target = np.stack([shift_sinc(im, *shift) for im, shift in zip(src, (ref - moves) * fraction)])
        rec.append(write(out, 'live_' + name, src, target, extra_params=controls,
                         tolerance=0 if not any(fraction) else 0.007))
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
    # A textured film margin leaves only one usable horizontal boundary.
    # The automatic search is 12 px. A 17 px slip needs the wider search
    # and an independent picture check, since no second edge can confirm it.
    base = np.random.default_rng(41).uniform(0.27, 0.68, (360, 480, 1)).astype(np.float32).repeat(3, 2)
    base[315:] *= 0.12
    for name, at, jump, real in [('opening_slip', 0, -17, True), ('closing_slip', 12, 17, True),
                                 ('false_border', 12, 17, False)]:
        src = np.repeat(base[None], 13, axis=0)
        src[at] = np.roll(base, jump, axis=0)
        if jump < 0:
            src[at, jump:] = 0.04
        else:
            src[at, :jump] = base[:jump]
        if not real:
            src[at, :290] = base[:290]
        exp = src.copy()
        if real:
            exp[at] = shift_sinc(src[at], 0, -jump)
        rec.append(write(out, 'live_' + name, src, exp, track=2, search=2.5, tolerance=0.005,
                         automatic=True, note='Isolated picture slip' if real else 'Only the border moves'))
    rock, level = rotation_target()
    rec.append(write(out, 'live_rotation_rgba', rock, level, extra_params={'track': 0, 'correct_rotation': 1},
                     tolerance=0.004, note='Correct Rotation holds the aperture level'))
    rec.append(write(out, 'live_rotation_off_rgba', rock, rock, extra_params={'track': 0},
                     tolerance=0.004, note='Rotation stays off by default'))
    rec.extend(aperture_cases(out))
    (out / 'manifest.json').write_text(json.dumps(rec, indent=2) + '\n')
    print(f'wrote {len(rec)} live edge cases to {out}')


if __name__ == '__main__':
    main()
