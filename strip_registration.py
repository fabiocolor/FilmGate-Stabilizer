"""Shot-relative vertical registration for scans with an exposed perforation strip.

The repeating holes provide candidate positions. The two frame-line neighbourhoods
supply independent evidence for the pitch branch and the fine displacement.
Coordinates and search limits are in original scan pixels.
"""
from itertools import groupby
import tempfile

import cv2
import numpy as np


def registration_shots(shots, signatures, config):
    """Keep a shot together when a large translation explains an apparent cut."""
    boundaries = np.diff(shots, prepend=shots[0]) != 0
    height, width = signatures[0].shape
    l, t, r, b = config.gate
    xs = min(width//4, max(1, int(np.ceil(config.max_shift*width/(r-l)))))
    ys = min(height//4, max(1, int(np.ceil(config.max_shift*height/(b-t)))))
    for i in np.flatnonzero(boundaries):
        previous = np.ascontiguousarray(signatures[i-1][ys:-ys, xs:-xs], dtype=np.float32)
        if previous.std() < .02:
            continue
        current = np.ascontiguousarray(signatures[i], dtype=np.float32)
        scores = cv2.matchTemplate(current, previous, cv2.TM_CCOEFF_NORMED)
        _, corr, _, (x,y) = cv2.minMaxLoc(scores)
        patch = current[y:y+previous.shape[0], x:x+previous.shape[1]]
        if patch.std() < .02 or np.mean(np.abs(patch-previous)) >= 2*config.cut_threshold:
            continue
        # A closing iris changes the outer part first. Require the central image
        # to corroborate the same translation if the larger patch is marginal.
        cy, cx = previous.shape[0]//4, previous.shape[1]//4
        core = previous[cy:-cy, cx:-cx]
        area = patch[cy-2:patch.shape[0]-cy+2, cx-2:patch.shape[1]-cx+2]
        core_match = False
        if .68 <= corr < .75 and core.std() >= .03:
            _, score, _, (u,v) = cv2.minMaxLoc(cv2.matchTemplate(area, core, cv2.TM_CCOEFF_NORMED))
            target = area[v:v+core.shape[0], u:u+core.shape[1]]
            core_match = (score >= .95 and target.std() >= .03
                          and np.mean(np.abs(core-target)) < config.cut_threshold)
        if corr >= .75 or core_match:
            boundaries[i] = False
    return np.cumsum(boundaries).tolist()


def profile_sample(image, config, scale):
    """One perforation profile and nine separated profiles across the frame lines."""
    left, top, right, bottom = config.perforations
    height = image.shape[0]
    sample = np.zeros((10, height), np.float32)
    sample[0, top:bottom] = image[top:bottom, left:right].mean(axis=1)/scale
    l, _, r, _ = config.gate
    span = r-l
    for band, fraction in enumerate(np.linspace(.08, .92, 9), start=1):
        x = round(l+fraction*span)
        radius = max(1, round(.03*span))
        if any(a < x+radius and c > x-radius for a, _, c, _ in config.exclusions):
            continue
        sample[band] = image[:, x-radius:x+radius].mean(axis=1)/scale
    bands = sample[1:]
    bands[:] = cv2.GaussianBlur(bands, (9, 1), 1.3)-cv2.GaussianBlur(bands, (61, 1), 10)
    return sample


def peak_fraction(scores, i):
    if i <= 0 or i+1 >= len(scores):
        return 0.
    a, b, c = map(float, scores[i-1:i+2])
    curvature = a-2*b+c
    return float(np.clip(.5*(a-c)/curvature, -.5, .5)) if curvature < -1e-8 else 0.


def frame_line_scores(reference, current, config, shifts):
    """Per-displacement agreement in separate columns at the top and bottom margins."""
    pitch = config.perf_pitch
    half = max(6, round(pitch/8))
    step = max(1, round(pitch*.225))
    height = reference.shape[1]
    votes = []
    for side, centre in (('top', config.gate[1]), ('bottom', config.gate[3])):
        if side not in config.sides:
            continue
        for template, target in zip(reference[1:], current[1:]):
            scores = np.full(len(shifts), -1., np.float32)
            for offset in (-step, 0, step):
                lo, hi = centre+offset-half, centre+offset+half
                if lo < 0 or hi > height or template[lo:hi].std() < .002:
                    continue
                first = max(shifts[0], -lo)
                last = min(shifts[-1], height-hi)
                if last < first:
                    continue
                corr = cv2.matchTemplate(target[lo+first:hi+last, None],
                                         template[lo:hi, None], cv2.TM_CCOEFF_NORMED).ravel()
                view = scores[first-shifts[0]:last-shifts[0]+1]
                np.maximum(view, corr, out=view)
            votes.append(scores)
    if not votes:
        return np.zeros(len(shifts))
    votes = np.stack(votes)
    usable = votes > -1.
    count = usable.sum(axis=0)
    return np.divide(np.where(usable, votes, 0.).sum(axis=0), count,
                     out=np.zeros(len(shifts)), where=count >= 3)


def measure_displacement(reference, current, config):
    _, top, _, bottom = config.perforations
    radius = int(config.max_shift)
    ref = reference[0, top+radius:bottom-radius]
    src = current[0, top:bottom]
    if ref.std() < .005 or src.std() < .005:
        return None
    holes = cv2.matchTemplate(src[:, None], ref[:, None], cv2.TM_CCOEFF_NORMED).ravel()
    shifts = np.arange(-radius, radius+1)
    # The peak must be bracketed. At the search limit its true position is unknown.
    ids = np.flatnonzero((holes[1:-1] >= .6) & (holes[1:-1] > holes[:-2])
                         & (holes[1:-1] >= holes[2:]))+1
    if not len(ids):
        return None
    fine = max(2, min(8, round(config.perf_pitch*.02)))
    context = max(fine, round(config.perf_pitch*.10))
    lines = frame_line_scores(reference, current, config, shifts)
    candidates = []
    for peak in sorted(ids, key=lambda i: -holes[i]):
        if any(abs(peak-previous[1]) < config.perf_pitch/3 for previous in candidates):
            continue
        lo, hi = max(0, peak-context), min(len(holes), peak+context+1)
        support = float(np.max(lines[lo:hi]))
        score = float(holes[peak])+max(0., support-.35)
        candidates.append((score, int(peak), support))
    candidates.sort(reverse=True)
    score, peak, support = candidates[0]
    # Once the search spans a whole pitch, a peak inside the window may be an
    # alias of a hole just beyond its end. Demand some independent margin evidence.
    if 2*radius >= config.perf_pitch and support < .30:
        return None
    if len(candidates) > 1 and score-candidates[1][0] < .10:
        return None
    lo, hi = max(0, peak-fine), min(len(holes), peak+fine+1)
    j = lo+int(np.argmax(lines[lo:hi]))
    refine = lines[j] >= .6 and abs(peak-j) < fine and 0 < j < len(holes)-1
    shift = shifts[j]+peak_fraction(lines, j) if refine else shifts[peak]+peak_fraction(holes, peak)
    return dict(displacement=float(shift), hole_score=float(holes[peak]),
                frame_line_score=support, refined=bool(refine))


def apply_registration(rows, images, config, scale, grayscale, finish):
    """Spool one shot at a time so a long scan does not retain full images or profiles in RAM."""
    images = iter(images)
    offset = 0
    for _, group in groupby(rows, key=lambda row: row['shot']):
        shot = list(group)
        anchor = shot[len(shot)//2].get('frame', offset+len(shot)//2)
        offset += len(shot)
        with tempfile.TemporaryFile() as spool:
            for row in shot:
                image = next(images, None)
                if image is None:
                    raise ValueError('Missing source frame in perforation registration pass')
                sample = profile_sample(grayscale(image), config, scale)
                spool.write(sample.tobytes())
            middle = len(shot)//2
            spool.seek(middle*sample.nbytes)
            reference = np.frombuffer(spool.read(sample.nbytes), np.float32).reshape(sample.shape)
            spool.seek(0)
            matches = []
            for row in shot:
                current = np.frombuffer(spool.read(sample.nbytes), np.float32).reshape(sample.shape)
                matches.append(measure_displacement(reference, current, config))
        good = [m['displacement'] for m in matches if m is not None]
        # Preserve typical framing in this shot. A reference with an unusually high or
        # low perforation phase must not move the entire shot by that displacement.
        centre = float(np.median(good)) if len(good) >= max(3, (len(shot)+1)//2) else None
        for row, match in zip(shot, matches):
            if centre is None or match is None or abs(centre-match['displacement']) > config.max_shift:
                reason = 'insufficient_shot_support' if centre is None else 'ambiguous_or_out_of_range'
                row['strip_registration'] = {'valid': False, 'reason': reason}
                # A separately measured edge can stand on its own. A periodic
                # fallback or interpolated value cannot resolve the missing phase.
                if not any('y' in row.get(key, ()) for key in ('perf','filled','held')):
                    continue
                row['axis_shift']['y'] = None
                row['axis_reason']['y'] = reason
            else:
                row['strip_registration'] = dict(match, valid=True, anchor_frame=anchor,
                                                  median_displacement=centre)
                row['axis_shift']['y'] = centre-match['displacement']
                row['axis_reason'].pop('y', None)
            for key in ('perf', 'hole', 'filled', 'held', 'recovered'):
                if key in row:
                    row[key] = [axis for axis in row[key] if axis != 'y']
            if 'bridged_side' in row:
                row['bridged_side'].pop('y', None)
            if 'one_side' in row:
                row['one_side'] = [side for side in row['one_side'] if side not in ('top','bottom')]
            finish(row, config.partial, config.axes)
    if next(images, None) is not None:
        raise ValueError('Extra source frame in perforation registration pass')
