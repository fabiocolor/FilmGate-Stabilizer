"""FilmGate Stabilizer: measures gate weave from the film's edges, perforations and margins.
Coordinates are full-resolution pixels, origin top-left.
"""
from __future__ import annotations
import argparse
import glob
import hashlib
import json
import re
import shutil
import struct
import subprocess
import tempfile
from functools import lru_cache
from dataclasses import dataclass, asdict, replace
from pathlib import Path

import cv2
import numpy as np

VIDEO_EXTENSIONS = {'.mov', '.mp4', '.m4v', '.mxf', '.mkv', '.avi'}

CONFIG_ALIASES = {
    'gate_box': 'gate',
    'search_range': 'radius',
    'tracked_edges': 'sides',
    'border_tone': 'polarity',
    'max_correction': 'max_shift',
    'ignore_regions': 'exclusions',
    'stabilize_axes': 'axes',
    'edge_fallback': 'side_policy',
    'refinement_window': 'refine',
    'grain_averaging': 'bin',
    'per_shot_gate_size': 'shot_size',
    'per_shot_gate_size_spread': 'shot_size_spread',
    'bridge_gaps': 'fill_gaps',
    'cut_sensitivity': 'cut_threshold',
    'slip_recovery_range': 'wide_radius',
    'soft_edge_window': 'soft_edge',
    'allow_single_axis': 'partial',
    'min_visible_edge': 'coverage',
    'edge_profile_match': 'template',
    'sprocket_strip': 'perforations',
    'sprocket_pitch': 'perf_pitch',
    'shot_sprocket_registration': 'register_perforations',
    'sprocket_holes': 'hole_rects',
    'sprocket_search': 'hole_search',
    'sprocket_tolerance': 'hole_tolerance',
    'exterior_mark_continuity': 'mark_continuity',
    'exterior_mark_similarity': 'mark_similarity',
    'exterior_mark_spread': 'mark_spread',
    'exterior_mark_window': 'mark_window',
    'exterior_mark_gap': 'mark_gap',
    'exterior_mark_fade': 'mark_fade',
    'exterior_mark_min_run': 'mark_min_run',
    'exterior_mark_gain': 'mark_gain',
    'exterior_mark_min_snr': 'mark_min_snr',
    'exterior_mark_shot_reference': 'mark_shot_reference',
    'exterior_mark_patches_x': 'mark_patches_x',
    'exterior_mark_search_x': 'mark_search_x',
    'exterior_mark_recentre': 'mark_recentre',
    'exterior_mark_shots': 'mark_shots',
    'exterior_mark_picture_fallback': 'mark_picture_fallback',
}

EDGE_FALLBACK_VALUES = {
    'strict': 'required',
    'required': 'required',
    'available': 'available',
    'use_visible_edges': 'available',
}


def side_polarity(polarity, side):
    """Resolve border tone ('dark' or 'bright') for a given side ('left', 'right', 'top', 'bottom').
    Accepts 'dark'/'bright', a 2-item [x_tone, y_tone] list/tuple, or a per-side dict.
    """
    if isinstance(polarity, str):
        return polarity
    if isinstance(polarity, dict):
        return polarity.get(side, 'dark')
    if isinstance(polarity, (list, tuple)):
        if len(polarity) == 2:
            return polarity[0] if side in ('left', 'right') else polarity[1]
        if len(polarity) == 4:
            idx = ('left', 'right', 'top', 'bottom').index(side)
            return polarity[idx]
    raise ValueError(f'Invalid border_tone/polarity: {polarity!r}')


def format_polarity_header(polarity):
    """Format polarity for the OFX sidecar header (1 token if uniform, 4 tokens if per-side)."""
    tones = [side_polarity(polarity, s) for s in ('left', 'right', 'top', 'bottom')]
    return tones[0] if len(set(tones)) == 1 else ' '.join(tones)


def is_video_path(path_str):
    p = Path(path_str)
    return p.is_file() and p.suffix.lower() in VIDEO_EXTENSIONS


def probe_video(path):
    """Return (width, height, frame_count_estimate) for a video file using ffprobe."""
    ffprobe = shutil.which('ffprobe')
    if not ffprobe:
        raise RuntimeError('ffprobe is required for direct video input')
    out = subprocess.check_output([
        ffprobe, '-v', 'error', '-select_streams', 'v:0',
        '-show_entries', 'stream=width,height,nb_frames',
        '-of', 'json', str(path),
    ], text=True)
    stream = json.loads(out)['streams'][0]
    w, h = int(stream['width']), int(stream['height'])
    nb = stream.get('nb_frames')
    return w, h, (int(nb) if nb and str(nb).isdigit() else None)


def read_video_frame(path, index):
    """Decode a single 16-bit BGR frame from a video file using ffmpeg."""
    ffmpeg = shutil.which('ffmpeg')
    if not ffmpeg:
        raise RuntimeError('ffmpeg is required for direct video input')
    w, h, _ = probe_video(path)
    cmd = [
        ffmpeg, '-v', 'error', '-i', str(path),
        '-vf', f'select=eq(n\\,{index})', '-vframes', '1',
        '-f', 'rawvideo', '-pix_fmt', 'bgr48le', '-',
    ]
    raw = subprocess.check_output(cmd)
    expected = w * h * 3 * 2
    if len(raw) != expected:
        raise ValueError(f'Could not decode frame {index} from {path}')
    return np.frombuffer(raw, dtype='<u2').reshape(h, w, 3).copy()


@lru_cache(maxsize=4)
def passthrough_sync_options(ffmpeg):
    # FFmpeg 9 removed -vsync. Older builds only have that spelling. Query
    # the executable once so a variable frame rate never duplicates a row.
    help_text = subprocess.check_output([ffmpeg, '-hide_banner', '-h', 'full'],
                                        stderr=subprocess.STDOUT)
    if b'-fps_mode' in help_text:
        return ['-fps_mode', 'passthrough']
    return ['-vsync', '0']


def iter_video_frames(path, start=0, length=None):
    """Stream lossless 16-bit BGR frames from a video file via ffmpeg."""
    ffmpeg = shutil.which('ffmpeg')
    if not ffmpeg:
        raise RuntimeError('ffmpeg is required for direct video input')
    w, h, _ = probe_video(path)
    frame_bytes = w * h * 3 * 2
    cmd = [ffmpeg, '-v', 'error', '-i', str(path)]
    vf_parts = []
    if start > 0 or length is not None:
        end_expr = f'*lt(n\\,{start + length})' if length is not None else ''
        vf_parts.append(f'select=gte(n\\,{start}){end_expr}')
    if vf_parts:
        cmd += ['-vf', ','.join(vf_parts)]
    cmd += passthrough_sync_options(ffmpeg)
    if length is not None:
        cmd += ['-vframes', str(length)]
    cmd += ['-f', 'rawvideo', '-pix_fmt', 'bgr48le', '-']
    # A damaged clip can fill a second pipe with diagnostics while we
    # are waiting for the next frame. Let FFmpeg write them independently.
    with tempfile.TemporaryFile() as errors, subprocess.Popen(
            cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=errors) as proc:
        idx = start
        try:
            while True:
                buf = proc.stdout.read(frame_bytes)
                if not buf:
                    break
                if len(buf) != frame_bytes:
                    raise ValueError(f'Short read on video frame {idx} from {path}')
                yield idx, np.frombuffer(buf, dtype='<u2').reshape(h, w, 3).copy()
                idx += 1
            rc = proc.wait()
            if rc != 0:
                errors.seek(0)
                err = errors.read(16384).decode(errors='replace')
                raise RuntimeError(f'ffmpeg failed ({rc}): {err}')
        finally:
            # The caller may close the generator while FFmpeg is writing.
            if proc.poll() is None:
                proc.kill()


