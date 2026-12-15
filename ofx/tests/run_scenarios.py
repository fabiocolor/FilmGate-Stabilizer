"""Reproducible OFX contract matrix, using a dynamically loaded production binary.

python3 ofx/tests/run_scenarios.py --build ofx/build/macos --out outputs/matrix
Use --generate-only to prepare cases for a different machine; --large adds HD through 6K.
These are contract-host tests, not tests inside Resolve or Nuke.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from gatelock import probe, content_signature
from render import shift_sinc


def sidecar(images, moves, gate, radius=8, valid=None, header='film-gate-stabilizer-ofx 2', polarity='dark'):
    h, w = images.shape[1:3]
    centers = dict(zip(('left', 'right', 'top', 'bottom'), (gate[0], gate[2], gate[1], gate[3])))
    lines = [header, f'size {w} {h}', f'border_tone {polarity}' if header.startswith('film-gate') else f'polarity {polarity}',
             'gate '+' '.join(map(str, gate)),
             'centers '+' '.join(map(str, centers.values())), f'probe_radius {radius}', f'frames {len(images)}']
    for i, (im, (dx, dy)) in enumerate(zip(images, moves)):
        p = probe(im[..., :3][..., ::-1], gate, centers, polarity=polarity, radius=radius)
        vals = ['nan' if p[k] is None else f'{p[k]:.6f}' for k in centers]
        fields = vals + [f'{v:.9g}' for v in content_signature(im[..., :3][..., ::-1], gate)]
        lines.append(f'{1001+i} {1001+i} {-dx:.9f} {-dy:.9f} {int(valid is None or valid[i])} '+' '.join(fields))
    return '\n'.join(lines)+'\n'


def fixture(n=24, w=160, h=120, seed=7321):
    rng = np.random.default_rng(seed)
    moves = rng.uniform(-4, 4, (n, 2))
    gate = (w//5, h//4, w-w//5, h-h//4)
    y, x = np.mgrid[:h, :w]
    images = []
    for i, (dx, dy) in enumerate(moves):
        a = np.clip(np.minimum.reduce([x-gate[0]-dx, gate[2]+dx-x, y-gate[1]-dy, gate[3]+dy-y]) / 2 + .5, 0, 1)
        rgb = np.stack([.4+.12*np.sin((x+i*3)/7)+.08*np.cos(y/9),
                        .5+.1*np.sin((x+y-i)/13), .45+.12*np.cos((y+i*2)/5)+0*x], -1)
        images.append((.01+(rgb-.01)*a[..., None]).astype(np.float32))
    return np.array(images), moves, gate


def shifted(images, corrections, valid=None, lobes=32, opaque_border=True):
    output = []
    for i, (im, (dx, dy)) in enumerate(zip(images, corrections)):
        if valid is not None and not valid[i]:
            dx = dy = 0
        out = shift_sinc(im, dx, dy, lobes)
        if im.shape[-1] == 4 and np.all(im[..., 3] == 1):
            alpha = shift_sinc(np.ones(im.shape[:2], np.float32), np.floor(dx), np.floor(dy), lobes)
            out[..., 3] = 1 if opaque_border else alpha
        output.append(out)
    return np.array(output)


def generate(root, large=False):
    source, moves, gate = fixture()
    analysis = sidecar(source, moves, gate)
    expected = shifted(source, -moves)
    records = []

    def case(name, src=source, want=expected, text=analysis, *, mode=0, offset=0, lobes=32,
             sign=1, pad=0, origin=(0, 0), scale=1., field='OfxFieldNone',
             depth='OfxBitDepthFloat', status=0, warning=0, repeats=1, declared=0, times=None,
             empty=False):
        path = root / name
        path.mkdir(parents=True, exist_ok=True)
        n, h, w, c = src.shape
        if times is None:
            times = np.arange(n) + 1001
        spec = [w, h, c, n, sign, pad, *origin, mode, offset, lobes, status, warning, repeats, declared, scale]
        (path/'case.txt').write_text(' '.join(map(str, spec))+'\n'+field+' '+depth+'\n'+' '.join(map(str, times))+'\n')
        if text is not None:
            (path/'analysis.txt').write_bytes(text.encode())
        if empty:
            (path/'empty_path').touch()
        np.asarray(src, dtype=np.float32).tofile(path/'source.f32')
        np.asarray(want, dtype=np.float32).tofile(path/'expected.f32')
        records.append({'case': name, 'frames': n, 'shape': [w, h, c], 'expected_status': status})

    case('baseline_rgb')
    case('optional_ui_hints')
    (root/'optional_ui_hints'/'no_ui_hints').touch()
    rgba = np.concatenate([source, np.ones((*source.shape[:3], 1), np.float32)], -1)
    case('opaque_rgba', rgba, shifted(rgba, -moves))
    for name, depth, codes, sign in [('byte', 'OfxBitDepthByte', 255, 1),
                                      ('short', 'OfxBitDepthShort', 65535, -1)]:
        quantized = np.round(rgba * codes) / codes
        want = np.round(np.clip(shifted(quantized, -moves), 0, 1) * codes) / codes
        name = 'dustbuster_' + name
        case(name, quantized, want, depth=depth, mode=1, sign=sign, pad=7)
        (root/name/'dustbuster').touch()
        window = 'packed_window' if sign < 0 else 'inclusive_window'
        (root/name/window).touch()
    case('transparent_border',rgba,shifted(rgba,-moves,opaque_border=False))
    (root/'transparent_border'/'transparent_border').touch()
    # An isolated transparent pixel between the old 7-pixel opacity samples.
    alpha = rgba.copy(); alpha[:, 59, 79, 3] = .2
    case('sparse_alpha', alpha, shifted(alpha, -moves))
    alpha = rgba.copy(); alpha[..., 3] = np.linspace(.1, 1, source.shape[2])[None, None, :]
    case('nonopaque_rgba', alpha, shifted(alpha, -moves))
    for sign, pad, origin in [(1, 13, (0, 0)), (-1, 0, (0, 0)), (-1, 17, (-11, 23)), (1, 5, (13, -7))]:
        case(f'buffer_{sign}_{pad}_{origin[0]}', rgba, shifted(rgba, -moves), sign=sign, pad=pad, origin=origin)
    for name, idx in [('reverse', np.arange(23, -1, -1)), ('speed_200', np.arange(0, 24, 2)),
                      ('speed_50_nearest', np.repeat(np.arange(12), 2)), ('freeze', np.zeros(12, dtype=int)),
                      ('trim_middle', np.arange(8, 19)), ('short_3', np.arange(3)), ('short_1', np.arange(1)),
                      ('jump_cut', np.r_[np.arange(7), np.arange(15, 24)]),
                      ('random_access', np.random.default_rng(31).permutation(24))]:
        case(name, source[idx], expected[idx], warning=-2)
    case('renumber_negative', times=np.arange(24)-18)
    case('renumber_large', times=np.arange(24)+86400)
    case('frame_offset', mode=1, offset=1019, times=np.arange(24)-18)
    case('frame_offset_missing', want=source, mode=1, times=np.arange(24)+9000, warning=1)
    for lobes in [2, 3, 8, 16, 32]:
        case(f'lobes_{lobes}', want=shifted(source, -moves, lobes=lobes), lobes=lobes)
    for name, src in [('grade_gain', source*1.3), ('grade_gamma', source**.8),
                      ('reposition', np.roll(source, (1, 2), (1, 2)))]:
        case(name, src, shifted(src, -moves), declared=1)
    translated = np.roll(rgba, (1,2), (1,2))
    case('reentrant_rgba', translated, shifted(translated,-moves), declared=1)
    (root/'reentrant_rgba'/'reentrant_source').touch()
    # Signed/HDR transport tested in explicit frame mode, independent of probe behavior.
    hdr = source*8-1.2
    case('signed_hdr', hdr, shifted(hdr, -moves), mode=1)
    case('missing_path', want=source, text=None, warning=1)
    # Resolve's Status line. Wide enough (480 pixels) not to count as a thumbnail.
    side = 520 - source.shape[2]
    wide = np.pad(source, ((0, 0), (0, 0), (0, side), (0, 0)), mode='edge')
    n, h, w, _ = wide.shape
    text = (f'gatelock-ofx 1\nsize {w} {h}\npolarity dark\ngate 0 0 {w} {h}\ncenters 0 {w} 0 {h}\nprobe_radius 8\nframes {n}\n'
            + ''.join(f'{1001+i} {1001+i} 0 0 1 nan nan nan nan\n' for i in range(n)))
    case('resolve_status', wide, wide, text, mode=1, empty=True, warning=1)
    (root/'resolve_status'/'resolve_status').touch()
    # An empty tracking file now means live tracking; see the live_* cases.
    case('crlf_sidecar', text=analysis.replace('\n', '\r\n'))
    case('legacy_gatelock_sidecar', text=sidecar(source, moves, gate, header='gatelock-ofx 2'))
    malformed = {'wrong_magic': analysis.replace('film-gate-stabilizer-ofx 2', 'film-gate-stabilizer-ofx 9'),
                 'truncated': '\n'.join(analysis.splitlines()[:-2])+'\n',
                 'bad_valid': analysis.replace(' 1 ', ' 2 ', 1),
                 'missing_centers': '\n'.join(x for x in analysis.splitlines() if not x.startswith('centers'))+'\n',
                 'negative_radius': analysis.replace('probe_radius 8', 'probe_radius -8'),
                 'bad_gate': analysis.replace('gate 32 30 128 90', 'gate 128 90 32 30'),
                 'infinite_probe': analysis.replace(analysis.splitlines()[7].split()[8], 'inf', 1)}
    for name, text in malformed.items():
        case('sidecar_'+name, text=text, want=source, warning=1)
    foreign = source[:, :, ::-1].copy()
    case('foreign_clip', foreign, foreign, warning=1)
    # After acquiring a lock, a dark frame or missing edges must not inherit a guess.
    dark = source.copy(); dark[5:8] = 0
    dark_want = shifted(dark, -moves); dark_want[5:8] = dark[5:8]
    case('black_frames_after_lock', dark, dark_want, warning=-1)
    valid = np.ones(24, bool); valid[7:10] = False
    case('invalid_analysis_frames', text=sidecar(source, moves, gate, valid=valid), want=shifted(source, -moves, valid))
    blend = (source[:12]+source[1:13])*.5
    case('frame_blend', blend, blend, warning=1, declared=1)
    case('fractional_time_manual', mode=1, times=np.arange(24)+1001.25, status=7, warning=1)
    case('field_lower', mode=1, field='OfxFieldLower', status=7, warning=1)
    case('unsupported_short_depth', mode=1, depth='OfxBitDepthShort', status=7, warning=1)
    case('repeated_render', repeats=5)
    case('concurrent_frames', repeats=3)
    (root/'concurrent_frames'/'concurrent').touch()
    case('cancel_resume', repeats=2, warning=-1)
    (root/'cancel_resume'/'cancel_once').touch()
    case('same_path_reload', repeats=2)
    (root/'same_path_reload'/'analysis2.txt').write_text(sidecar(source, moves+np.array([.17, -.23]), gate))
    shifted(source, -moves-np.array([.17, -.23])).astype(np.float32).tofile(root/'same_path_reload'/'expected2.f32')
    for marker in ['bad_stride', 'different_origin', 'partial_window']:
        case(marker, mode=1, status=7, warning=1)
        (root/marker/marker).touch()
    case('field_both', field='OfxFieldBoth', status=7, warning=1)
    case('empty_image_field',rgba,shifted(rgba,-moves)); (root/'empty_image_field'/'empty_image_field').touch()
    for name, markers, status in [('action_both_progressive',['action_both','progressive_clips'],0), ('action_both_unknown',['action_both'],7), ('action_both_interlaced',['action_both','progressive_clips','interlaced_clips'],7)]:
        case(name,rgba,shifted(rgba,-moves),status=status,warning=int(status!=0))
        for marker in markers: (root/name/marker).touch()
    for scale in [.5, .25]:
        resized = np.array([cv2.resize(im, None, fx=scale, fy=scale, interpolation=cv2.INTER_AREA) for im in source])
        case(f'proxy_{scale}', resized, shifted(resized, -moves*scale), scale=scale, warning=-2, declared=1)
    squeezed = np.array([cv2.resize(im, (144, 120)) for im in source])
    case('aspect_mismatch', squeezed, squeezed, warning=1)
    for name, text in {
        'duplicate_frame': analysis.replace('1002 1002', '1001 1002'),
        'duplicate_header': analysis.replace('border_tone dark', 'border_tone dark\nborder_tone dark'),
        'unknown_header': analysis.replace('border_tone dark', 'border_tone dark\nunknown 1'),
        'nonfinite_shift': analysis.replace(analysis.splitlines()[7].split()[2], 'inf', 1),
    }.items():
        case('sidecar_'+name, text=text, want=source, warning=1)
    sizes = [(1, 1), (7, 5), (65, 49), (161, 121), (320, 240)]
    if large:
        sizes += [(720, 576), (1920, 1080), (2048, 1556), (3840, 2160), (4096, 3112), (4322, 3152), (6221, 4704)]
    for w, h in sizes:
        rng = np.random.default_rng(w)
        im = rng.uniform(-.2, 1.4, (1, h, w, 3)).astype(np.float32)
        text = f'gatelock-ofx 1\nsize {w} {h}\npolarity dark\ngate 0 0 {w} {h}\ncenters 0 {w} 0 {h}\nprobe_radius 8\nframes 1\n1001 1001 .37 -.63 1 nan nan nan nan\n'
        case(f'geometry_{w}x{h}', im, shifted(im, [(0.37, -.63)]), text, mode=1, pad=11, sign=-1)
    for w, h in [(1, 1), (7, 5), (33, 35), (161, 121)]:
        im = np.random.default_rng(w).uniform(-.2, 1.4, (1, h, w, 4)).astype(np.float32)
        im[..., 3] = .3
        text = f'gatelock-ofx 1\nsize {w} {h}\npolarity dark\ngate 0 0 {w} {h}\ncenters 0 {w} 0 {h}\nprobe_radius 8\nframes 1\n1001 1001 .37 -.63 1 nan nan nan nan\n'
        case(f'geometry_gpu_{w}x{h}', im, shifted(im, [(0.37, -.63)]), text, mode=1, pad=13)
    return records


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--generate-only', action='store_true')
    p.add_argument('--existing', action='store_true')
    p.add_argument('--large', action='store_true')
    p.add_argument('--filter', default='')
    args = p.parse_args()
    out, build = args.out.resolve(), args.build.resolve()
    out.mkdir(parents=True, exist_ok=True)
    records = json.loads((out/'manifest.json').read_text()) if args.existing else generate(out, args.large)
    if not args.existing:
        # Live tracking: the plugin measures the weave itself (no analysis file).
        for mode in ('edges', 'perforations', 'edges-middle', 'perforations-middle', 'edges-saved'):
            for channels in ('rgb', 'rgba'):
                name = f'live_{mode}_{channels}'
                if not (out/name).exists():
                    subprocess.run([sys.executable, str(Path(__file__).with_name('make_live_case.py')), str(out/name), mode, channels], check=True, capture_output=True)
                records.append({'case': name})
        # Resolve Fusion reports kOfxImageEffectPropFrameRange with an exclusive upper bound.
        for bounds in ('exclusive', 'fractional', 'fractional-exclusive'):
            name = f'live_edges-middle-resolve-{bounds}_rgba'
            if not (out/name).exists():
                subprocess.run([sys.executable, str(Path(__file__).with_name('make_live_case.py')), str(out/name), 'edges-middle', 'rgba'], check=True, capture_output=True)
            for flag in bounds.split('-'):
                (out/name/f'{flag}_range').touch()
            records.append({'case': name})
        # Keep replays and GPU runs on the complete set, including live tracking.
        (out/'manifest.json').write_text(json.dumps(records, indent=2)+'\n')
    if args.generate_only:
        print(f'Generated {len(records)} cases in {out}'); return
    arch = 'Win64' if sys.platform == 'win32' else 'MacOS' if sys.platform == 'darwin' else 'Linux-x86-64'
    binary = build/'FilmGateStabilizer.ofx.bundle'/'Contents'/arch/'FilmGateStabilizer.ofx'
    host = build/('gatelock_scenario_host.exe' if sys.platform == 'win32' else 'gatelock_scenario_host')
    rows = []
    for record in records:
        name = record['case']
        if args.filter and args.filter not in name: continue
        if (out/name/'analysis2.txt').exists():
            (out/name/'analysis.txt').write_bytes((out/'baseline_rgb'/'analysis.txt').read_bytes())
        env = {**os.environ, 'FGS_OFX_LOG': str(out/name/'plugin.log')}
        start = time.monotonic()
        try:
            r = subprocess.run([str(host), str(binary), str(out/name)], capture_output=True, text=True, timeout=120, env=env)
            row = {**record, 'passed': r.returncode == 0, 'returncode': r.returncode, 'stdout': r.stdout, 'stderr': r.stderr}
        except subprocess.TimeoutExpired:
            row = {**record, 'passed': False, 'error': '120s timeout'}
        row['seconds'] = time.monotonic()-start
        rows.append(row)
        print(('PASS' if row['passed'] else 'FAIL'), name, (row.get('stdout', '')+row.get('stderr', '')).strip(), flush=True)
        report = {'scope': 'compiled OFX contract host; not a native application', 'platform': sys.platform,
                  'plugin_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(), 'rows': rows}
        (out/'results.json').write_text(json.dumps(report, indent=2)+'\n')
    if not rows:
        p.error('No scenarios matched')
    print(f'{sum(r["passed"] for r in rows)}/{len(rows)} passed')
    return 0 if all(r['passed'] for r in rows) else 1


if __name__ == '__main__':
    sys.exit(main())
