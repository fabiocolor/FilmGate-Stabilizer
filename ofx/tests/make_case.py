"""Write the host test's inputs from an analysis: source frames and render.py's corrected frames,
as raw float32 RGB, top-down.  python3 make_case.py ANALYSIS_DIR OUT_DIR FRAMES"""
import json, sys
from pathlib import Path
import numpy as np
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from gatelock import read_image
from render import shift_sinc
analysis, out, n = Path(sys.argv[1]), Path(sys.argv[2]), int(sys.argv[3])
out.mkdir(parents=True, exist_ok=True)
frames = json.loads((analysis/'analysis.json').read_text())['frames'][:n]
with open(out/'source.f32', 'wb') as s, open(out/'expected.f32', 'wb') as e:
    for r in frames:
        im = read_image(r['source'])
        rgb = (im.astype(np.float32)/(65535. if im.dtype == np.uint16 else 255.))[..., 2::-1].copy()
        s.write(rgb.astype(np.float32).tobytes())
        e.write(shift_sinc(rgb, r['dx'] if r['valid'] else 0., r['dy'] if r['valid'] else 0., 32).astype(np.float32).tobytes())
h, w = rgb.shape[:2]
print(json.dumps({'frames': len(frames), 'width': w, 'height': h}))