@dataclass
class Config:
    gate: tuple  # left, top, right, bottom; approximate edge pixel positions
    radius: object = 16  # search half-width: one value, or [x edges, y edges]
    sides: tuple = ('left', 'right', 'top', 'bottom')
    polarity: object = 'dark'  # 'dark', 'bright', [x_tone, y_tone], or per-side dict
    min_contrast: float = .04  # fraction of reference robust signal range
    min_support: float = .65
    max_spread: float = 1.5
    max_disagreement: float = 2.0
    max_shift: float = 24.0
    prefilter: float = .8  # Gaussian sigma; analysis only
    exclusions: tuple = ()  # x0,y0,x1,y1 rectangles, full source coordinates
    axes: str = 'xy'
    # 'required' bypasses a frame if any selected side fails. 'available' solves each
    # axis from whichever sides are valid, trusting steadier edges more.
    side_policy: str = 'required'

    @classmethod
    def from_dict(cls, raw):
        """Construct Config from plain-language FilmGate Stabilizer keys or legacy GateLock keys."""
        normalized = {}
        for k, v in raw.items():
            target = CONFIG_ALIASES.get(k, k)
            if target in normalized and k != target:
                raise ValueError(f'Conflicting config keys: {k!r} and {target!r}')
            if target == 'side_policy' and isinstance(v, str):
                v = EDGE_FALLBACK_VALUES.get(v, v)
            normalized[target] = v
        return cls(**normalized)
    # Above 0: find the edge on the side's averaged profile across the whole radius, then
    # measure each line within this many pixels. Allows large jumps without per-line false edges.
    refine: int = 0
    # Above 1: average this many neighbouring lines along the edge before measuring. Reduces
    # grain on fine, dense scans, where single-line gradients scatter.
    bin: int = 1
    # True: after measuring every frame, find each shot's gate size and use it to place a frame
    # with only one readable side. Needs side_policy 'available'.
    shot_size: bool = False
    shot_size_spread: float = 0.  # px; largest spread of a shot's measured gate sizes; 0 = max_disagreement/4
    # Above 0: in the shot pass, interpolate an unreliable axis across gaps up to this many frames.
    fill_gaps: int = 0
    cut_threshold: float = .1  # mean thumbnail change, fraction of signal range, marking a cut
    # Above 0: when an axis cannot be read (a slip beyond `radius`), search again this far, one
    # value or [x, y]. The wide result counts only if both opposite edges are found and agree.
    wide_radius: object = 0
    # Above 0: for soft, blurred gate edges, measure where each line crosses halfway between the
    # surround and the picture, within this many pixels of the edge, instead of the steepest
    # point. The halfway point of a blurred gate stays put when exposure changes.
    soft_edge: int = 0
    # True: when only one axis can be read, correct that axis and leave the other uncorrected,
    # rather than bypassing the frame. Needs side_policy 'available'.
    partial: bool = False
    # Above 0: judge an edge's consistency only among lines that show contrast, and require
    # at least this fraction of lines to show it. In dark scenes part of an edge is invisible
    # (a dark coat against a black surround); the visible part should still count.
    coverage: float = 0.
    # Above 0: find each edge by matching the reference frame's own edge profile (its gradient
    # across +-template pixels) on every line, by normalized correlation. Uses the whole ramp,
    # so it is far less noisy on soft edges, and ignores exposure changes.
    template: int = 0
    # Perforations as a vertical fallback: [x0, y0, x1, y1], a strip of the scan (not of the
    # gate) where perforations pass, and their spacing in pixels. When neither top nor bottom
    # edge can be read, the film's vertical position comes from the perforations' profile.
    perforations: tuple = ()
    perf_pitch: float = 0.
    register_perforations: bool = False
    edge_candidates: int = 1  # opt-in geometry-checked recovery; 1 keeps the standard path
    hole_rects: tuple = ()  # opt-in complete reference-hole rectangles, not a pitch-sized strip
    film_margin_patches: tuple = ()  # reference rectangles on independent exterior marks; exclusive mode
    # Exterior-mark mode: resolve frames whose marks disagree or drop out from the
    # neighbouring frames instead of bypassing them (film_margin.solve_sequence).
    mark_continuity: bool = True
    mark_similarity: bool = False
    mark_spread: float = 0.  # px; 0 picks max(4 x tolerance, 0.8% of the mark separation)
    mark_window: int = 6  # frames either side used for the local mark-disagreement trend
    mark_gap: int = 48  # longest gap interpolated or held; longer gaps fade to identity
    mark_fade: int = 8  # frames used to fade into and out of a long gap
    mark_min_run: int = 48  # shortest unanchored solved stretch kept beside a long gap
    mark_gain: object = 1.  # 0..1 scales the correction; 'auto' backs off when marks are noisier than the motion
    mark_min_snr: float = 1.5  # 'auto' only: below this motion-to-noise ratio nothing is applied
    # Exterior-mark mode: find cuts and keep each shot at its own median position, correcting
    # only movement inside the shot (shots printed or spliced at different heights stay put).
    mark_shot_reference: bool = False
    # Exterior-mark mode: separate marks for X (for example on the picture's printed vertical
    # edges) while film_margin_patches give Y. Each set keeps its own continuity and gain.
    mark_patches_x: tuple = ()
    mark_search_x: tuple = ()  # [x, y] search for the X marks; defaults to hole_search
    # Exterior-mark mode: re-measure failed frames with the search moved to the position
    # predicted from neighbouring agreeing frames (film slipping beyond the search radius).
    mark_recentre: bool = False
    # First frame (0-based, within the analysed range) of each shot, or [start, reference].
    # X marks take each shot's templates from its named reference, else its middle frame, since a
    # printed border can look different from shot to shot. Y marks change reference only for a
    # shot with a named reference; such a shot is solved on its own.
    mark_shots: tuple = ()
    # Exterior-mark mode: frames whose marks could not be read, or were clearly misread, are placed
    # by matching the picture to the nearest measured frames, only when those matches agree.
    mark_picture_fallback: bool = False
    hole_search: tuple = (48, 96)
    hole_tolerance: float = 2.
    single_edge_guard: float = 0.  # above this shift, a lone border needs hole corroboration
    edge_diagnostics: bool = False

    def validate(self, shape):
        h, w = shape[:2]
        l, t, r, b = self.gate
        if not (0 <= l < r < w and 0 <= t < b < h):
            raise ValueError('Gate must lie inside the source image')
        radii = self.radius if isinstance(self.radius, (list, tuple)) else [self.radius]
        tones = [side_polarity(self.polarity, s) for s in ('left', 'right', 'top', 'bottom')]
        if len(radii) not in (1, 2) or min(radii) < 2 or any(t not in ('dark', 'bright') for t in tones):
            raise ValueError('radius >= 2 and polarity/border_tone dark/bright required')
        if type(self.mark_similarity) is not bool or (self.mark_similarity and
                (len(self.film_margin_patches) != 2 or self.axes != 'xy' or not self.mark_continuity)):
            raise ValueError('exterior_mark_similarity requires two exterior marks, xy axes and continuity')
        if self.film_margin_patches:
            if (len(self.film_margin_patches) < 2 or self.sides or self.perforations or self.hole_rects
                    or self.shot_size or self.edge_diagnostics or self.partial):
                raise ValueError('Film margin mode needs at least two exterior marks, sides: [] and no other tracking mode')
            if (len(self.hole_search) != 2 or any(type(v) is not int or v < 2 for v in self.hole_search)
                    or not 0 < self.hole_tolerance <= 8 or not np.isfinite(self.max_shift)):
                raise ValueError('Invalid film margin search or tolerance')
            if (not np.isfinite(self.mark_spread) or self.mark_spread < 0
                    or any(type(v) is not int or v < 0 for v in (self.mark_window, self.mark_gap, self.mark_fade, self.mark_min_run))):
                raise ValueError('Exterior mark continuity needs a non-negative spread and whole-frame windows')
            if not (self.mark_gain == 'auto' or (type(self.mark_gain) in (int, float) and 0 <= self.mark_gain <= 1)):
                raise ValueError("exterior_mark_gain must be a number from 0 to 1 or 'auto'")
            if type(self.mark_min_snr) not in (int, float) or not 0 <= self.mark_min_snr < float('inf'):
                raise ValueError('exterior_mark_min_snr must be a finite number of 0 or more')
            if self.mark_similarity and self.mark_gain != 1:
                raise ValueError('exterior_mark_gain cannot be combined with exterior_mark_similarity')
            if self.mark_patches_x and (len(self.mark_patches_x) < 2 or self.axes != 'y' or self.mark_similarity
                                        or (self.mark_search_x and len(self.mark_search_x) != 2)):
                raise ValueError('exterior_mark_patches_x needs at least two marks, stabilize_axes "y" for the main marks '
                                 'and no exterior_mark_similarity')
            if type(self.mark_picture_fallback) is not bool or (self.mark_picture_fallback and self.mark_similarity):
                raise ValueError('exterior_mark_picture_fallback must be true or false and cannot be combined with exterior_mark_similarity')
            if type(self.mark_shot_reference) is not bool or (self.mark_shot_reference and self.mark_similarity):
                raise ValueError('exterior_mark_shot_reference must be true or false and cannot be combined with exterior_mark_similarity')
        if (not self.sides and not self.hole_rects and not self.film_margin_patches) or set(self.sides) - {'left', 'right', 'top', 'bottom'}:
            raise ValueError('Choose at least one valid side')
        if self.axes not in ('x', 'y', 'xy'):
            raise ValueError('axes must be x, y, or xy')
        if self.side_policy not in ('required', 'available'):
            raise ValueError('side_policy must be required or available')
        if self.refine < 0:
            raise ValueError('refine must be 0 or more')
        if self.bin < 1:
            raise ValueError('bin must be 1 or more')
        if self.perforations:
            x0, y0, x1, y1 = self.perforations
            if not (0 <= x0 < x1 <= w and 0 <= y0 < y1 <= h) or self.perf_pitch <= 0 or y1-y0 < 2*self.perf_pitch:
                raise ValueError('perforations need a strip inside the image, at least two pitches tall, and perf_pitch')
        if self.register_perforations:
            if (not self.perforations or not self.shot_size or 'y' not in self.axes
                    or not np.isfinite(self.max_shift) or self.max_shift < 2):
                raise ValueError('Shot sprocket registration needs a strip, shot_size, Y and a search range')
            if y1-y0-2*int(self.max_shift) < max(16, self.perf_pitch*2):
                raise ValueError('Sprocket strip must retain two pitches after allowing for the shift')
            if any(x0 < c and x1 > a and y0 < d and y1 > b for a,b,c,d in self.exclusions):
                raise ValueError('Use a sprocket strip outside the excluded regions')
        if self.hole_rects:
            if self.side_policy != 'available' or len(self.hole_rects)<2:
                raise ValueError('Hole tracking needs available-side policy and at least two complete holes')
            if len(self.hole_search)!=2 or any(not isinstance(v,int) or v<2 for v in self.hole_search) or not 0<self.hole_tolerance<=8:
                raise ValueError('Invalid hole search or geometry tolerance')
            pitches=[]
            if self.perf_pitch>0:pitches.append(self.perf_pitch)
            for i,rect in enumerate(self.hole_rects):
                x0,y0,x1,y1=rect
                if not (12<=x0<x1<=w-13 and 12<=y0<y1<=h-13) or min(x1-x0,y1-y0)<32:
                    raise ValueError('Hole rectangles need complete margins and dimensions >= 32 pixels')
                for e in self.exclusions:
                    if x0<e[2] and x1>e[0] and y0<e[3] and y1>e[1]:raise ValueError('Reference hole overlaps exclusion')
                for other in self.hole_rects[:i]:
                    if x0<other[2] and x1>other[0] and y0<other[3] and y1>other[1]:raise ValueError('Reference holes must not overlap')
                    if abs((x0+x1-other[0]-other[2])/2)<max(x1-x0,other[2]-other[0]):
                        pitch=abs((y0+y1-other[1]-other[3])/2)
                        pitches.append(pitch)
                        if self.hole_search[1]>=pitch/2:raise ValueError('Hole search must stay below half the same-column pitch')
                    if abs((y0+y1-other[1]-other[3])/2)<max(y1-y0,other[3]-other[1]):
                        spacing=abs((x0+x1-other[0]-other[2])/2)
                        if self.hole_search[0]>=spacing/2:raise ValueError('Hole search must stay below half the same-row spacing')
            if not pitches:raise ValueError('Set perf_pitch when no same-column reference spacing is visible')
            if self.hole_search[1]>=min(pitches)/2:raise ValueError('Hole search must stay below half the perforation pitch')
        if not np.isfinite(self.single_edge_guard) or self.single_edge_guard<0 or (self.single_edge_guard and not self.hole_rects):
            raise ValueError('Single-edge corroboration needs hole tracking and a nonnegative threshold')
        if self.template < 0 or (self.template and self.template < 3):
            raise ValueError('template must be 0, or 3 or more')
        if self.soft_edge < 0 or (self.soft_edge and self.soft_edge < 3):
            raise ValueError('soft_edge must be 0, or 3 or more')
        if not 0 <= self.coverage <= 1:
            raise ValueError('coverage must be between 0 and 1')
        if self.partial and self.side_policy != 'available':
            raise ValueError("partial needs side_policy 'available'")
        if self.shot_size and self.side_policy != 'available':
            raise ValueError("shot_size needs side_policy 'available'")
        if not (type(self.shot_size_spread) in (int, float) and 0 <= self.shot_size_spread < float('inf')):
            raise ValueError('per_shot_gate_size_spread must be a finite number of 0 or more')
        if self.fill_gaps < 0 or (self.fill_gaps and not self.shot_size):
            raise ValueError('fill_gaps must be 0 or more, and needs shot_size')
        if not isinstance(self.edge_candidates, int) or not 1 <= self.edge_candidates <= 8:
            raise ValueError('edge_candidates must be an integer from 1 to 8')
        wide = self.wide_radius if isinstance(self.wide_radius, (list, tuple)) else [self.wide_radius]
        if len(wide) not in (1, 2) or (any(wide) and min(wide) <= min(radii)):
            raise ValueError('wide_radius must be 0, or larger than radius')
        if self.cut_threshold <= 0:
            raise ValueError('cut_threshold must be above 0')
        if not (0 < self.min_support <= 1 and self.min_contrast > 0):
            raise ValueError('Invalid confidence thresholds')
        if min(self.max_spread, self.max_disagreement, self.max_shift) <= 0 or self.prefilter < 0:
            raise ValueError('Invalid safety limits')
        for rect in self.exclusions:
            if len(rect) != 4 or not (0 <= rect[0] < rect[2] <= w and 0 <= rect[1] < rect[3] <= h):
                raise ValueError('Invalid exclusion rectangle')
        for axis, sides in [('x', ('left', 'right')), ('y', ('top', 'bottom'))]:
            if axis in self.axes and not set(sides).intersection(self.sides) and not self.hole_rects and not self.film_margin_patches:
                raise ValueError(f'No enabled border constrains {axis}; disable that axis explicitly')


LUMA = np.array([[.0722, .7152, .2126]], np.float32)  # BGR order


class LazyDPX:
    """An uncompressed DPX frame that decodes only the regions analysis asks for. Edge strips,
    a sparse thumbnail and the perforation strip are a small part of a 4K scan, so this reads
    and converts far less than the whole frame. Indexing returns the same values gray() would
    give for the fully decoded frame."""
    def __init__(self, path):
        with open(path, 'rb') as f:
            head = f.read(2048)
        if head[:4] not in (b'SDPX', b'XPDS'):
            raise ValueError('Not a DPX file: '+str(path))
        order = '>' if head[:4] == b'SDPX' else '<'
        offset = struct.unpack(order+'I', head[4:8])[0]
        orientation, elements, width, height = struct.unpack(order+'HHII', head[768:780])
        descriptor, self.bits = head[800], head[803]
        packing, encoding = struct.unpack(order+'HH', head[804:808])
        if orientation or elements != 1 or descriptor != 50 or encoding:
            raise ValueError('Only uncompressed single-element top-left RGB DPX is supported: '+str(path))
        if self.bits == 16:
            self.data = np.memmap(path, order+'u2', 'r', offset, (height, width, 3))
        elif self.bits == 10 and packing == 1:
            self.data = np.memmap(path, order+'u4', 'r', offset, (height, width))
        else:
            raise ValueError(f'Unsupported DPX bit depth/packing {self.bits}/{packing}: '+str(path))
        self.shape = (height, width, 3)
        self.ndim, self.dtype = 3, np.dtype(np.uint16)

    def bgr(self, rows, cols):
        raw = np.asarray(self.data[rows, cols])
        if self.bits == 16:
            return raw[..., ::-1].astype(np.uint16)
        return np.stack([(raw >> 2 & 1023) << 6, (raw >> 12 & 1023) << 6, (raw >> 22 & 1023) << 6], axis=-1).astype(np.uint16)


