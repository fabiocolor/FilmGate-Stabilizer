"""Analytic fixture for host renders, scored without trusting the analyzer's own detector.

    python3 tests/host_fixture.py generate NEW_DIR
    python3 tests/host_fixture.py measure NEW_DIR/analysis NAME='RENDER_GLOB' [...]

Each frame is a formula, so the picture a perfect correction produces can be computed
exactly. This checks transform direction, frame alignment and resampling only, not how
the result looks.
"""
import glob
import json
import os
import sys
from pathlib import Path

os.environ.setdefault('OPENCV_IO_ENABLE_OPENEXR', '1')
import cv2  # noqa: E402
import numpy as np  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gatelock import Analyzer, Config, natural  # noqa: E402

WIDTH, HEIGHT, FRAMES, FIRST = 1280, 960, 24, 1001
GATE = (160, 140, 1120, 820)
CONFIG = {'gate': GATE, 'radius': 28, 'polarity': 'dark', 'max_shift': 26}
# Interior region, well inside the gate at every shift.
INNER = (slice(180, 780), slice(200, 1080))


def gate_shift(index):
    """Gate displacement in pixels: a jitter pattern with fractional parts."""
    return (4*(((index+3) % 9)-4)+.37*np.sin(index*1.3) if index else 0.,
            3*(((index+2) % 7)-3)+.29*np.cos(index*.9) if index else 0.)


def picture(index, offset=(0., 0.)):
    """Frame `index` displaced by `offset`; the gate moves separately from the scene."""
    y, x = np.mgrid[:HEIGHT, :WIDTH].astype(np.float64)
    x, y = x-offset[0], y-offset[1]
    dx, dy = gate_shift(index)
    aperture = np.minimum.reduce([x-GATE[0]-dx, GATE[2]+dx-x, y-GATE[1]-dy, GATE[3]+dy-y])
    alpha = np.clip(aperture/2+.5, 0, 1)
    scene = .45+.12*np.sin((x+index*31)/23)+.09*np.cos((y-index*19)/17)+.05*np.sin((x+y)/5.)
    blue = .40+.10*np.cos((x-y+index*11)/29)
    red = .50+.08*np.sin((y+index*7)/13)
    surround = .012
    return np.stack([alpha*channel+(1-alpha)*surround for channel in (blue, scene, red)], -1)


def generate(root):
    root = Path(root)
    (root/'source').mkdir(parents=True, exist_ok=False)
    for index in range(FRAMES):
        image = np.round(np.clip(picture(index), 0, 1)*65535).astype(np.uint16)
        cv2.imwrite(str(root/f'source/gate.{FIRST+index}.png'), image)
    (root/'config.json').write_text(json.dumps(CONFIG, indent=1)+'\n')
    (root/'truth.json').write_text(json.dumps(
        [{'frame': FIRST+i, 'dx': gate_shift(i)[0], 'dy': gate_shift(i)[1]} for i in range(FRAMES)], indent=1)+'\n')


def luma(image):
    image = image.astype(np.float64)
    if image.dtype != np.float32 and image.max() > 2:
        image = image/65535
    return image if image.ndim == 2 else image[..., :3] @ np.array([.0722, .7152, .2126])


def load(path):
    image = cv2.imread(path, cv2.IMREAD_UNCHANGED)
    if image is None:
        raise ValueError('Cannot decode '+path)
    return image


def measure_series(paths, data):
    config = Config(**{**data['config'], 'gate': tuple(data['config']['gate'])})
    images = [load(p) for p in paths]
    if images[0].shape[:2] != (data['height'], data['width']) or len(images) != len(data['frames']):
        raise ValueError(f'Render shape {images[0].shape} / {len(images)} frames differ from analysis')
    analyzer = Analyzer(images[0], config)
    rows = [analyzer.analyze(i) for i in images]
    valid = [r for r in rows if r['valid']]
    errors = {'correct': [], 'flip_x': [], 'flip_y': [], 'flip_both': [], 'uncorrected': []}
    sharp = []
    levels = []
    for index, (image, row) in enumerate(zip(images, data['frames'])):
        got = luma(image)
        cx, cy = row['dx'], row['dy']
        for name, offset in (('correct', (cx, cy)), ('flip_x', (-cx, cy)), ('flip_y', (cx, -cy)),
                             ('flip_both', (-cx, -cy)), ('uncorrected', (0., 0.))):
            errors[name].append(float(np.mean(np.abs(got-luma(picture(index, offset)))[INNER])))
        sharp.append(float(np.mean(np.abs(np.diff(got[INNER], axis=1)))))
        levels.append(float(np.mean(got[INNER]-luma(picture(index, (cx, cy)))[INNER])))
    ideal_sharp = np.mean([np.mean(np.abs(np.diff(luma(picture(i, (r['dx'], r['dy'])))[INNER], axis=1)))
                           for i, r in enumerate(data['frames'])])
    return {'frames': len(images), 'dtype': str(images[0].dtype), 'shape': images[0].shape,
            'detector_valid': len(valid),
            'detector_rms_px': float(np.sqrt(np.mean([r['dx']**2+r['dy']**2 for r in valid]))),
            'detector_max_px': float(max(np.hypot(r['dx'], r['dy']) for r in valid)),
            'mae_to_ideal': {k: float(np.mean(v)) for k, v in errors.items()},
            'mae_correct_worst_frame': float(max(errors['correct'])),
            'mean_level_offset': float(np.mean(levels)),
            'sharpness_vs_ideal': float(np.mean(sharp)/ideal_sharp)}


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ('generate', 'measure'):
        raise SystemExit(__doc__)
    if sys.argv[1] == 'generate':
        generate(sys.argv[2])
        return
    analysis = Path(sys.argv[2])
    data = json.loads((analysis/'analysis.json').read_text())
    truth = json.loads((analysis.parent/'truth.json').read_text())
    error = [max(abs(r['dx']+t['dx']), abs(r['dy']+t['dy'])) for r, t in zip(data['frames'], truth)]
    print(json.dumps({'analysis_error_vs_truth_px': {'max': max(error), 'mean': float(np.mean(error))}}))
    for spec in sys.argv[3:]:
        name, pattern = spec.split('=', 1)
        paths = sorted(glob.glob(pattern), key=natural)
        print(json.dumps({name: measure_series(paths, data)}))


if __name__ == '__main__':
    main()
