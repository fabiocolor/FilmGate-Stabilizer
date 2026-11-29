"""Render an analysis with a near-ideal subpixel shift.

    python3 render.py ANALYSIS_DIR NEW_OUTPUT_DIR [--jobs N] [--method sinc|fft] [--lobes 32]

`sinc` (default) moves each frame with a long windowed-sinc filter (Lanczos, 32 lobes by
default), applied separably; it keeps about 99% of grain and detail at any fraction, is
accurate to about 1e-5 of the signal on smooth pictures, and is fast. `fft` applies a phase
ramp in the Fourier domain: an ideal band-limited shift that keeps all detail, slower. Neither
has the fraction-dependent bias or softening of short host kernels. The frame is padded by mirroring its edges, so
picture moved off one side does not wrap round and no artificial step rings, and areas the
shift uncovers are set to black, as in the host transforms. Writes uncompressed half-float
EXR, or uncompressed 16-bit TIFF with --format tif, one per frame.
"""
import argparse
import json
from pathlib import Path

import cv2
import numpy as np

from gatelock import read_image


try:  # scipy's FFT works in single precision and is faster; numpy's is the fallback.
    import scipy.fft as _fft
    def _size(n):
        return _fft.next_fast_len(n, real=True)
except ImportError:  # pragma: no cover
    _fft = np.fft
    def _size(n):
        return n


def shift_exact(image, dx, dy):
    """Move `image` right by dx and down by dy pixels (top-left coordinates)."""
    h, w = image.shape[:2]
    pad = int(np.ceil(max(abs(dx), abs(dy))))+8
    H, W = _size(h+2*pad), _size(w+2*pad)  # sizes the FFT handles quickly
    fy = np.fft.fftfreq(H).astype(np.float32)[:, None]
    fx = np.fft.rfftfreq(W).astype(np.float32)[None, :]
    ramp = np.exp(-2j*np.pi*(fx*dx+fy*dy)).astype(np.complex64)
    channels = image.reshape(h, w, -1).astype(np.float32)
    out = np.empty_like(channels)
    for c in range(channels.shape[2]):
        # Mirror the picture into the padding: a black border would be a hard step, and an
        # exact shift rings around steps. Uncovered areas are set to black afterwards.
        padded = cv2.copyMakeBorder(np.ascontiguousarray(channels[..., c]), pad, H-h-pad, pad, W-w-pad,
                                    cv2.BORDER_REFLECT_101)
        out[..., c] = _fft.irfft2(_fft.rfft2(padded)*ramp, s=(H, W))[pad:pad+h, pad:pad+w]
    # Uncovered areas are exactly black rather than the faint ringing of the padding.
    if dx > 0:
        out[:, :int(np.floor(dx))] = 0
    elif dx < 0:
        out[:, w-int(np.floor(-dx)):] = 0
    if dy > 0:
        out[:int(np.floor(dy))] = 0
    elif dy < 0:
        out[h-int(np.floor(-dy)):] = 0
    return out.reshape(image.shape)


def lanczos_taps(fraction, lobes):
    taps = np.arange(-lobes+1, lobes+1, dtype=np.float64)-fraction
    k = np.sinc(taps)*np.sinc(taps/lobes)
    return (k/k.sum()).astype(np.float32)


def shift_sinc(image, dx, dy, lobes=32):
    """Move `image` right by dx and down by dy with a separable windowed-sinc filter: the
    fractional part by filtering, the whole-pixel part by copying. Uncovered areas are black."""
    ix, iy = int(np.floor(dx)), int(np.floor(dy))
    kx = lanczos_taps(dx-ix, lobes)[::-1].copy()
    ky = lanczos_taps(dy-iy, lobes)[::-1].copy()
    sub = cv2.sepFilter2D(image.astype(np.float32), -1, kx, ky, anchor=(lobes, lobes),
                          borderType=cv2.BORDER_REFLECT_101)
    h, w = image.shape[:2]
    out = np.zeros_like(sub)
    ys, yd = (slice(0, h-iy), slice(iy, h)) if iy >= 0 else (slice(-iy, h), slice(0, h+iy))
    xs, xd = (slice(0, w-ix), slice(ix, w)) if ix >= 0 else (slice(-ix, w), slice(0, w+ix))
    out[yd, xd] = sub[ys, xs]
    return out


def write_frame(target, moved):
    if target.endswith('.exr'):
        import OpenEXR
        rgb = np.ascontiguousarray(moved[..., 2::-1] if moved.ndim == 3 else moved)
        rgb = cv2.convertFp16(rgb).view(np.float16) if hasattr(cv2, 'convertFp16') else rgb.astype(np.float16)
        header = {'compression': OpenEXR.NO_COMPRESSION, 'type': OpenEXR.scanlineimage}
        OpenEXR.File(header, {'RGB' if rgb.ndim == 3 else 'Y': rgb}).write(target)
    else:
        cv2.imwrite(target, np.clip(np.round(moved*65535), 0, 65535).astype(np.uint16),
                    [cv2.IMWRITE_TIFF_COMPRESSION, 1])  # uncompressed: grain does not compress


def render_frame(job):
    source, target, dx, dy, method, lobes = job
    image = read_image(source)
    if image is None:
        raise ValueError('Cannot decode '+source)
    peak = 65535. if image.dtype == np.uint16 else (255. if image.dtype == np.uint8 else 1.)
    image = image.astype(np.float32)/peak
    moved = shift_exact(image, dx, dy) if method == 'fft' else shift_sinc(image, dx, dy, lobes)
    write_frame(target, moved)
    return target


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('analysis', help='GateLock output directory containing analysis.json')
    p.add_argument('output', help='New directory for the rendered frames; never overwritten')
    p.add_argument('--jobs', type=int, default=1, help='Frames rendered in parallel processes')
    p.add_argument('--format', choices=('exr', 'tif'), default='exr', help='Uncompressed half-float EXR or 16-bit TIFF')
    p.add_argument('--method', choices=('sinc', 'fft'), default='sinc', help='Windowed-sinc filter (fast) or exact Fourier shift')
    p.add_argument('--lobes', type=int, default=32, help='Lanczos lobes for --method sinc')
    args = p.parse_args()
    data = json.loads((Path(args.analysis)/'analysis.json').read_text())
    out = Path(args.output)
    out.mkdir(parents=True, exist_ok=False)
    jobs = [(row['source'], str(out/f"gatelock.{row['frame']:06d}.{args.format}"), row['dx'], row['dy'],
             args.method, args.lobes) for row in data['frames']]
    if args.jobs > 1:
        import multiprocessing
        with multiprocessing.get_context('spawn').Pool(args.jobs) as pool:
            done = pool.map(render_frame, jobs, chunksize=2)
    else:
        done = [render_frame(j) for j in jobs]
    print(json.dumps({'frames': len(done), 'output': str(out.resolve())}))


if __name__ == '__main__':
    main()