class LazyGray:
    """Gray view of a LazyDPX: decodes and converts only the indexed region."""
    def __init__(self, frame):
        self.frame, self.shape, self.ndim = frame, frame.shape[:2], 2

    def __getitem__(self, key):
        rows, cols = key
        transpose = False
        # Analysis indexes with contiguous index arrays; read them as slices.
        if isinstance(rows, np.ndarray):
            rows = slice(int(rows[0]), int(rows[-1])+1)
        if isinstance(cols, np.ndarray):
            cols = slice(int(cols[0]), int(cols[-1])+1)
        return gray(self.frame.bgr(rows, cols))


def gray(image):
    if image is None:
        raise ValueError('Unreadable image')
    if isinstance(image, LazyGray):
        return image
    if isinstance(image, LazyDPX):
        return LazyGray(image)
    floating = np.issubdtype(image.dtype, np.floating)
    image = image.astype(np.float32)
    if floating and not np.isfinite(image).all():
        raise ValueError('Non-finite source pixels')
    if image.ndim == 2:
        return image
    # Alpha is never used for gate detection.
    return cv2.transform(np.ascontiguousarray(image[..., :3]), LUMA)


def gray_region(image, rows, cols):
    region = image.bgr(rows, cols) if isinstance(image, LazyDPX) else image[rows, cols]
    return gray(region)


