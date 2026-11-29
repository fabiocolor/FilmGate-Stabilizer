"""Prepare independent manual-offset RGBA cases for real CUDA geometry checks.
Run on a worker with existing NumPy/OpenCV; no image-codec package is required.
"""
import json
from pathlib import Path
import sys
import numpy as np
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from render import shift_sinc

root = Path(sys.argv[1]); root.mkdir(parents=True, exist_ok=True)
rows = []
for w, h in [(1280, 960), (1920, 1080), (4096, 3112), (6221, 4704)]:
    name = f'geometry_gpu_{w}x{h}'
    p = root/name; p.mkdir(exist_ok=True)
    image = np.random.default_rng(w).random((h, w, 4), dtype=np.float32)*1.4-.2
    image[..., 3] = .3
    expected = shift_sinc(image, .37, -.63)
    image.tofile(p/'source.f32'); expected.tofile(p/'expected.f32')
    (p/'case.txt').write_text(f'{w} {h} 4 1 1 13 -11 23 1 0 32 0 0 1 0 1\nOfxFieldNone OfxBitDepthFloat\n1001\n')
    (p/'analysis.txt').write_text(f'gatelock-ofx 1\nsize {w} {h}\npolarity dark\ngate 0 0 {w} {h}\ncenters 0 {w} 0 {h}\nprobe_radius 8\nframes 1\n1001 1001 .37 -.63 1 nan nan nan nan\n')
    rows.append({'case': name, 'frames': 1, 'shape': [w, h, 4], 'expected_status': 0})
    print('prepared', name, flush=True)
    del image, expected
(root/'manifest.json').write_text(json.dumps(rows, indent=2)+'\n')
