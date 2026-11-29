"""Generate rotate-and-scale fixtures for gatelock_scenario_host."""
import sys
from pathlib import Path

import numpy as np

from run_scenarios import shifted


def resample(image, sx, sy_for_column, lobes):
    """Two windowed-sinc evaluations using exact phases and reflected samples."""
    h, w = image.shape[:2]

    def weights(position):
        offsets = np.arange(-lobes+1, lobes+1)
        indices = np.floor(position).astype(int)[..., None]+offsets
        delta = indices-position[..., None]
        kernel = np.sinc(delta)*np.sinc(delta/lobes)
        kernel /= kernel.sum(axis=-1, keepdims=True)
        return indices, kernel

    def reflect(indices, size):
        phase = indices % (2*size-2)
        return np.minimum(phase, 2*size-2-phase)

    cols = np.arange(-lobes, w+lobes)
    ys, ky = weights(sy_for_column(cols))
    mid = np.sum(image[reflect(ys, h), reflect(cols, w)[None, :, None]]*ky[..., None], axis=2)
    # Horizontal intermediate padding covers every admitted source coordinate.
    ix, kx = weights(sx)
    result = np.sum(mid[np.arange(h)[:, None, None], np.clip(ix+lobes, 0, mid.shape[1]-1)]*kx[..., None], axis=2)
    sy = sy_for_column(sx)
    covered = (sx >= -.5) & (sx < w-.5) & (sy >= -.5) & (sy < h-.5)
    result[~covered] = 0
    return result


def generate(root):
    root.mkdir(parents=True, exist_ok=False)
    h, w = 75, 92
    y, x = np.mgrid[:h, :w]
    px, py = 19.25, 33.5
    image = np.stack([.47+.1*np.cos(x/13), y*.004+.13, .49+.1*np.sin((x+y)/21),
                      .6+.14*np.cos(y/14)], axis=2).astype(np.float32)
    shifts = [(1.321, -2.031, 1.023, .019), (-2.235, .731, .994, -.021),
              (.3, -.83, 1, 0), (9, -4, .99, .02)]
    for lobes in (2, 32):
        folder = root/str(lobes)
        folder.mkdir()
        source = np.repeat(image[None], len(shifts), axis=0)
        source[1, ..., 3] = 1
        expected = []
        rows = []
        for i, (dx, dy, a, b) in enumerate(shifts):
            valid = i != 3
            rows.append(f'{i+1} {i+1} {dx} {dy} {int(valid)} nan nan nan nan {a} {b}')
            if not valid:
                result = source[i]
            elif a == 1 and b == 0:
                result = shifted(source[i:i+1], [(dx, dy)], lobes=lobes)[0]
            else:
                sx = px-dx+a*(x-px)-b*(y-py)
                # Given output Y and any source X, recover output X, then map
                # it to source Y through the original similarity equation.
                def source_y(column):
                    relative_y = y[:, :1]-py
                    relative_x = (column-px+dx+b*relative_y)/a
                    return py-dy+b*relative_x+a*relative_y

                result = resample(source[i], sx, source_y, lobes)
                if i == 1:
                    result[..., 3] = 1
            expected.append(result)
        (folder/'analysis.txt').write_text(
            f'film-gate-stabilizer-ofx 3\nsize {w} {h}\nborder_tone dark\ngate 10 10 80 65\n'
            f'centers 10 80 10 65\nprobe_radius 8\nframes {len(shifts)}\npivot {px} {py}\n'
            + '\n'.join(rows)+'\n')
        (folder/'case.txt').write_text(
            f'{w} {h} 4 {len(shifts)} 1 13 0 0 1 0 {lobes} 0 0 1 1 1\nOfxFieldNone OfxBitDepthFloat\n1 2 3 4\n')
        source.tofile(folder/'source.f32')
        np.asarray(expected, dtype=np.float32).tofile(folder/'expected.f32')


if __name__ == '__main__':
    generate(Path(sys.argv[1]))