def edge_measure(image, config, side, scale, center=None, radius=None, template=None):
    l, t, r, b = config.gate
    vertical = side in ('left', 'right')
    if center is None:
        center = {'left': l, 'right': r, 'top': t, 'bottom': b}[side]
    start, end = (t, b) if vertical else (l, r)
    # Avoid rounded corners. Sample fixed source rows/columns, never picture features.
    if radius is None:
        radius = config.radius
    radii = radius if isinstance(radius, (list, tuple)) else [radius]*2
    radius = radii[0] if vertical else radii[1]
    margin = max(radius + 3, int((end-start)*.08))
    scan = np.arange(int(start+margin), int(end-margin), dtype=int)
    limit = image.shape[1] if vertical else image.shape[0]
    # The 4-pixel gradient and the subpixel fit use 3 pixels each side, so pad the strip to
    # make `radius` the real search range; a template needs its own half-width as well.
    pad = 3+((len(template['profile'])-1)//2 if template is not None else 0)
    lo, hi = int(round(center))-radius-pad, int(round(center))+radius+pad+1
    if config.refine:  # A wide search may run past the scan; the found edge must not.
        lo, hi = max(lo, 2), min(hi, limit-2)
    if lo < 2 or hi > limit-2 or hi-lo < 8 or len(scan) < 16:
        return {'valid': False, 'reason': 'search_strip_outside_image_or_too_short'}
    strip = image[scan, lo:hi] if vertical else image[lo:hi, scan].T
    if config.prefilter:
        strip = cv2.GaussianBlur(strip, (0, 0), config.prefilter)
    eligible = np.ones(len(scan), bool)
    # Exclude whole scan lines if a rectangle intersects this search strip.
    for x0, y0, x1, y1 in config.exclusions:
        q0, q1, s0, s1 = (x0, x1, y0, y1) if vertical else (y0, y1, x0, x1)
        if q0 < hi and q1 > lo:
            eligible &= ~((scan >= s0) & (scan < s1))
    if config.bin > 1:
        groups = np.arange(len(scan))//config.bin
        count = np.bincount(groups, eligible, minlength=groups[-1]+1)
        summed = np.add.reduceat(strip*eligible[:, None], np.flatnonzero(np.diff(groups, prepend=-1)), axis=0)
        strip = summed/np.maximum(count, 1)[:, None].astype(np.float32)
        eligible = count >= config.bin/2  # Mostly excluded groups would measure too little.
        scan = np.arange(len(count))
    # A small finite difference measures boundary contrast rather than fine grain.
    g = (strip[:, 4:] - strip[:, :-4]) / scale
    sign = 1 if side in ('left', 'top') else -1
    if side_polarity(config.polarity, side) == 'bright':
        sign *= -1
    g *= sign
    if template is not None:
        return template_measure(g, eligible, scan, lo, config, template)
    if config.soft_edge:
        return soft_edge_measure(strip, g, eligible, scan, lo, side, config, scale)
    if config.refine:
        found = int(np.argmax(g.mean(axis=0)))
        g[:, :max(found-config.refine, 0)] = -np.inf
        g[:, found+config.refine+1:] = -np.inf
    indices = np.argmax(g, axis=1)
    rows = np.arange(len(scan))
    peak = g[rows, indices]
    positions = indices.astype(float) + lo + 2
    # Subpixel parabola around the gradient maximum.
    j = np.clip(indices, 1, g.shape[1]-2)
    a, v, c = g[rows, j-1], g[rows, j], g[rows, j+1]
    denom = a - 2*v + c
    denom = np.where(np.isfinite(denom), denom, 0)
    delta = np.divide(.5*(a-c), denom, out=np.zeros_like(v), where=np.abs(denom)>1e-8)
    positions += np.where((indices>0)&(indices<g.shape[1]-1), np.clip(delta, -.5, .5), 0)
    good = eligible & (peak >= config.min_contrast) & (indices > 0) & (indices < g.shape[1]-1)
    if np.count_nonzero(good) < 16 or np.count_nonzero(eligible) < 16:
        return {'valid': False, 'reason': 'insufficient_boundary_contrast'}
    position = float(np.median(positions[good]))
    inliers = good & (np.abs(positions-position) <= config.max_spread)
    support, failure = edge_support(inliers, good, eligible, config)
    if failure:
        return {'valid': False, 'reason': failure, 'support': support}
    center = float(np.median(positions[inliers]))
    return {'valid': True, 'position': center, 'support': support,
            'contrast': float(np.median(peak[inliers])),
            'scatter': float(1.4826*np.median(np.abs(positions[inliers]-center)))}


def perf_profile(image, config):
    """Vertical profile of the perforation strip, with slow light changes removed."""
    x0, y0, x1, y1 = config.perforations
    p = image[y0:y1, x0:x1].mean(axis=1).astype(np.float32).reshape(-1, 1)
    p = (p-cv2.GaussianBlur(p, (1, 0), sigmaX=1, sigmaY=config.perf_pitch/2)).ravel()
    return p-p.mean()


def perf_measure(image, config, reference):
    """Film's vertical shift from the perforations: correlation of the strip profile with the
    reference profile, within half a perforation pitch."""
    q = perf_profile(image, config)
    m = int(config.perf_pitch//2)
    if len(q) <= 2*m+16:
        return {'valid': False}
    p = reference[m:len(reference)-m]
    scores = []
    for shift in range(-m, m+1):
        w = q[m+shift:len(q)-m+shift]
        w = w-w.mean()
        d = np.sqrt((w*w).sum()*(p*p).sum())
        scores.append(float((w*p).sum()/d) if d > 1e-12 else 0.)
    scores = np.array(scores)
    k = int(np.argmax(scores))
    delta = 0.
    if 0 < k < len(scores)-1:
        a, v, c = scores[k-1:k+2]
        if abs(a-2*v+c) > 1e-9:
            delta = float(np.clip(.5*(a-c)/(a-2*v+c), -.5, .5))
    return {'valid': bool(scores[k] >= .6 and 0 < k < len(scores)-1), 'shift': k-m+delta, 'score': float(scores[k])}


def edge_profile(image, config, side, scale, position):
    """Mean gradient profile of an edge, +-config.template pixels around `position`."""
    h = config.template
    probe = {'radius': [h+6, h+6]}
    vertical = side in ('left', 'right')
    l, t, r, b = config.gate
    start, end = (t, b) if vertical else (l, r)
    margin = max(h+9, int((end-start)*.08))
    scan = np.arange(int(start+margin), int(end-margin), dtype=int)
    lo = int(round(position))-h-5
    hi = lo+2*h+11
    limit = image.shape[1] if vertical else image.shape[0]
    if lo < 2 or hi > limit-2:
        return None
    strip = image[scan, lo:hi] if vertical else image[lo:hi, scan].T
    if config.prefilter:
        strip = cv2.GaussianBlur(strip, (0, 0), config.prefilter)
    sign = (1 if side in ('left', 'top') else -1)*(-1 if side_polarity(config.polarity, side) == 'bright' else 1)
    g = ((strip[:, 4:]-strip[:, :-4])/scale*sign).mean(axis=0)  # index k is at lo+2+k
    centre = int(round(position))-lo-2
    profile = g[centre-h:centre+h+1]
    if len(profile) != 2*h+1 or profile.std() < 1e-6:
        return None
    # The profile is centred on a whole pixel; keep the reference's fractional part.
    return {'profile': (profile-profile.mean()).astype(np.float32), 'offset': position-(lo+2+centre)}


def template_measure(g, eligible, scan, lo, config, template):
    """Edge position on each line by normalized correlation with the reference edge profile."""
    t = template['profile']
    h = (len(t)-1)//2
    if g.shape[1] < len(t)+2:
        return {'valid': False, 'reason': 'search_strip_outside_image_or_too_short'}
    windows = np.lib.stride_tricks.sliding_window_view(g, len(t), axis=1)  # bins x shifts x taps
    centred = windows-windows.mean(axis=2, keepdims=True)
    norm = np.sqrt((centred**2).sum(axis=2))*np.sqrt((t**2).sum())
    score = np.divide((centred*t).sum(axis=2), norm, out=np.zeros(norm.shape, np.float32), where=norm > 1e-12)
    found = int(np.argmax(score.mean(axis=0)))
    if config.refine:  # Search each line only near the edge found on the average.
        score[:, :max(found-config.refine, 0)] = -1
        score[:, found+config.refine+1:] = -1
    best = np.argmax(score, axis=1)
    rows = np.arange(len(scan))
    peak = score[rows, best]
    j = np.clip(best, 1, score.shape[1]-2)
    a, v, c = score[rows, j-1], score[rows, j], score[rows, j+1]
    denom = a-2*v+c
    delta = np.divide(.5*(a-c), denom, out=np.zeros_like(v), where=np.abs(denom) > 1e-8)
    positions = best+np.where((best > 0) & (best < score.shape[1]-1), np.clip(delta, -.5, .5), 0)
    positions = positions+lo+2+h+template['offset']
    # Edge strength: projection of the line's profile on the template, relative to the template.
    window = centred[rows, best]
    strength = (window*t).sum(axis=1)/max(float((t*t).sum()), 1e-12)*float(t.max()-t.min())
    good = eligible & (peak >= .5) & (strength >= config.min_contrast) & (best > 0) & (best < score.shape[1]-1)
    if np.count_nonzero(good) < 16 or np.count_nonzero(eligible) < 16:
        return {'valid': False, 'reason': 'insufficient_boundary_contrast'}
    position = float(np.median(positions[good]))
    inliers = good & (np.abs(positions-position) <= config.max_spread)
    support, failure = edge_support(inliers, good, eligible, config)
    if failure:
        return {'valid': False, 'reason': failure, 'support': support}
    center = float(np.median(positions[inliers]))
    # Final position from the agreeing lines' mean correlation curve: every line adds
    # subpixel evidence, rather than one rounded peak each.
    curve = score[inliers].mean(axis=0)
    k = int(np.argmax(curve))
    if 0 < k < len(curve)-1:
        a, v, c = curve[k-1], curve[k], curve[k+1]
        d = a-2*v+c
        refined = k+(float(np.clip(.5*(a-c)/d, -.5, .5)) if abs(d) > 1e-8 else 0.)+lo+2+h+template['offset']
        if abs(refined-center) <= config.max_spread:
            center = refined
    return {'valid': True, 'position': center, 'support': support,
            'contrast': float(np.median(strength[inliers])),
            'scatter': float(1.4826*np.median(np.abs(positions[inliers]-center)))}


def edge_support(inliers, good, eligible, config):
    """Fraction of lines agreeing on the edge, and the reason it fails, if it does."""
    if config.coverage:
        seen = np.count_nonzero(good)/np.count_nonzero(eligible)
        if seen < config.coverage:
            return seen, 'insufficient_boundary_contrast'
        support = np.count_nonzero(inliers)/np.count_nonzero(good)
    else:
        support = np.count_nonzero(inliers)/np.count_nonzero(eligible)
    return float(support), ('inconsistent_boundary' if support < config.min_support else None)


def finish(row, partial=False, axes='xy'):
    """Set valid, reason, dx and dy from the per-axis results and any repairs recorded on the row."""
    shifts = row['axis_shift']
    missing = [a for a in axes if shifts[a] is None]
    notes = [f'{k}_'+','.join(row[k]) for k in ('one_side', 'perf', 'hole', 'filled', 'held', 'recovered') if row.get(k)]
    if row.get('strip_registration', {}).get('valid'):
        notes.append('registered_perforations_y')
    if row.get('required_fail'):
        valid, reason = False, row['base_reason']
    elif not missing:
        valid, reason = True, '; '.join(notes) or 'ok'
    elif partial and len(missing) < len(axes):
        # The unreadable axis stays uncorrected; the readable one is still corrected.
        valid, reason = True, '; '.join(['partial_'+','.join(missing)]+notes)
    else:
        valid, reason = False, row['axis_reason'].get(missing[0], row['base_reason'])
    row.update(valid=valid, reason=reason,
               dx=(shifts['x'] or 0.) if valid else 0., dy=(shifts['y'] or 0.) if valid else 0.)
    return row


def soft_edge_measure(strip, g, eligible, scan, lo, side, config, scale):
    """Half-level crossing on each line, around the edge found on the averaged profile."""
    found = int(np.argmax(g.mean(axis=0)))+2  # strip index of the averaged edge
    h = config.soft_edge
    a, b = max(found-h, 0), min(found+h+1, strip.shape[1])
    if b-a < 6:
        return {'valid': False, 'reason': 'search_strip_outside_image_or_too_short'}
    window = strip[:, a:b]
    # Orient every line so that it runs from surround to picture and rises.
    outside_first = side in ('left', 'top')
    if not outside_first:
        window = window[:, ::-1]
    if side_polarity(config.polarity, side) == 'bright':
        window = -window
    k = max(2, (b-a)//6)
    low, high = np.median(window[:, :k], axis=1), np.median(window[:, -k:], axis=1)
    contrast = (high-low)/scale
    mid = (low+high)/2
    above = window >= mid[:, None]
    # First crossing from the surround side, interpolated between the two samples around it.
    first = np.argmax(above, axis=1)
    rows = np.arange(len(scan))
    crossed = above.any(axis=1) & (first > 0)
    j = np.clip(first, 1, window.shape[1]-1)
    v0, v1 = window[rows, j-1], window[rows, j]
    frac = np.divide(mid-v0, v1-v0, out=np.zeros_like(v0), where=np.abs(v1-v0) > 1e-12)
    oriented = j-1+np.clip(frac, 0, 1)
    positions = (a+oriented if outside_first else b-1-oriented)+lo
    good = eligible & crossed & (contrast >= config.min_contrast)
    if np.count_nonzero(good) < 16 or np.count_nonzero(eligible) < 16:
        return {'valid': False, 'reason': 'insufficient_boundary_contrast'}
    position = float(np.median(positions[good]))
    inliers = good & (np.abs(positions-position) <= config.max_spread)
    support, failure = edge_support(inliers, good, eligible, config)
    if failure:
        return {'valid': False, 'reason': failure, 'support': support}
    center = float(np.median(positions[inliers]))
    return {'valid': True, 'position': center, 'support': support,
            'contrast': float(np.median(contrast[inliers])),
            'scatter': float(1.4826*np.median(np.abs(positions[inliers]-center)))}


PROBE_RADIUS = 24
CONTENT_GRID = 8


def content_points(gate, width, height):
    l, t, r, b = gate
    xs = np.floor(np.linspace(l+.2*(r-l), r-.2*(r-l), CONTENT_GRID)+.5).astype(int)
    ys = np.floor(np.linspace(t+.2*(b-t), b-.2*(b-t), CONTENT_GRID)+.5).astype(int)
    points = [(int(x), int(y)) for y in ys for x in xs]
    for side in range(4):
        for delta in range(-16, 16):
            x = (l if side == 0 else r)+delta if side < 2 else (l+r)//2
            y = (t+b)//2 if side < 2 else (t if side == 2 else b)+delta
            points.append((min(max(x, 0), width-1), min(max(y, 0), height-1)))
    return points


def content_signature(image, gate):
    """RGB samples in the picture and across gate edges, independent of the position probe.

    Store ungraded pixel values so the host can reject a blend/foreign picture even
    when its gate geometry happens to coincide with an analysed frame. Integer
    sampling and normalization are shared with the OFX implementation.
    """
    points = content_points(gate, image.shape[1], image.shape[0])
    if isinstance(image, LazyDPX):
        samples = np.array([image.bgr(slice(y, y+1), slice(x, x+1))[0, 0] for x, y in points])
    else:
        samples = np.array([image[y, x] for x, y in points])
    values = np.asarray(samples, np.float32)
    if np.issubdtype(image.dtype, np.integer):
        values /= np.iinfo(image.dtype).max
    if values.ndim == 1:
        values = np.repeat(values[..., None], 3, axis=-1)
    return values[..., :3][..., ::-1].reshape(-1).tolist()


def probe(image, gate, centers, polarity='dark', radius=PROBE_RADIUS):
    """A quick per-side gate position used only to recognise frames, never to correct them.
    The GateLock OFX plugin computes exactly the same thing (ofx/GateLockOFX.cpp, probe()) on
    frames around the one it renders and matches the pattern of weave against these values, so
    it finds the right analysis frame whatever frame numbers the host uses. For each side: the
    mean of evenly spaced lines across the middle 60% of the side, over 2*radius+5 pixels around
    the reference edge; the peak of the 4-pixel difference, refined by a parabola."""
    g = gray(image)
    l, t, r, b = gate
    h, w = g.shape[:2]
    out = {}
    for side, center in centers.items():
        c = int(round(center))
        vertical = side in ('left', 'right')
        start, end = (t, b) if vertical else (l, r)
        step = max(1, (end-start)//200)
        a, z = start+(end-start)//5, end-(end-start)//5
        limit = w if vertical else h
        if c-radius < 0 or c+radius+5 > limit or z <= a:
            out[side] = None
            continue
        strip = g[a:z:step, c-radius:c+radius+5] if vertical else g[c-radius:c+radius+5, a:z:step].T
        profile = np.asarray(strip, np.float64).mean(axis=0)
        d = profile[4:]-profile[:-4]
        d *= (1 if side in ('left', 'top') else -1)*(-1 if side_polarity(polarity, side) == 'bright' else 1)
        k = 1+int(np.argmax(d[1:-1]))
        if d[k] <= 0:
            out[side] = None
            continue
        curve = d[k-1]-2*d[k]+d[k+1]
        out[side] = float(c-radius+k+2+((d[k-1]-d[k+1])/(2*curve) if curve < 0 else 0.))
    return out


AXES = (('x', ('left', 'right')), ('y', ('top', 'bottom')))


def boundary_context(image, config, side, position, radius):
    """Normalized profiles on separate stretches straddling a physical boundary."""
    l, t, r, b = config.gate
    vertical = side in ('left', 'right')
    start, stop = (t, b) if vertical else (l, r)
    margin = max(2, (stop-start)//10)
    start, stop = start+margin, stop-margin
    centre = round(position)
    lo, hi = centre-radius, centre+radius+1
    limit = image.shape[1 if vertical else 0]
    if lo < 0 or hi > limit or stop-start < 24:
        return None
    strip = image[start:stop, lo:hi] if vertical else image[lo:hi, start:stop].T
    eligible = np.ones(stop-start, bool)
    for x0, y0, x1, y1 in config.exclusions:
        a, b, u, v = (x0,x1,y0,y1) if vertical else (y0,y1,x0,x1)
        if a < hi and b > lo:
            eligible[max(0,u-start):max(0,v-start)] = False
    profiles = []
    for indices in np.array_split(np.arange(len(eligible)), 6):
        used = indices[eligible[indices]]
        if len(used) < max(4, len(indices)//2):
            profiles.append(np.zeros(hi-lo, np.float32))
        else:
            profile = strip[used].mean(axis=0)
            profile -= profile.mean()
            norm = np.linalg.norm(profile)
            profiles.append(profile / norm if norm > 1e-8 else np.zeros_like(profile))
    return np.stack(profiles)


def edge_weight(edge, disagreement=0.):
    """How much one edge counts when both opposite edges are found. Fewer agreeing lines count
    less, since a weakly supported edge may be partly a picture edge. Per-line scatter measures
    random noise only; the disagreement between the two edges measures the bias this frame
    actually has, from a picture edge or a soft boundary. So scatter decides when the edges
    agree and stops deciding as they disagree. On real scans the tidier-looking edge was often
    the wrong one where the two disagreed by several pixels."""
    return edge['support']**2/(max(edge['scatter'], .05)**2+disagreement**2)


class Analyzer:
    def hypotheses(self, image, side, original):
        """Measure separate plausible boundary peaks; excluded lines never vote for a target."""
        c = self.config
        axis = 0 if side in ('left', 'right') else 1
        radii = c.wide_radius
        if not (any(radii) if isinstance(radii,(list,tuple)) else radii):radii=c.radius
        radius = radii[axis] if isinstance(radii, (list, tuple)) else radii
        centre = self.reference['edges'][side]['position']
        l, t, r, b = c.gate
        start, end = (t, b) if axis == 0 else (l, r)
        margin = max(radius+3, int((end-start)*.08))
        scan = np.arange(int(start+margin), int(end-margin))
        limit = image.shape[1] if axis == 0 else image.shape[0]
        lo, hi = max(2, int(centre)-radius-4), min(limit-2, int(centre)+radius+5)
        if len(scan) < 16 or hi-lo < 8:
            return [original] if original['valid'] else []
        strip = image[scan, lo:hi] if axis == 0 else image[lo:hi, scan].T
        eligible = np.ones(len(scan), bool)
        for x0, y0, x1, y1 in c.exclusions:
            q0, q1, s0, s1 = (x0,x1,y0,y1) if axis == 0 else (y0,y1,x0,x1)
            if q0 < hi and q1 > lo:
                eligible &= ~((scan >= s0) & (scan < s1))
        if eligible.sum() < 16:
            return [original] if original['valid'] else []
        profile = strip[eligible].mean(axis=0).astype(np.float32)
        if c.prefilter:
            profile = cv2.GaussianBlur(profile.reshape(1,-1), (0,0), c.prefilter).ravel()
        sign = (1 if side in ('left','top') else -1)*(-1 if side_polarity(c.polarity, side) == 'bright' else 1)
        strength = (profile[4:]-profile[:-4])*sign/self.scale
        order = np.argsort(strength)[::-1]
        centres, result = [], ([original] if original['valid'] else [])
        separation = max(4, min(12, c.template//2 or c.soft_edge//2 or 4))
        for k in order:
            position = float(k+lo+2)
            if strength[k] <= 0 or len(centres) >= c.edge_candidates:
                break
            if abs(position-centre) > radius or any(abs(position-v)<separation for v in centres):
                continue
            centres.append(position)
            measured = edge_measure(image,c,side,self.scale,position,
                                    max(4,min(c.refine or 6,12)),self.templates.get(side))
            if measured['valid'] and not any(abs(measured['position']-v['position'])<1 for v in result):
                result.append({**measured,'candidate':True})
        return result

    def recover_edges(self, row, sizes=None):
        """Recover only a unique translation supported by two independently measured sides."""
        edges = dict(row['edges']); recovered = []; audit = {}
        for axis, (low, high) in AXES:
            candidates = row.get('edge_hypotheses',{})
            if low not in candidates or high not in candidates:
                continue
            size = (sizes or {}).get(axis)
            if size is None:
                size = self.size(self.reference['edges'],axis)
            if size is None:
                continue
            pairs=[]
            for a in candidates[low]:
                for b in candidates[high]:
                    disagreement=abs(b['position']-a['position']-size)
                    half=(size-self.size(self.reference['edges'],axis))/2
                    x=self.reference['edges'][low]['position']-a['position']-half
                    y=self.reference['edges'][high]['position']-b['position']+half
                    if disagreement <= self.config.max_disagreement and max(abs(x),abs(y)) <= self.config.max_shift:
                        pairs.append((disagreement,-min(a['support'],b['support']), (x+y)/2,a,b))
            if not pairs:
                audit[axis]='no_agreeing_pair';continue
            if max(p[2] for p in pairs)-min(p[2] for p in pairs)>self.config.max_disagreement:
                audit[axis]='ambiguous_translations';continue
            best=min(pairs,key=lambda p:p[:2]);a,b=best[3:]
            changed=any(not edges[s]['valid'] or abs(edges[s]['position']-v['position'])>1e-6
                        for s,v in [(low,a),(high,b)])
            if changed:
                edges.update({low:a,high:b});recovered.append(axis)
                audit[axis]={'pair_disagreement':best[0],'correction':best[2]}
        return edges,recovered,audit

    def __init__(self, reference, config):
        config.validate(reference.shape)
        self.config, self.shape = config, reference.shape
        self.margin_tracker = None
        if config.film_margin_patches:
            from film_margin import FilmMarginTracker
            self.margin_tracker = FilmMarginTracker(reference, config, gray_region)
            self.reference = self.margin_tracker.measure(reference)
            return
        reference = gray(reference)
        self.scale = float(np.percentile(reference, 99)-np.percentile(reference, 1))
        if self.scale <= 1e-8:
            raise ValueError('Reference has no usable signal range')
        self.reference = self.measure(reference)
        if not self.reference['valid']:
            raise ValueError('Reference gate is unreliable: '+self.reference['reason'])
        if config.perforations:
            self.perf_ref = perf_profile(reference, config)
        self.hole_tracker = None
        if config.hole_rects:
            from perforation import HoleTracker
            self.hole_tracker = HoleTracker(reference,config.hole_rects,config.hole_search,
                                            self.scale,config.min_contrast,config.hole_tolerance,config.exclusions,
                                            side_polarity(config.polarity, 'left'))
        self.templates = {}
        if config.template:
            for s, e in self.reference['edges'].items():
                profile = edge_profile(reference, config, s, self.scale, e['position'])
                if profile is None:
                    raise ValueError('Cannot take the reference edge profile on the '+s)
                self.templates[s] = profile
            # Re-measure the reference with its own templates so every frame uses one method.
            self.reference = self.measure(reference)
            if not self.reference['valid']:
                raise ValueError('Reference gate is unreliable with templates: '+self.reference['reason'])

        self.context = {}
        if config.wide_radius and config.side_policy == 'available':
            for side, edge in self.reference['edges'].items():
                axis = 0 if side in ('left', 'right') else 1
                wide = config.wide_radius
                radius = wide[axis] if isinstance(wide, (tuple, list)) else wide
                if edge['valid'] and radius:
                    radius = max(8, min(radius+4, 64))
                    profile = boundary_context(reference, config, side, edge['position'], radius)
                    if profile is not None:
                        self.context[side] = (radius, profile)

    def retains_boundary(self, image, narrow, wide):
        """Veto an alias when the narrow reading still matches the reference surround."""
        for side, new in wide.items():
            old = narrow[side]
            if side not in self.context or not old['valid'] or not new['valid']:
                continue
            if abs(old['position']-new['position']) <= self.config.max_disagreement:
                continue
            radius, reference = self.context[side]
            scores = []
            for edge in (old, new):
                profile = boundary_context(image, self.config, side, edge['position'], radius)
                if profile is None:
                    break
                usable = np.any(reference, axis=1) & np.any(profile, axis=1)
                if usable.sum() < 3:
                    break
                # The edge centre and the surrounding narrow lines may differ by
                # a couple of pixels under weave or a change in edge softness.
                target = profile[usable]
                ref = reference[usable, 2:-2]
                ref = ref - ref.mean(axis=1, keepdims=True)
                matches = []
                for lag in range(5):
                    patch = target[:, lag:lag+ref.shape[1]]
                    patch = patch - patch.mean(axis=1, keepdims=True)
                    norm = np.linalg.norm(patch, axis=1)*np.linalg.norm(ref, axis=1)
                    matches.append(np.sum(ref*patch, axis=1)/np.maximum(norm, 1e-8))
                scores.append(float(np.max(np.median(matches, axis=1))))
            if len(scores) == 2 and scores[0] >= .65 and scores[0]-scores[1] >= .20:
                return True
        return False

    def measure(self, image, sides=None, radius=None):
        c = self.config
        # The operator's gate only finds the reference. After that, search around the measured
        # edge, so an inexact gate cannot take away part of the search range on one side.
        found = getattr(self, 'reference', {}).get('edges', {})
        templates = getattr(self, 'templates', {})
        edges = {s: edge_measure(image, c, s, self.scale, found[s]['position'] if s in found else None, radius,
                                 templates.get(s))
                 for s in (sides or c.sides)}
        if sides:  # A partial re-measurement; the caller solves it with the other edges.
            return {'edges': edges}
        return {**self.check(edges), 'edges': edges}

    def check(self, edges):
        c = self.config
        bad = [s for s, e in edges.items() if not e['valid']]
        if c.side_policy == 'available' and hasattr(self, 'reference'):
            # An axis with no valid side still fails; one missing side does not.
            for axis, sides in AXES:
                enabled = [s for s in sides if s in c.sides]
                if axis in c.axes and not any(edges[s]['valid'] for s in enabled):
                    return {'valid': False, 'reason': 'unreliable_'+','.join(enabled)}
            return {'valid': True, 'reason': 'ok'}
        # Otherwise selected sides are required. Exclude a missing side deliberately
        # rather than silently switching targets from frame to frame.
        return {'valid': not bad, 'reason': 'unreliable_'+','.join(bad) if bad else 'ok'}

    def signature(self, image):
        """Small picture of the gate's contents, for finding cuts. Not used to measure the gate."""
        l, t, r, b = self.config.gate
        cached = getattr(self, '_last', None)
        g = cached[1] if cached is not None and cached[0] is image else gray(image)
        # A sparse grid is enough to tell shots apart, and reads little of a lazy frame.
        step = max(1, min((b-t)//96, (r-l)//128))
        small = cv2.resize(np.ascontiguousarray(g[t:b:step, l:r:step]), (64, 48), interpolation=cv2.INTER_AREA)
        scale = getattr(self, 'scale', None)
        if scale is None:  # exterior-mark mode: fix the range from the first frame's picture area
            if getattr(self, '_signature_scale', None) is None:
                lo, hi = np.percentile(small, (1, 99))
                self._signature_scale = float(hi-lo) if hi > lo else 1.
            scale = self._signature_scale
        return small/scale

    def off_scan(self, image, axis, side, position):
        """Whether the edge opposite `side`, placed by the reference gate size, is off the scan."""
        low, high = dict(AXES)[axis]
        size = self.size(self.reference['edges'], axis)
        other = position+(size if side == low else -size)
        limit = image.shape[1] if axis == 'x' else image.shape[0]
        return not 4 < other < limit-4

    def size(self, edges, axis):
        low, high = dict(AXES)[axis]
        if low in edges and high in edges and edges[low]['valid'] and edges[high]['valid']:
            return edges[high]['position']-edges[low]['position']
        return None

    def solve(self, edges, sizes=None, perf=None, holes=None):
        """Corrections from measured edges. `sizes` gives this shot's gate size per axis; a side
        then aims for the reference centre rather than the reference edge. Each axis is solved on
        its own and kept in `axis_shift` (None if unreliable), with each side's own estimate in
        `side_shift`, but the frame is bypassed whole unless every axis is reliable."""
        reference = self.reference['edges']
        shifts, reasons, side_shift, axis_reason = {}, [], {}, {}
        for axis, (low, high) in AXES:
            if axis not in self.config.axes:
                shifts[axis] = 0.
                continue
            enabled = [s for s in (low, high) if s in self.config.sides]
            used = [s for s in enabled if edges[s]['valid']]
            if not used or (self.config.side_policy != 'available' and len(used) < len(enabled)):
                shifts[axis] = None
                axis_reason[axis] = ('unreliable_'+','.join(s for s in enabled if not edges[s]['valid'])) if enabled else 'unreliable_perforations_'+axis
                reasons.append(axis_reason[axis])
                continue
            half = 0.
            if sizes and sizes.get(axis) is not None:
                half = (sizes[axis]-self.size(reference, axis))/2
            values = [reference[s]['position']-edges[s]['position']+(half if s == high else -half) for s in used]
            side_shift.update(zip(used, values))
            if self.config.side_policy == 'available':
                weights = [edge_weight(edges[s], max(values)-min(values)) for s in used]
                shift = float(np.average(values, weights=weights))
            else:
                shift = float(np.mean(values))
            if max(values)-min(values) > self.config.max_disagreement:
                shift, axis_reason[axis] = None, 'opposing_edges_disagree_'+axis
            elif abs(shift) > self.config.max_shift:
                shift, axis_reason[axis] = None, 'unsafe_offset'
            if shift is None:
                reasons.append(axis_reason[axis])
            shifts[axis] = shift
        if shifts.get('y', 0.) is None and perf and perf.get('valid') and abs(perf['shift']) <= self.config.max_shift:
            # Neither vertical edge is usable: fall back to the perforations, which move with the film.
            reasons.remove(axis_reason.pop('y'))
            shifts['y'] = -perf['shift']
            perf_used = True
        else:
            perf_used = False
        if self.config.side_policy != 'available':
            # Required sides: report every missing side, as before.
            bad = [s for s in self.config.sides if not edges[s]['valid']]
            if bad:
                reasons = ['unreliable_'+','.join(bad)]
        row = {'edges': edges, 'axis_shift': shifts, 'side_shift': side_shift, 'axis_reason': axis_reason,
               'base_reason': reasons[0] if reasons else 'ok',
               'required_fail': self.config.side_policy != 'available' and bool(reasons)}
        if perf is not None:
            row['perf_measure'] = perf
        if perf_used:
            row['perf'] = ['y']
        if holes is not None:
            row['hole_measure']=holes
            for axis,sides in AXES:
                if axis not in self.config.axes:continue
                measured=holes['axes'][axis]
                used=[s for s in sides if s in edges and edges[s]['valid']]
                shift=row['axis_shift'][axis]
                if self.config.single_edge_guard and len(used)==1 and shift is not None and abs(shift)>self.config.single_edge_guard:
                    agrees=measured['valid'] and abs(shift+measured['shift'])<=self.config.hole_tolerance
                    row.setdefault('hole_guard',{})[axis]='corroborated' if agrees else 'not_corroborated'
                    if not agrees:row['axis_shift'][axis]=None;row['axis_reason'][axis]='uncorroborated_one_side_'+axis
                if row['axis_shift'][axis] is None and measured['valid']:
                    row['axis_shift'][axis]=-measured['shift'];row['axis_reason'].pop(axis,None)
                    row.setdefault('hole',[]).append(axis)
        return finish(row, self.config.partial, self.config.axes)

    def analyze(self, image):
        if image.shape != self.shape:
            raise ValueError('Source dimensions/channels changed')
        if self.margin_tracker is not None:
            return self.margin_tracker.measure(image)
        source, image = image, gray(image)
        # Lazy grayscale indexes the DPX on demand. Caching it would retain an
        # open file mapping after the caller releases the source on Windows.
        self._last = None if isinstance(image, LazyGray) else (source, image)
        edges = self.measure(image)['edges']
        result = self.solve(edges)
        probed = probe(image, self.config.gate, {k: e['position'] for k, e in self.reference['edges'].items()},
                       self.config.polarity)
        if self.config.wide_radius:
            # A slip beyond the search range: look wider, but only accept an axis whose opposite
            # edges are both found and agree, since a wide search can reach false edges. Also check
            # an axis resting on one edge: when the real gate has slipped out of range, that edge
            # may be a decoy beside the gate (a perforation, a scan edge).
            for axis, sides in AXES:
                enabled = [s for s in sides if s in self.config.sides]
                both = all(edges[s]['valid'] for s in enabled)
                if len(enabled) < 2 or (both and result['axis_shift'].get(axis) is not None):
                    continue
                if result['axis_shift'].get(axis) is not None:  # one edge: is it a decoy?
                    wide = self.measure(image, enabled, self.config.wide_radius)['edges']
                    trial = self.solve({**edges, **wide})
                    if all(wide[s]['valid'] for s in enabled) and trial['axis_shift'][axis] is not None:
                        if self.retains_boundary(image, edges, wide):
                            continue
                        edges = {**edges, **{s: {**e, 'wide': True} for s, e in wide.items()}}
                        continue
                    side = [s for s in enabled if edges[s]['valid']][0]
                    w, n = wide[side], edges[side]
                    # A stronger edge further out that also puts the opposite edge off the scan
                    # explains the missing edge; the nearer, weaker one does not.
                    if (w['valid'] and abs(w['position']-n['position']) > self.config.max_disagreement
                            and w['contrast'] > n['contrast'] and self.off_scan(image, axis, side, w['position'])):
                        edges = {**edges, side: {**w, 'wide': True}}
                    continue
                wide = self.measure(image, enabled, self.config.wide_radius)['edges']
                found = [s for s in enabled if wide[s]['valid']]
                if len(found) == 2 and self.solve({**edges, **wide})['axis_shift'][axis] is None:
                    # The two wide readings disagree: one is a decoy. Try the stronger edge alone.
                    found = [max(found, key=lambda s: wide[s]['contrast'])]
                if len(found) == 1:
                    # One edge is acceptable only when the gate size puts the other off the scan.
                    if not self.off_scan(image, axis, found[0], wide[found[0]]['position']):
                        continue
                    wide = {found[0]: wide[found[0]], [s for s in enabled if s != found[0]][0]:
                            {'valid': False, 'reason': 'off_scan'}}
                elif len(found) < 2:
                    continue
                trial = self.solve({**edges, **wide})
                if trial['axis_shift'][axis] is not None and not self.retains_boundary(image, edges, wide):
                    edges = {**edges, **{s: {**e, 'wide': True} for s, e in wide.items()}}
            result = self.solve(edges)
        if self.config.perforations:
            result = self.solve(edges, perf=perf_measure(image, self.config, self.perf_ref))
        if self.hole_tracker:
            result = self.solve(edges,perf=result.get('perf_measure'),holes=self.hole_tracker.measure(image,self.config.max_shift))
        if self.config.edge_candidates > 1:
            options={}
            for axis,sides in AXES:
                if axis not in self.config.axes or not all(s in self.config.sides for s in sides):
                    continue
                if all(edges[s]['valid'] for s in sides):
                    continue  # preserve two-edge measurements for the shot-size pass
                options.update({s:self.hypotheses(image,s,edges[s]) for s in sides})
            result['edge_hypotheses']=options
            if not self.config.shot_size:
                chosen,recovered,audit=self.recover_edges(result)
                # A recovered boundary can replace a perforation fallback. Attribute only
                # the evidence used by the new solution, as in the shot-size pass below.
                base = {k: v for k, v in result.items() if k not in ('perf','hole','hole_guard')}
                result={**base,**self.solve(chosen,perf=result.get('perf_measure'),holes=result.get('hole_measure')),
                        'candidate_audit':audit}
                if recovered:
                    result['recovered']=recovered;finish(result,self.config.partial,self.config.axes)
        result['probe'] = probed
        if self.config.edge_diagnostics:
            from perforation import edge
            box=list(self.config.gate)
            for i,side in enumerate(('left','top','right','bottom')):
                if result['edges'].get(side,{}).get('valid'):box[i]=result['edges'][side]['position']
            result['edge_diagnostics']={s:edge(image,box,s,self.scale,self.config.min_contrast,
                                              polarity=side_polarity(self.config.polarity, s)) for s in self.config.sides}
        result['content'] = content_signature(source, self.config.gate)
        return result


def x_mark_config(config):
    """Config for the separate X-mark tracker (`exterior_mark_patches_x`)."""
    return replace(config, axes='x', film_margin_patches=tuple(tuple(r) for r in config.mark_patches_x),
                   hole_search=tuple(config.mark_search_x or config.hole_search), mark_patches_x=(), mark_search_x=(),
                   mark_shot_reference=False, mark_shots=())


def merge_x_marks(rows, xrows):
    """Take X from the X-mark pass and keep Y from the main marks. A frame is applied when either
    axis is solved; the unsolved axis stays at zero."""
    for r, x in zip(rows, xrows):
        if not r['valid']:
            r['dy'] = 0.
        r['dx'] = float(x['dx']) if x['valid'] else 0.
        r['x_marks'] = {k: x.get(k) for k in ('valid', 'reason', 'mark_solution', 'film_margin_marks') if k in x}
        r['valid'] = bool(r['valid'] or x['valid'])


def find_shots(signatures, threshold):
    """Shot number per frame, from the change between neighbouring gate thumbnails. One odd frame
    between two that match each other (a flash, black or torn frame) is not a cut."""
    change = lambda a, b: float(np.mean(np.abs(signatures[a]-signatures[b]))) > threshold
    cut = [False]+[change(t-1, t) for t in range(1, len(signatures))]
    for t in range(1, len(signatures)-1):
        if cut[t] and cut[t+1] and not change(t-1, t+1):
            cut[t] = cut[t+1] = False
    return [int(v) for v in np.cumsum(cut)]


def solve_shots(analyzer, rows, signatures, registration_frames=None):
    """Second pass: replace each frame's solution using its shot's gate size, measured from
    frames that show both edges and agree. A shot without such frames uses the reference size."""
    shots = find_shots(signatures, analyzer.config.cut_threshold)
    if analyzer.config.register_perforations:
        from strip_registration import registration_shots
        shots = registration_shots(shots, signatures, analyzer.config)
    measured = {axis: {} for axis, _ in AXES}
    for axis in measured:
        for shot in set(shots):
            sizes = [analyzer.size(r['edges'], axis) for r, n in zip(rows, shots) if n == shot]
            sizes = sorted(v for v in sizes if v is not None)
            if sizes:
                # The gate cannot change size within a shot. Separate groups of sizes mean a
                # false edge for part of it, which may be most of it; keep the group nearest
                # the reference size.
                cuts = [i+1 for i, (a, b) in enumerate(zip(sizes, sizes[1:])) if b-a > analyzer.config.max_disagreement/2]
                groups = np.split(np.array(sizes), cuts)
                groups = [g for g in groups if len(g) >= max(3, len(sizes)//10)] or groups
                anchor = analyzer.size(analyzer.reference['edges'], axis)
                best = min(groups, key=lambda g: abs(np.median(g)-anchor))
                # Trust a shot's own size only with enough frames that agree closely. A few
                # two-edge frames may include a picture edge taken for the gate, and a wrong size
                # shifts every one-edge frame in the shot.
                length = sum(n == shot for n in shots)
                spread = float(np.median(np.abs(best-np.median(best))))
                allowed = analyzer.config.shot_size_spread or analyzer.config.max_disagreement/4
                if len(best) >= max(3, length//10) and spread <= allowed:
                    measured[axis][shot] = float(np.median(best))
    solved = []
    for row, shot in zip(rows, shots):
        # A shot without a trusted size of its own uses the reference size; borrowing another
        # shot's size can import that shot's error. Within a shot any constant size only
        # changes framing by a constant amount.
        sizes = {axis: known.get(shot) for axis, known in measured.items()}
        base = {k: v for k, v in row.items() if k not in ('perf','hole','hole_guard')}  # re-decided below
        edges,recovered,audit=analyzer.recover_edges(row,sizes) if analyzer.config.edge_candidates>1 else (row['edges'],[],{})
        solution={**base, **analyzer.solve(edges, sizes, row.get('perf_measure'),row.get('hole_measure')), 'shot': shot, 'gate_size': sizes}
        if audit:solution['candidate_audit']=audit
        if recovered:solution['recovered']=recovered;finish(solution,analyzer.config.partial,analyzer.config.axes)
        solved.append(solution)
    resolve_conflicts(solved, analyzer.config.max_disagreement, analyzer.config.partial,
                      analyzer.config.axes, analyzer.config.fill_gaps, analyzer.config.max_shift)
    if analyzer.config.fill_gaps:
        fill_gaps(solved, analyzer.config.fill_gaps, analyzer.config.partial, analyzer.config.axes)
    if analyzer.config.register_perforations:
        if registration_frames is None:
            raise ValueError('Provide original frames for shot sprocket registration')
        from strip_registration import apply_registration
        apply_registration(solved, registration_frames, analyzer.config, analyzer.scale, gray, finish)
    return solved


def bridge_side_switch(rows, start, axis, sides, last, limit, tolerance, max_shift):
    """Transfer the visible edge's *motion* into the established edge's coordinates.

    Both sides must be visible immediately before and after a short dropout.
    Their measured difference must persist, and the returning side must have
    been the previously selected physical edge.
    """
    first = rows[start]
    seen = [s for s in sides if s in first['side_shift']]
    if start == 0 or len(seen) != 1:
        return
    visible = seen[0]
    other = next(s for s in sides if s != visible)
    before = rows[start-1]
    if before['shot'] != first['shot'] or not all(s in before['side_shift'] for s in sides):
        return
    prev = before['side_shift']
    bias = prev[other]-prev[visible]
    if abs(last-prev[other]) > tolerance or abs(bias) <= 2*tolerance:
        return
    for end in range(start, min(len(rows), start+limit+1)):
        row = rows[end]
        if row['shot'] != first['shot'] or visible not in row['side_shift']:
            return
        if other not in row['side_shift']:
            if row['axis_shift'][axis] is None or abs(row['axis_shift'][axis]-row['side_shift'][visible]) > 1e-5:
                return
            continue
        next_bias = row['side_shift'][other]-row['side_shift'][visible]
        if abs(next_bias-bias) > 2*tolerance:
            return
        gap = rows[start:end]
        shifts = [r['side_shift'][visible]+bias+(next_bias-bias)*(j+1)/(len(gap)+1)
                  for j,r in enumerate(gap)]
        if any(abs(value) > max_shift for value in shifts):
            return
        for r, value in zip(gap, shifts):
            r['axis_shift'][axis] = value
            r.setdefault('bridged_side', {})[axis] = {'measured': visible, 'anchor': other}
            r.setdefault('filled', []).append(axis)
        return


def resolve_conflicts(rows, tolerance, partial=False, axes='xy', bridge=0, max_shift=np.inf):
    """Where opposite edges disagree, keep the edge that continues the previous frame's position
    within `tolerance`, if the other edge clearly does not. A picture line or scratch beside the
    gate moves one edge and not the other; real weave moves both."""
    for axis, sides in AXES:
        last, shot = None, None
        for i, r in enumerate(rows):
            if r['shot'] != shot:
                last, shot = None, r['shot']
            if r['axis_shift'].get(axis) is not None:
                if (bridge and last is not None and axis in axes
                        and abs(last-r['axis_shift'][axis]) > tolerance):
                    bridge_side_switch(rows, i, axis, sides, last, bridge, tolerance, max_shift)
                last = r['axis_shift'][axis]
                continue
            if last is None or r['axis_reason'].get(axis) != 'opposing_edges_disagree_'+axis:
                continue
            gaps = sorted((abs(r['side_shift'][s]-last), s) for s in sides if s in r['side_shift'])
            if len(gaps) == 2 and gaps[0][0] <= tolerance and gaps[1][0] >= 2*max(gaps[0][0], tolerance/2):
                kept = gaps[0][1]
                r['axis_shift'] = {**r['axis_shift'], axis: r['side_shift'][kept]}
                r.setdefault('one_side', []).append(kept)
                last = r['axis_shift'][axis]
    for r in rows:
        if r.get('one_side') or r.get('bridged_side'):
            finish(r, partial, axes)


def fill_gaps(rows, longest, partial=False, axes='xy'):
    """Where an axis is unreliable for at most `longest` frames of one shot, interpolate it
    linearly between the reliable frames either side, or hold the nearest one at the start or end
    of a shot, instead of bypassing the frame. A bypass during a film slip is itself a visible
    jump. Reliable axes keep their own values; review.txt lists every filled or held frame."""
    missing = {axis: [r['axis_shift'][axis] is None for r in rows] for axis, _ in AXES}
    for axis, gaps in missing.items():
        i = 0
        while i < len(rows):
            if not gaps[i]:
                i += 1
                continue
            j = i
            while j < len(rows) and gaps[j]:
                j += 1
            before, after = i-1, j
            shot = rows[i]['shot']
            # Neighbours count only if they are in the same shot and the whole gap is too.
            a = rows[before]['axis_shift'][axis] if before >= 0 and rows[before]['shot'] == shot else None
            b = rows[after]['axis_shift'][axis] if after < len(rows) and rows[after]['shot'] == shot else None
            inside = all(rows[k]['shot'] == shot for k in range(i, j))
            if j-i <= longest and inside and (a is not None or b is not None):
                at_edge = a is None or b is None
                if at_edge and not (before < 0 or after >= len(rows) or rows[before]['shot'] != shot or rows[after]['shot'] != shot):
                    i = j  # A neighbour exists in the shot but is unreliable; do not guess.
                    continue
                for k in range(i, j):
                    if at_edge:  # First or last frames of a shot: hold the nearest reliable value.
                        value = a if a is not None else b
                        rows[k].setdefault('held', []).append(axis)
                    else:
                        value = a+(b-a)*(k-before)/(after-before)
                        rows[k].setdefault('filled', []).append(axis)
                    rows[k]['axis_shift'] = {**rows[k]['axis_shift'], axis: value}
            i = j
    for r in rows:
        if r.get('filled') or r.get('held'):
            finish(r, partial, axes)


NUKE_LOBES = 32


def _nuke_curve(data, key, sign):
    return 'curve ' + ' '.join(f'x{r["frame"]} {sign*r[key]:.9g}' for r in data['frames'])


def export_nuke_transform(data, node_name='GateLock'):
    """A single native Transform. Use it where the shift must concatenate with other transforms;
    its Lanczos6 keeps about 0.93 of grain and detail against 0.997 for export_nuke's group."""
    # Nuke's default cubic pulls fractional shifts toward whole pixels, adding gate wobble.
    return ('Transform {\n translate {{'+_nuke_curve(data, 'dx', 1)+'} {'+_nuke_curve(data, 'dy', -1)+'}}\n'
            ' center {'+str(data['width']/2)+' '+str(data['height']/2)+'}\n'
            ' filter Lanczos6\n black_outside true\n'
            f' name {node_name}\n label "{node_name} translation | review flagged frames in JSON"\n}}\n')


def _lanczos_expression(offset, fraction, lobes):
    # Windowed sinc at offset+fraction; the tiny constant avoids 0/0 at a whole-pixel shift.
    t = f'({offset}+{fraction}+1e-7)'
    return f'{{sin(pi*{t})*sin(pi*{t}/{lobes})/(pi*pi*{t}*{t}/{lobes})}}'


def export_nuke(data, lobes=NUKE_LOBES, node_name='GateLock'):
    """A Group with editable dx/dy curves (pixels, image coordinates: right and
    down). Inside, two Matrix nodes apply a separable windowed sinc for the fractional part and
    an Impulse Transform moves whole pixels exactly, the same shift as render.py. Core nodes only,
    so it runs in Nuke Indie; measured 0.997 of detail kept on a grainy 4K scan."""
    taps = []
    for key in ('dx', 'dy'):
        fraction = f'(parent.{key}-floor(parent.{key}))'
        # Offsets -lobes..lobes; the last tap is outside the window for any fraction in [0, 1).
        taps.append([_lanczos_expression(o, fraction, lobes) for o in range(-lobes, lobes)]+['0'])
    horizontal = '{'+' '.join(taps[0])+'}'
    vertical = '\n'.join('   {'+t+'}' for t in taps[1])
    return (f'Group {{\n name {node_name}\n label "{node_name} sinc shift | review flagged frames in JSON"\n'
            f' addUserKnob {{20 {node_name}}}\n'
            ' addUserKnob {7 dx l "shift right (px)" R -50 50}\n dx {{'+_nuke_curve(data, 'dx', 1)+'}}\n'
            ' addUserKnob {7 dy l "shift down (px)" R -50 50}\n dy {{'+_nuke_curve(data, 'dy', 1)+'}}\n'
            '}\n'
            ' Input {\n  inputs 0\n  name Input1\n }\n'
            ' Matrix {\n  channels rgb\n  matrix {\n   '+horizontal+'\n  }\n  normalize true\n  name horizontal\n }\n'
            ' Matrix {\n  channels rgb\n  matrix {\n'+vertical+'\n  }\n  normalize true\n  name vertical\n }\n'
            ' Transform {\n  translate {{floor(parent.dx)} {-floor(parent.dy)}}\n'
            '  center {'+str(data['width']/2)+' '+str(data['height']/2)+'}\n'
            '  filter Impulse\n  black_outside true\n  name whole_pixels\n }\n'
            ' Output {\n  name Output1\n }\nend_group\n')


def export_fusion(data, first=0, tool_name='GateLock'):
    # Keys are numbered from `first`. The Resolve importer moves them to the clip's comp range.
    # FilterMethod 8 is Lanczos; Fusion's default (2, linear) visibly softens grain and detail.
    splines = []
    for axis, key, sign, size in [('X', 'dx', 1, data['width']), ('Y', 'dy', -1, data['height'])]:
        keys = ',\n'.join(f'[{first+i}] = {{ {0.5+sign*r[key]/size:.12g}, Flags = {{ Linear = true }} }}' for i, r in enumerate(data['frames']))
        splines.append(f'{tool_name}{axis} = BezierSpline {{ KeyFrames = {{\n{keys}\n}} }}')
    return f'''{{ Tools = ordered() {{
{tool_name} = Transform {{ Inputs = {{
Center = Input {{ SourceOp = "{tool_name}XY", Source = "Value" }},
Edges = Input {{ Value = 0 }},
FilterMethod = Input {{ Value = 8 }}
}}, ViewInfo = OperatorInfo {{ Pos = {{ 0, 0 }} }} }},
{tool_name}XY = XYPath {{ Inputs = {{
X = Input {{ SourceOp = "{tool_name}X", Source = "Value" }},
Y = Input {{ SourceOp = "{tool_name}Y", Source = "Value" }}
}} }},
'''+',\n'.join(splines)+f'\n}}, ActiveTool = "{tool_name}" }}\n'


def export_ofx(data, format_name='gatelock-ofx'):
    """OFX tracking sidecar: per frame its correction and the probe/content values the plugin uses
    to recognise it (see probe())."""
    c = data['config']
    # Unselected sides have no reference measurement. The host still needs finite
    # probe geometry, but their per-frame probes remain NaN and never vote.
    centers = {k: data['reference']['edges'].get(k, {}).get('position', v)
               for k, v in zip(('left', 'top', 'right', 'bottom'), c['gate'])}
    num = lambda v: 'nan' if v is None else f'{v:.6f}'
    version = 2 if all(len(r.get('content', [])) == (CONTENT_GRID*CONTENT_GRID+128)*3 for r in data['frames']) else 1
    if c.get('mark_similarity'):
        version = 3
    tone_key = 'border_tone' if format_name.startswith('film-gate-stabilizer') else 'polarity'
    tone_val = format_polarity_header(c.get('polarity', 'dark'))
    lines = [f'{format_name} {version}', f"size {data['width']} {data['height']}", f"{tone_key} {tone_val}",
             'gate '+' '.join(str(int(v)) for v in c['gate']),
             'centers '+' '.join(f'{centers[k]:.6f}' for k in ('left', 'right', 'top', 'bottom')),
             f"probe_radius {PROBE_RADIUS}", f"frames {len(data['frames'])}"]
    columns = '# frame source_number dx dy valid probe_left probe_right probe_top probe_bottom'
    if version == 3:
        lines.append('pivot ' + ' '.join(f'{v:.12g}' for v in data['mark_pivot']))
        columns += ' inverse_a inverse_b'
    lines.append(columns)
    for r in data['frames']:
        src_num = r.get('source_index')
        if src_num is None:
            digits = re.findall(r'(\d+)\D*$', Path(r.get('source', '')).name)
            src_num = digits[0] if digits else '-1'
        p = r.get('probe') or {}
        fields = [str(r['frame']), str(src_num), f"{r['dx']:.9f}", f"{r['dy']:.9f}",
                  str(int(bool(r['valid'])))]+[num(p.get(k)) for k in ('left', 'right', 'top', 'bottom')]
        if version == 2:
            fields += [f'{v:.9g}' for v in r['content']]
        if version == 3:
            fields += [f'{v:.12g}' for v in r['mark_similarity']]
        lines.append(' '.join(fields))
    return '\n'.join(lines)+'\n'


def read_dpx(path):
    """Uncompressed RGB DPX as BGR uint16. Film scans usually arrive as DPX, which OpenCV cannot decode."""
    with open(path, 'rb') as f:
        head = f.read(2048)
    if head[:4] not in (b'SDPX', b'XPDS'):
        raise ValueError('Not a DPX file: '+str(path))
    order = '>' if head[:4] == b'SDPX' else '<'
    offset = struct.unpack(order+'I', head[4:8])[0]
    orientation, elements, width, height = struct.unpack(order+'HHII', head[768:780])
    # Image element 1: signed, low data, low quantity, high data, high quantity (20 bytes),
    # then descriptor, transfer, colorimetric, bit depth, packing, encoding.
    descriptor, bits = head[800], head[803]
    packing, encoding = struct.unpack(order+'HH', head[804:808])
    if orientation or elements != 1 or descriptor != 50 or encoding:
        raise ValueError('Only uncompressed single-element top-left RGB DPX is supported: '+str(path))
    if bits == 16:
        data = np.fromfile(path, order+'u2', width*height*3, offset=offset).reshape(height, width, 3)
        return data[..., ::-1].astype(np.uint16)
    if bits == 10 and packing == 1:  # Method A: three samples in the top 30 bits of each word.
        words = np.fromfile(path, order+'u4', width*height, offset=offset).reshape(height, width)
        return np.dstack([(words >> 2 & 1023) << 6, (words >> 12 & 1023) << 6, (words >> 22 & 1023) << 6]).astype(np.uint16)
    raise ValueError(f'Unsupported DPX bit depth/packing {bits}/{packing}: '+str(path))


def read_image(path, lazy=False):
    if str(path).lower().endswith('.dpx'):
        return LazyDPX(path) if lazy else read_dpx(path)
    return cv2.imread(str(path), cv2.IMREAD_UNCHANGED)


def natural(path):
    return [int(s) if s.isdigit() else s for s in re.split(r'(\d+)', str(path))]


_WORKER = {}


def _start_worker(reference_path, config, hash_sources=True):
    _WORKER['analyzer'] = Analyzer(read_image(reference_path), Config(**config))
    _WORKER['hash'] = hash_sources


def file_sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as source:
        for chunk in iter(lambda: source.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def _analyze_path(path):
    """One frame: correction, cut signature and file hash. Runs in a worker process."""
    analyzer = _WORKER['analyzer']
    digest = file_sha256(path) if _WORKER.get('hash', True) else None
    image = read_image(path, lazy=True)  # uncompressed DPX: decode only what analysis reads
    if image is None:
        raise ValueError('Cannot decode '+path)
    row = analyzer.analyze(image)
    signature = analyzer.signature(image) if analyzer.config.shot_size or analyzer.config.mark_shot_reference else None
    analyzer._last = None
    return row, signature, digest


def main(canonical_names=False):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--input', required=True, help='Video file (.mov/.mp4/.mxf) or quoted image-sequence glob at native resolution')
    p.add_argument('--config', required=True, help='JSON configuration')
    p.add_argument('--output', required=True, help='New output directory; never overwritten')
    p.add_argument('--first', type=int, default=1, help='Nuke frame number of first input')
    p.add_argument('--fusion-first', type=int, default=0, help='Key frame of first input in Fusion .setting; the Resolve importer repositions keys')
    p.add_argument('--reference', type=int, default=0, help='Zero-based index of the reference frame (default 0, the first analysed frame)')
    p.add_argument('--start', type=int, default=0, help='Video input only: zero-based start frame')
    p.add_argument('--length', type=int, default=None, help='Video input only: number of frames to analyze')
    p.add_argument('--jobs', type=int, default=1, help='Image sequence: frames analysed in parallel processes; results are identical')
    p.add_argument('--no-hash', action='store_true', help='Skip the SHA-256 of each source file (faster; no provenance hashes)')
    p.add_argument('--legacy-names', action='store_true', help='Write legacy GateLock.* output filenames and header')
    args = p.parse_args()
    use_canonical = canonical_names and not args.legacy_names
    video_mode = is_video_path(args.input)
    config = Config.from_dict(json.loads(Path(args.config).read_text()))
    if video_mode:
        video_path = Path(args.input).resolve()
        if args.start < 0 or (args.length is not None and args.length <= 0):
            p.error('Invalid --start or --length for video input')
        ref_frame_idx = args.start + args.reference
        ref = read_video_frame(video_path, ref_frame_idx)
        source_sha = None if args.no_hash else file_sha256(video_path)
    else:
        paths = sorted(glob.glob(args.input), key=natural)
        if not paths or not 0 <= args.reference < len(paths):
            p.error('No inputs or invalid reference index')
        # Fail closed on skipped/duplicated sequence numbers.
        numbers = [re.search(r'(\d+)(?=\.[^.]+$)', Path(f).name) for f in paths]
        if len(paths)>1 and (not all(numbers) or any(int(b[1])-int(a[1]) != 1 for a,b in zip(numbers,numbers[1:]))):
            p.error('Use one contiguous image sequence with numeric frame suffixes')
        ref = read_image(paths[args.reference])
        if ref is None:
            p.error('Cannot decode reference; export a supported lossless analysis sequence')
    analyzer = Analyzer(ref, config)
    out = Path(args.output)
    out.mkdir(parents=True, exist_ok=False)
    data = {'schema': 'film-gate-stabilizer-1' if use_canonical else 'gatelock-1',
            'coordinates': 'top-left pixels; dx/dy are corrections',
            'width': ref.shape[1], 'height': ref.shape[0], 'config': asdict(config),
            'fusion_first': args.fusion_first,
            'reference_index': args.reference, 'reference': analyzer.reference,
            'frames': [], 'versions': {'opencv': cv2.__version__, 'numpy': np.__version__}}
    signatures = []
    if video_mode:
        data['source_video'] = str(video_path)
        data['source_video_sha256'] = source_sha
        for i, (src_idx, image) in enumerate(iter_video_frames(video_path, start=args.start, length=args.length)):
            row = analyzer.analyze(image)
            if config.shot_size or config.mark_shot_reference:
                signatures.append(analyzer.signature(image))
            analyzer._last = None
            row.update(frame=args.first+i, source=f'{video_path}#{src_idx}', source_index=src_idx, sha256=None)
            data['frames'].append(row)
        total_frames = len(data['frames'])
        if not total_frames:
            p.error('No frames decoded from video input')
    else:
        if args.jobs > 1:
            import multiprocessing
            with multiprocessing.get_context('spawn').Pool(args.jobs, _start_worker, (paths[args.reference], asdict(config), not args.no_hash)) as pool:
                results = pool.map(_analyze_path, paths, chunksize=4)
        else:
            _WORKER['analyzer'], _WORKER['hash'] = analyzer, not args.no_hash
            results = map(_analyze_path, paths)
        for i, (path, (row, signature, digest)) in enumerate(zip(paths, results)):
            if config.shot_size or config.mark_shot_reference:
                signatures.append(signature)
            row.update(frame=args.first+i, source=str(Path(path).resolve()), sha256=digest)
            data['frames'].append(row)
        total_frames = len(paths)
    if config.film_margin_patches:
        from film_margin import apply_gain, mark_centres, recentre, solve_sequence, solve_similarity
        if video_mode:
            read_frame = lambda i: read_video_frame(video_path, args.start+i)
        else:
            read_frame = lambda i: read_image(paths[i])
        count = len(data['frames'])
        # exterior_mark_shots: shot starts, each an index or [start, reference]. X marks take each shot's
        # templates from its named reference, else its middle frame; Y marks only from a named one.
        named = {}
        for v in config.mark_shots:
            start, ref_i = (v, None) if isinstance(v, (int, float)) else (v[0], v[1])
            named[int(start)] = None if ref_i is None else int(ref_i)
        starts = sorted({0, *(k for k in named if 0 < k < count)})
        segments = list(zip(starts, starts[1:]+[count]))
        mids = [named.get(a) if named.get(a) is not None else ((a+b)//2 if len(segments) > 1 else args.reference)
                for a, b in segments]
        ymids = [named.get(a) for a, _ in segments]
        if len(segments) > 1:
            data['mark_shot_references'] = [[a, b, m] for (a, b), m in zip(segments, mids)]

        def mark_pass(cfg, refs, rows=None, first=None):
            analyzers = [first if m is None else Analyzer(read_frame(m), cfg) for m in refs]
            if rows is None or any(m is not None for m in refs):
                images = (iter_video_frames(video_path, start=args.start, length=args.length) if video_mode
                          else ((None, read_image(path, lazy=True)) for path in paths))
                fresh = []
                for i, (_, image) in enumerate(images):
                    k = next(k for k, (a, b) in enumerate(segments) if a <= i < b)
                    fresh.append(analyzers[k].analyze(image))
                    analyzers[k]._last = None
                if len(fresh) != count:
                    raise ValueError('Mark pass decoded a different number of frames')
                if rows is not None:
                    for row, new in zip(rows, fresh):
                        row.update(new)
                    fresh = rows
                rows = fresh
            kept = []
            for (a, b), an in zip(segments, analyzers):
                part = rows[a:b]
                if cfg.mark_recentre:
                    kept += [a+j for j in recentre(part, an.margin_tracker, lambda j, a=a: read_frame(a+j), cfg)]
                solve_sequence(part, cfg)
                rows[a:b] = part
            return rows, kept

        _, kept = mark_pass(config, ymids, data['frames'], analyzer)
        if config.mark_recentre:
            data['mark_recentred'] = kept
        data['mark_gain'] = apply_gain(data['frames'], config)
        merged_config = config
        if config.mark_patches_x:
            xconfig = x_mark_config(config)
            data['x_mark_shots'] = [[a, b, m] for (a, b), m in zip(segments, mids)]
            xrows, kept = mark_pass(xconfig, mids)
            if config.mark_recentre:
                data['x_mark_recentred'] = kept
            data['mark_gain'].update(apply_gain(xrows, xconfig))
            merge_x_marks(data['frames'], xrows)
            data['x_mark_config'] = asdict(xconfig)
            merged_config = replace(config, axes='xy', mark_patches_x=())
        if config.mark_picture_fallback:
            from film_margin import picture_fallback
            from film_margin import PICTURE_REACH
            reader = read_frame
            if video_mode:
                # Requests run forward with a short look-back, so decode once in order and keep a window.
                frames_in = iter_video_frames(video_path, start=args.start, length=args.length)
                window, last = {}, [-1]

                def reader(i):
                    while last[0] < i:
                        last[0] += 1
                        window[last[0]] = next(frames_in)[1]
                        for old in [j for j in window if j < last[0]-2*PICTURE_REACH-2]:
                            del window[old]
                    return window[i] if i in window else read_frame(i)
            data['picture_fallback'] = picture_fallback(data['frames'], config, reader, segments, bool(config.mark_patches_x))
        if config.mark_shot_reference:
            from film_margin import apply_shot_reference
            data['mark_shot_offsets'] = apply_shot_reference(data['frames'], merged_config, find_shots(signatures, config.cut_threshold))
        if config.mark_similarity:
            centres = mark_centres(config)
            data['mark_pivot'] = centres.mean(axis=0).tolist()
            solve_similarity(data['frames'], config, centres)
    if config.shot_size:
        registration_frames = None
        if config.register_perforations:
            if video_mode:
                registration_frames = (image for _, image in iter_video_frames(video_path, args.start, args.length))
            else:
                registration_frames = (read_image(path, lazy=True) for path in paths)
        data['frames'] = solve_shots(analyzer, data['frames'], signatures, registration_frames)
    prefix = 'FilmGateStabilizer' if use_canonical else 'GateLock'
    ofx_format = 'film-gate-stabilizer-ofx' if use_canonical else 'gatelock-ofx'
    (out/'analysis.json').write_text(json.dumps(data, indent=2, allow_nan=False)+'\n')
    (out/f'{prefix}.ofx.txt').write_text(export_ofx(data, format_name=ofx_format))
    if not config.mark_similarity:
        (out/f'{prefix}.nk').write_text(export_nuke(data, node_name=prefix))
        (out/f'{prefix}_transform.nk').write_text(export_nuke_transform(data, node_name=prefix))
        (out/f'{prefix}.setting').write_text(export_fusion(data, args.fusion_first, tool_name=prefix))
    flagged = [r['frame'] for r in data['frames'] if not r['valid']]
    guessed = [r['frame'] for r in data['frames'] if r.get('filled') or r.get('held') or r.get('one_side')
               or r.get('hole') or r.get('mark_solution') or r['reason'].startswith('partial')]
    recovered = [r['frame'] for r in data['frames'] if r.get('recovered')]
    cuts = [r['frame'] for a, r in zip(data['frames'], data['frames'][1:]) if r.get('shot') != a.get('shot')]
    (out/'review.txt').write_text('Bypassed frames (identity transform): '+str(flagged)+'\n'
                                  +('Frames solved from one edge, interpolated, held or corrected on one axis: '+str(guessed)+'\n' if guessed else '')
                                  +('Frames recovered from alternative measured boundary pairs: '+str(recovered)+'\n' if recovered else '')
                                  +('Cuts found before frames: '+str(cuts)+'\n' if config.shot_size or config.mark_shot_reference else '')
                                  +'Review every shot at playback speed.\n')
    if config.register_perforations:
        fallback = [r['frame'] for r in data['frames'] if not r['strip_registration']['valid']]
        weak = [r['frame'] for r in data['frames'] if r['strip_registration']['valid']
                and r['strip_registration']['frame_line_score'] < .60]
        with (out/'review.txt').open('a') as review:
            review.write(f'Shot sprocket registration used on {total_frames-len(fallback)}/{total_frames} frames.\n')
            review.write(f'Frames without a shot sprocket solution: {fallback}\n')
            review.write(f'Inspect weaker frame-line matches (score below 0.60): {weak}\n')
    if config.film_margin_patches:
        solutions = {}
        for r in data['frames']:
            if r.get('mark_solution'):
                solutions.setdefault(r['mark_solution'], []).append(r['frame'])
        with (out/'review.txt').open('a') as review:
            for how, label in (('spread', 'marks disagreeing steadily (film bend or rotation), median used'),
                               ('one_mark', 'one mark kept, consistent with neighbouring frames'),
                               ('interpolated', 'interpolated between solved frames'),
                               ('held', 'held from the nearest solved frame'),
                               ('faded', 'faded towards identity across a long gap')):
                if solutions.get(how):
                    review.write(f'Exterior marks, {label}: {solutions[how]}\n')
            for axis, frames in (data.get('picture_fallback') or {}).items():
                if frames:
                    review.write(f'{axis.upper()} placed by matching the picture to nearby measured frames (marks unreadable or misread): '
                                 f'{[data["frames"][i]["frame"] for i in frames]}\n')
            if config.mark_patches_x:
                xs = {}
                for r in data['frames']:
                    how = (r.get('x_marks') or {}).get('mark_solution')
                    if how:
                        xs.setdefault(how, []).append(r['frame'])
                    elif not (r.get('x_marks') or {}).get('valid', True):
                        xs.setdefault('unsolved', []).append(r['frame'])
                for how, frames in xs.items():
                    review.write(f'X marks, {how}: {frames}\n')
            review.write('For exterior film marks, select Use Frame Numbers. Analysis frame = timeline frame + tracking frame offset.\n')
            for axis, g in data['mark_gain'].items():
                ratio = g['motion_to_noise']
                review.write(f'Exterior marks, {axis}: measured motion is '
                             + ('not measurable' if ratio is None else f'{ratio:.2f} x the marks\' own disagreement noise')
                             + f' ({g["pairs"]} frame pairs); correction gain {g["gain"]:.3f}.\n')
                if ratio is None and config.mark_gain == 'auto':
                    review.write(f'  The {axis} marks were never all read on neighbouring frames, so "auto" applies no {axis} correction. '
                                 'Move the marks to features visible on every frame.\n')
                elif ratio is None and config.mark_gain == 1:
                    review.write(f'  The {axis} marks were never all read on neighbouring frames, so the {axis} correction is not '
                                 'corroborated. Consider "exterior_mark_gain": "auto", which then applies none.\n')
                if ratio is not None and ratio < 2 and config.mark_gain == 1:
                    review.write(f'  The {axis} correction may add jitter: the marks are nearly as noisy as the film motion. '
                                 'Consider "exterior_mark_gain": "auto", or check the result against the printed frame line.\n')
            if config.mark_similarity:
                review.write('Rotate-and-scale requires the OFX renderer with v3 tracking support.\n')
                for how in ('measured', 'interpolated', 'held', 'faded'):
                    selected = [r['frame'] for r in data['frames'] if r.get('mark_similarity_source') == how]
                    if selected:
                        review.write(f'Rotation and scale, {how}: {selected}\n')
    if config.hole_rects:
        with (out/'review.txt').open('a') as review:
            review.write('Measured perforation-hole axes are attributed as hole_x/hole_y; review every refusal.\n')
            if len(config.sides)<2:
                review.write('Perforation-only recognition: use verified manual OFX frame offset or exported curves. Match by Image is not supported for this setup.\n')
    summary = {'frames': total_frames, 'bypassed': flagged, 'guessed': guessed, 'output': str(out.resolve())}
    if recovered:
        summary['recovered'] = recovered
    print(json.dumps(summary))


if __name__ == '__main__':
    main()
