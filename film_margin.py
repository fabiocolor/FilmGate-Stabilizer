"""Register physical marks confined to operator-selected areas of film outside the picture."""
import cv2
import numpy as np

from perforation import highpass, subpixel


def overlaps(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


class FilmMarginTracker:
    """Match separate exterior marks to the same source reference. No frame history."""

    def __init__(self, reference, config, read_gray):
        rx, ry = config.hole_search
        height, width = reference.shape[:2]
        self.read_gray = read_gray
        self.radius = rx, ry
        self.tolerance = config.hole_tolerance
        self.max_shift = config.max_shift
        self.axes = config.axes
        self.marks = []
        left, top, right, bottom = config.gate
        protected = [(left, top, right + 1, bottom + 1), *config.exclusions]
        for rect in config.film_margin_patches:
            if len(rect) != 4 or any(type(v) is not int for v in rect):
                raise ValueError('Film margin patches require four integer coordinates')
            x0, y0, x1, y1 = rect
            bounds = (x0 - rx, y0 - ry, x1 + rx, y1 + ry)
            if (min(x1 - x0, y1 - y0) < 16 or min(bounds[:2]) < 0
                    or bounds[2] > width or bounds[3] > height
                    or any(overlaps(bounds, area) for area in protected)):
                raise ValueError('Each film margin search must fit outside the entire picture and exclusions')
            if any(overlaps(bounds, area) for area, _ in self.marks):
                raise ValueError('Film margin search areas must be disjoint')
            region = self.region(reference, bounds)
            if self.axes == 'y':
                template = region[ry:-ry].copy()
            elif self.axes == 'x':
                template = region[:, rx:-rx].copy()
            else:
                template = region[ry:-ry, rx:-rx].copy()
            # A straight border alone cannot establish a unique 2-D translation.
            gx = cv2.Sobel(template, cv2.CV_32F, 1, 0)
            gy = cv2.Sobel(template, cv2.CV_32F, 0, 1)
            moments = np.array([[np.mean(gx*gx), np.mean(gx*gy)],
                                [np.mean(gx*gy), np.mean(gy*gy)]])
            weak, strong = np.linalg.eigvalsh(moments)
            if strong <= 1e-12 or (self.axes == 'xy' and weak <= .01 * strong):
                raise ValueError('Film margin reference needs a distinguishable mark in each selected axis')
            self.marks.append((bounds, template))
        if not self.measure(reference)['valid']:
            raise ValueError('Reference film margin marks are ambiguous')

    def region(self, image, bounds):
        x0, y0, x1, y1 = bounds
        patch = self.read_gray(image, slice(y0, y1), slice(x0, x1))
        if patch.shape[0] != y1-y0 or patch.shape[1] != x1-x0:
            return None
        rx, ry = self.radius
        if self.axes == 'y':
            patch = np.median(patch[:, rx:-rx], axis=1).astype(np.float32)[:, None]
        elif self.axes == 'x':
            patch = np.median(patch[ry:-ry, :], axis=0).astype(np.float32)[None, :]
        return highpass(patch)

    def measure(self, image, offset=(0, 0)):
        """Match every mark. `offset` (whole px) moves the search windows to a predicted
        position; the shifts returned are still relative to the reference."""
        rx, ry = self.radius
        ox, oy = int(offset[0]), int(offset[1])
        height, width = image.shape[:2]
        marks = []
        for bounds, template in self.marks:
            moved = (bounds[0]+ox, bounds[1]+oy, bounds[2]+ox, bounds[3]+oy)
            region = None
            if moved[0] >= 0 and moved[1] >= 0 and moved[2] <= width and moved[3] <= height:
                region = self.region(image, moved)
            if region is None:
                marks.append({'score': 0., 'valid': False, 'at_limit': True})
                continue
            scores = cv2.matchTemplate(region, template, cv2.TM_CCOEFF_NORMED)
            _, peak, _, (x, y) = cv2.minMaxLoc(scores)
            mark = {'score': peak, 'valid': False}
            marks.append(mark)
            at_limit = ('x' in self.axes and x in (0, 2 * rx)) or ('y' in self.axes and y in (0, 2 * ry))
            if at_limit:
                mark['at_limit'] = True
            if peak < .50 or at_limit:
                continue
            # Ignore the immediate subpixel neighbourhood of this peak only.
            rivals = scores.copy()
            rivals[max(0, y-4):y+5, max(0, x-4):x+5] = -1
            if peak - float(rivals.max()) < .035:
                continue
            exact = np.array_equal(region[y:y+template.shape[0], x:x+template.shape[1]], template)
            px = x if exact else subpixel(scores[y], x)
            py = y if exact else subpixel(scores[:, x], y)
            shift = [float(px-rx+ox) if 'x' in self.axes else 0., float(py-ry+oy) if 'y' in self.axes else 0.]
            mark.update(valid=True, shift=shift)
        shifts = [m['shift'] for m in marks if m['valid']]
        row = dict(valid=False, dx=0., dy=0., edges={}, film_margin_marks=marks)
        if len(shifts) < 2:
            return dict(row, reason='insufficient_film_margin_marks')
        if np.max(np.ptp(shifts, axis=0)) > self.tolerance:
            return dict(row, reason='film_margin_marks_disagree')
        dx, dy = np.median(shifts, axis=0)
        if max(abs(dx), abs(dy)) > self.max_shift:
            return dict(row, reason='film_margin_shift_limit')
        return dict(row, valid=True, reason='film_margin_marks', dx=-float(dx) if 'x' in self.axes else 0.,
                    dy=-float(dy) if 'y' in self.axes else 0.)


def recentre(rows, tracker, read_frame, config, reach=48):
    """Re-measure frames where a mark failed, with the search windows moved to the position
    predicted from the nearest frames on both sides where every mark was found
    (`exterior_mark_recentre`).

    Film that slips further than the search radius between frames leaves marks at the edge of
    their windows. Content-blind: only exterior marks are read. A re-measured frame is kept
    only when every mark is then found inside its window; the continuity pass judges it as
    usual. Returns the frames kept.
    """
    def complete(r):
        marks = r.get('film_margin_marks', ())
        return bool(marks) and all(m.get('valid') and not m.get('at_limit') for m in marks)

    def centre(r):
        return np.median(np.array([m['shift'] for m in r['film_margin_marks']]), axis=0)

    good = [complete(r) for r in rows]
    n, kept = len(rows), []

    def local_pattern(i, radius=12):
        nearby = [np.array([m['shift'] for m in rows[j]['film_margin_marks']])
                  for j in range(max(0, i-radius), min(n, i+radius+1)) if j != i and good[j]]
        if len(nearby) < 3:
            return None
        return np.median(np.stack([s-np.median(s, axis=0) for s in nearby]), axis=0)
    rx, ry = tracker.radius
    for i in range(n):
        if good[i]:
            continue
        before = next((j for j in range(i-1, max(-1, i-1-reach), -1) if good[j]), None)
        after = next((j for j in range(i+1, min(n, i+1+reach)) if good[j]), None)
        anchors = [j for j in (before, after) if j is not None]
        if not anchors:
            continue
        if len(anchors) == 2:
            guess = centre(rows[before])+(centre(rows[after])-centre(rows[before]))*(i-before)/(after-before)
        else:
            guess = centre(rows[anchors[0]])
        offset = (round(guess[0]) if 'x' in config.axes else 0, round(guess[1]) if 'y' in config.axes else 0)
        image = read_frame(i)
        pattern = local_pattern(i)
        tries = [] if abs(offset[0]) < rx/3 and abs(offset[1]) < ry/3 else [(offset, False)]
        # Beyond the predicted window, look one and a half radii either side, and keep a
        # result only if the marks also show their usual disagreement pattern.
        for sign in (-1, 1):
            tries.append(((offset[0]+sign*round(1.5*rx) if 'x' in config.axes else 0,
                           offset[1]+sign*round(1.5*ry) if 'y' in config.axes else 0), True))
        for where, wide in tries:
            row = tracker.measure(image, where)
            if not complete(row):
                continue
            if wide:
                shifts = np.array([m['shift'] for m in row['film_margin_marks']])
                spread = shifts-np.median(shifts, axis=0)
                if pattern is None or np.max(np.abs(spread-pattern)) > config.hole_tolerance:
                    continue
            row.update({k: v for k, v in rows[i].items() if k in ('frame', 'source', 'source_index', 'sha256')})
            row['recentred'] = [int(where[0]), int(where[1])]
            rows[i] = row
            kept.append(i)
            break
    return kept


def mark_centres(config):
    # Rectangles have exclusive upper bounds. Pixel centres are at integer coordinates.
    return np.array([[(x0+x1-1)/2, (y0+y1-1)/2]
                     for x0, y0, x1, y1 in config.film_margin_patches])


def mark_separation(config):
    """Largest distance between the centres of the selected exterior marks."""
    centres = mark_centres(config)
    return float(max(np.hypot(*(a-b)) for i, a in enumerate(centres) for b in centres[i+1:]))


def spread_limit(config):
    """Largest physical disagreement between marks that is still treated as film geometry."""
    if config.mark_spread:
        return float(config.mark_spread)
    return max(4*config.hole_tolerance, .008*mark_separation(config))


def _shifts(row, count):
    marks = row.get('film_margin_marks', ())
    return [np.array(m['shift'], float) if m.get('valid') else None for m in marks][:count]


def _store(row, shift, reason, axes):
    row.update(valid=True, reason=reason,
               dx=-float(shift[0]) if 'x' in axes else 0., dy=-float(shift[1]) if 'y' in axes else 0.)


def solve_sequence(rows, config):
    """Make exterior-mark corrections continuous across one contiguous run of frames.

    The per-frame tracker refuses a frame when its marks disagree by more than
    `hole_tolerance`. Refusing means the identity transform, so every refusal and
    every return to tracking is a step in the output. This pass keeps each strict
    agreement exactly as measured and resolves the other frames in order:

    1. Marks that disagree by no more than the spread limit, while the
       disagreement itself changes smoothly, describe film bending, rotation or
       shrinkage. Their median is the translation at the middle of the marks.
    2. Where the disagreement departs from its local trend, or only one mark is
       found, a mark is kept when it lands near the motion of the neighbouring
       solved frames. Its usual offset from the median is removed first.
    3. A short solved stretch with no strict agreement that borders a long
       gap is left uncorrected: on its own it would only add a brief shift.
    4. Gaps up to `mark_gap` frames are interpolated between solved neighbours,
       or held at the ends. Longer gaps fade the correction to identity and back
       over `mark_fade` frames instead of stepping.

    Rows keep their per-mark measurements; `mark_solution` records the step used.
    """
    if not rows or not config.mark_continuity:
        return rows
    axes, limit, tol = config.axes, spread_limit(config), config.hole_tolerance
    count = len(config.film_margin_patches)
    marks = [_shifts(r, count) for r in rows]
    n = len(rows)
    strict = [r['reason'] == 'film_margin_marks' for r in rows]
    for r in rows:
        r.setdefault('per_frame_reason', r['reason'])
    # Disagreement vector of each mark from the frame median, where every mark is found.
    full = [all(m is not None for m in ms) for ms in marks]
    deviation = [np.stack(ms)-np.median(np.stack(ms), axis=0) if ok else None for ms, ok in zip(marks, full)]
    radius = max(2, config.mark_window)

    def local_deviation(i, exclude_self=True):
        nearby = [deviation[j] for j in range(max(0, i-radius), min(n, i+radius+1))
                  if deviation[j] is not None and not (exclude_self and j == i)]
        if len(nearby) < 2:
            return None
        return np.median(np.stack(nearby), axis=0)

    solved = [None]*n
    for i, r in enumerate(rows):
        if strict[i]:
            solved[i] = np.array([-r['dx'], -r['dy']])
    # Step 1: steady disagreement within the spread limit.
    for i in range(n):
        if solved[i] is not None or not full[i]:
            continue
        stack = np.stack(marks[i])
        if np.max(np.ptp(stack, axis=0)) > limit:
            continue
        trend = local_deviation(i)
        if trend is None or np.max(np.abs(deviation[i]-trend)) > max(tol, .5*limit):
            continue
        centre = np.median(stack, axis=0)
        if np.max(np.abs(centre)) <= config.max_shift:
            solved[i] = centre
            rows[i]['mark_solution'] = 'spread'
    # Step 1b: most marks agree after removing their usual offsets. A false match on the
    # remaining mark does not discard them, however far the film moved from its neighbours.
    for i in range(n):
        if solved[i] is not None:
            continue
        found = [(k, s) for k, s in enumerate(marks[i]) if s is not None]
        trend = local_deviation(i, exclude_self=False if deviation[i] is None else True)
        if len(found) < 3 or trend is None:
            continue
        values = np.array([s-trend[k] for k, s in found])
        best = []
        for a in range(len(values)):
            group = [b for b in range(len(values)) if np.max(np.abs(values[b]-values[a])) <= tol]
            if len(group) > len(best):
                best = group
        if len(best) >= 2 and len(best) > len(values)/2:
            centre = np.median(values[best], axis=0)
            if np.max(np.abs(centre)) <= config.max_shift:
                solved[i] = centre
                rows[i]['mark_solution'] = 'majority'
    # Step 2: one trusted mark, judged against neighbouring solved motion.
    # Neighbours that judge a lone mark are searched over at least the trend window, so a
    # zero `mark_gap` (no interpolation) does not also switch off one-mark recovery.
    reach = max(config.mark_gap, radius)

    def predict(i):
        before = next((j for j in range(i-1, max(-1, i-1-reach), -1) if solved[j] is not None), None)
        after = next((j for j in range(i+1, min(n, i+1+reach)) if solved[j] is not None), None)
        if before is not None and after is not None:
            return solved[before]+(solved[after]-solved[before])*(i-before)/(after-before)
        if before is not None:
            return solved[before]
        return solved[after] if after is not None else None
    for _ in range(2):
        for i in range(n):
            if solved[i] is not None:
                continue
            guess = predict(i)
            if guess is None:
                continue
            trend = local_deviation(i, exclude_self=False)
            options = []
            for k, shift in enumerate(marks[i]):
                if shift is None:
                    continue
                value = shift-(trend[k] if trend is not None else 0.)
                miss = float(np.max(np.abs(value-guess)))
                if miss <= limit and np.max(np.abs(value)) <= config.max_shift:
                    options.append((miss, k, value))
            if not options:
                continue
            options.sort(key=lambda o: o[0])
            if len(options) > 1 and options[1][0]-options[0][0] < tol:
                value = np.median(np.stack([o[2] for o in options]), axis=0)
            else:
                value = options[0][2]
            solved[i] = value
            rows[i]['mark_solution'] = 'one_mark'
    # A solved stretch with no strict agreement, next to a long gap and shorter
    # than `mark_min_run`, is not anchored to the reference: correcting it
    # alone would add a brief shift. Leave it uncorrected.
    i, previous_end = 0, 0
    while i < n:
        if solved[i] is None:
            i += 1
            continue
        j, last = i, i
        while j < n and (solved[j] is not None or (j-last) <= config.mark_fade):
            if solved[j] is not None:
                last = j
            j += 1
        end = last+1
        following = next((k for k in range(end, n) if solved[k] is not None), n)
        gap_before = i-previous_end > config.mark_fade
        gap_after = following-end > config.mark_fade
        anchored = any(strict[i:end])
        if not anchored and end-i < config.mark_min_run and (gap_before or gap_after):
            for k in range(i, end):
                if solved[k] is not None:
                    solved[k] = None
                    rows[k]['mark_solution'] = 'isolated'
        else:
            previous_end = end
        i = end
    # Step 3: interpolate gaps up to `mark_gap`, fade longer ones.
    i = 0
    while i < n:
        if solved[i] is not None:
            i += 1
            continue
        j = i
        while j < n and solved[j] is None:
            j += 1
        a = solved[i-1] if i > 0 else None
        b = solved[j] if j < n else None
        length = j-i
        for k in range(i, j):
            if a is None and b is None:
                break
            if length <= config.mark_gap:
                if a is not None and b is not None:
                    value, how = a+(b-a)*(k-i+1)/(length+1), 'interpolated'
                else:
                    value, how = (a if a is not None else b), 'held'
            else:
                fade = config.mark_fade  # 0: leave long gaps uncorrected, with no partial frame
                weight_a = max(0., 1-(k-i+1)/(fade+1)) if a is not None else 0.
                weight_b = max(0., 1-(j-k)/(fade+1)) if b is not None else 0.
                value = (a*weight_a if a is not None else 0.)+(b*weight_b if b is not None else 0.)
                how = 'faded'
                if not np.any(value):
                    continue
            solved[k] = value
            rows[k]['mark_solution'] = how
        i = j
    for r, value in zip(rows, solved):
        how = r.get('mark_solution')
        if how is not None and value is not None:
            _store(r, value, 'film_margin_'+how, axes)
        elif how == 'isolated':
            r['reason'] = 'film_margin_isolated'
    return rows


def solve_similarity(rows, config, centres):
    """Fit reference-to-source rotation and uniform scale from accepted mark pairs."""
    baseline = complex(*(centres[1]-centres[0]))
    anchors = []
    for i, row in enumerate(rows):
        row['mark_similarity'] = [1., 0.]
        if row['reason'] not in ('film_margin_marks', 'film_margin_spread'):
            continue
        first, second = _shifts(row, 2)
        delta = complex(*(second-first))/baseline
        # This mode corrects small film deformations. Large changes in the
        # mark baseline indicate an unsuitable pair or a false match.
        if abs(delta) <= .1:
            anchors.append((i, delta))
            row['mark_similarity_source'] = 'measured'

    for (start, a), (end, b) in zip([(-1, 0j), *anchors], [*anchors, (len(rows), 0j)]):
        length = end-start-1
        for i in range(start+1, end):
            if not rows[i]['valid']:
                continue
            if length <= config.mark_gap and (start >= 0 or end < len(rows)):
                if start < 0 or end == len(rows):
                    value, method = (b if start < 0 else a), 'held'
                else:
                    value, method = a+(b-a)*(i-start)/(end-start), 'interpolated'
            else:
                fade = config.mark_fade+1
                value = a*max(0., 1-(i-start)/fade)+b*max(0., 1-(end-i)/fade)
                if not value:
                    continue
                method = 'faded'
            rows[i]['mark_similarity'] = [1+value.real, value.imag]
            rows[i]['mark_similarity_source'] = method
        if end < len(rows):
            rows[end]['mark_similarity'] = [1+b.real, b.imag]


def mark_noise(rows, axes):
    """Per axis: (measured step variance of the mark mean, its measurement-noise variance, pairs).

    Content-blind. The marks share the film's motion, so their deviations from the mean
    of the marks are measurement error. With N marks the frame-to-frame step of the mean
    carries 1/N of the per-mark step noise, which the deviations estimate directly.
    """
    shifts = [_shifts(r, len(r.get('film_margin_marks', ()))) for r in rows]
    count = min((len(s) for s in shifts if s), default=0)
    out = {}
    if count < 2:
        return out
    m = np.full((len(rows), count, 2), np.nan)
    for i, s in enumerate(shifts):
        if len(s) >= count and all(v is not None for v in s[:count]):
            m[i] = np.array(s[:count])
    ok = np.isfinite(m).all(axis=(1, 2))
    pairs = ok[1:] & ok[:-1]
    for k, axis in enumerate('xy'):
        if axis not in axes or pairs.sum() < 10:
            continue
        mean = m[:, :, k].mean(axis=1)
        dev = m[:, :, k]-mean[:, None]
        signal = float(np.var(np.diff(mean)[pairs]))
        noise = float((np.diff(dev, axis=0)[pairs]**2).sum(axis=1).mean()/(count-1)/count)
        out[axis] = (signal, noise, int(pairs.sum()))
    return out


def apply_shot_reference(rows, config, shots):
    """Keep every shot at its own median position (`exterior_mark_shot_reference`).

    Each frame's correction becomes its deviation from its shot's median correction, so only
    movement inside a shot is removed. A shot printed or spliced at a different height keeps
    that placement instead of being pulled to the first shot's. Returns the per-shot offsets
    removed, as [first frame index, {axis: median}].
    """
    def median_of(members):
        out = {}
        for axis in config.axes:
            values = [rows[i]['d'+axis] for i in members if rows[i]['valid']]
            out[axis] = float(np.median(values)) if values else 0.
        return out

    # A picture-content cut only matters when the shot sits at a different placement. Merge
    # neighbouring shots whose median corrections agree within SHOT_MERGE_PX, and fold shots
    # shorter than SHOT_MIN_FRAMES into the previous one, so scene motion that trips the cut
    # detector cannot re-reference part of a shot.
    groups = []
    for shot in sorted(set(shots)):
        members = [i for i, s in enumerate(shots) if s == shot]
        if groups and (len(members) < SHOT_MIN_FRAMES or len(groups[-1]) < SHOT_MIN_FRAMES):
            groups[-1] += members
        else:
            groups.append(members)
    merged = True
    while merged and len(groups) > 1:
        merged = False
        for k in range(len(groups)-1):
            a, b = median_of(groups[k]), median_of(groups[k+1])
            if all(abs(a[axis]-b[axis]) < SHOT_MERGE_PX for axis in config.axes):
                groups[k] += groups.pop(k+1)
                merged = True
                break
    offsets = []
    for shot, members in enumerate(groups):
        median = median_of(members)
        for i in members:
            rows[i]['shot'] = shot
            for axis in config.axes:
                if rows[i]['valid']:
                    rows[i]['d'+axis] -= median[axis]
        offsets.append([members[0], median])
    return offsets


SHOT_MERGE_PX = 4.
SHOT_MIN_FRAMES = 6


def apply_gain(rows, config):
    """Scale exterior-mark corrections by `exterior_mark_gain` (1 = unchanged).

    'auto' applies, per axis, the fraction of measured motion that exceeds the marks'
    own disagreement noise, 1 - noise/measured, and nothing when the measured motion is
    below `exterior_mark_min_snr` times that noise, or when it cannot be measured at all
    (fewer than 10 frame pairs with every mark read: the marks never corroborate each
    other, so no correction is trusted). Returns the per-axis report.
    """
    stats = mark_noise(rows, config.axes)
    report = {}
    for axis in config.axes:
        signal, noise, pairs = stats.get(axis, (np.nan, np.nan, 0))
        snr = float(np.sqrt(signal/noise)) if noise > 0 else float('inf') if pairs else None
        if config.mark_gain == 'auto':
            gain = 0. if snr is None or snr < config.mark_min_snr else max(0., 1-noise/signal)
        else:
            gain = float(config.mark_gain)
        report[axis] = dict(gain=gain, motion_to_noise=snr, pairs=pairs)
        if gain != 1:
            for r in rows:
                if r['valid']:
                    r['d'+axis] = gain*r['d'+axis]
    return report


GUESSED = ('interpolated', 'held', 'faded', 'isolated')
DIRECT = (None, 'majority', 'spread')
PICTURE_REACH = 12
PICTURE_MIN_RESPONSE = .1
PICTURE_MISREAD = 4  # a measured frame is overridden only when the picture disagrees by 4x hole_tolerance


def _solution(row, axis, split):
    """Mark solution label for one axis; 'invalid' when the frame has no solution at all."""
    if split and axis == 'x':
        x = row.get('x_marks') or {}
        return x.get('mark_solution') if x.get('valid', row['valid']) else 'invalid'
    return row.get('mark_solution') if row['valid'] else 'invalid'


def picture_fallback(rows, config, read_frame, segments, split):
    """Place frames whose marks could not be read by matching the picture to nearby measured frames.

    For each axis, a frame that was interpolated, held, faded, isolated or bypassed is matched by
    phase correlation of the gate picture against the two nearest frames in the same shot whose marks
    were measured directly: up to two on each side, at most PICTURE_REACH frames away (the nearest
    three on one side at a reel or shot end). Each match gives an estimate; the frame is placed at
    their median only when every estimate lies within hole_tolerance of it. A frame kept from one
    mark is replaced only when the picture disagrees with it by more than hole_tolerance. A measured
    frame (marks misread rather than unreadable) needs two agreeing anchors on each side and a
    disagreement above PICTURE_MISREAD x hole_tolerance. Returns {axis: [frames placed]}.
    """
    l, t, r, b = config.gate
    images, window = {}, None

    def picture(i):
        nonlocal window
        if i not in images:
            im = read_frame(i)
            g = (im.mean(axis=2) if im.ndim == 3 else im)[t:b, l:r].astype(np.float32)
            g = highpass(g)
            images[i] = g
            if window is None:
                window = cv2.createHanningWindow(g.shape[::-1], cv2.CV_32F)
        return images[i]

    cache = {}

    def shift(anchor, i):
        if (anchor, i) not in cache:
            (sx, sy), response = cv2.phaseCorrelate(picture(anchor), picture(i), window)
            cache[anchor, i] = (sx, sy, response)
        return cache[anchor, i]

    axes = ('x', 'y') if split else tuple(a for a in 'xy' if a in config.axes)
    placed = {a: [] for a in axes}
    tol = config.hole_tolerance
    for a0, b0 in segments:
        labels = {axis: [_solution(rows[i], axis, split) for i in range(a0, b0)] for axis in axes}
        for i in range(a0, b0):
            for old in [j for j in images if j < i-PICTURE_REACH]:
                del images[old]
            for axis in axes:
                key, k = ('dx', 0) if axis == 'x' else ('dy', 1)
                how = labels[axis][i-a0]
                misread_check = how in DIRECT
                good = [j for j in range(max(a0, i-PICTURE_REACH), min(b0, i+PICTURE_REACH+1))
                        if j != i and labels[axis][j-a0] in DIRECT]
                before, after = [j for j in good if j < i][-2:], [j for j in good if j > i][:2]
                if misread_check:
                    if len(before) < 2 or len(after) < 2:
                        continue
                    anchors = before+after
                else:
                    anchors = before+after if before and after else sorted(good, key=lambda j: abs(j-i))[:3]
                if len(anchors) < 2:
                    continue
                est = []
                for j in anchors:
                    s = shift(j, i)
                    if s[2] < PICTURE_MIN_RESPONSE:
                        break
                    est.append(rows[j][key]-s[k])
                if len(est) < len(anchors):
                    continue
                value = float(np.median(est))
                if max(abs(e-value) for e in est) > tol:
                    continue
                if how == 'one_mark' and abs(value-rows[i][key]) <= tol:
                    continue
                if misread_check and abs(value-rows[i][key]) <= PICTURE_MISREAD*tol:
                    continue
                rows[i][key] = value
                rows[i]['valid'] = True
                rows[i].setdefault('picture_fallback', {})[axis] = {
                    'anchors': anchors, 'estimates': [round(e, 3) for e in est], 'replaced': how or 'measured'}
                placed[axis].append(i)
    return placed
