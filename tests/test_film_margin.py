from dataclasses import asdict
import unittest

import cv2
import numpy as np

from gatelock import Analyzer, Config, export_ofx


class FilmMarginTests(unittest.TestCase):
    def setUp(self):
        self.config = Config(gate=(0, 0, 88, 239), sides=(),
                             film_margin_patches=((106, 32, 142, 72), (106, 142, 142, 182)),
                             hole_search=(12, 22), hole_tolerance=1.5)
        self.frame = np.zeros((240, 168), np.float32)
        for y in (55, 165):
            cv2.circle(self.frame, (127, y), 13, 1., -1, cv2.LINE_AA)
        self.rng = np.random.default_rng(553)

    def shift(self, x, y):
        return cv2.warpAffine(self.frame, np.float32([[1, 0, x], [0, 1, y]]),
                              (self.frame.shape[1], self.frame.shape[0]), flags=cv2.INTER_CUBIC)

    def test_picture_replacement_including_reference_does_not_change_sidecar(self):
        def sidecar(replace):
            frames = [self.shift(x, y) for x, y in [(0, 0), (3.25, -5.5), (-6, 4), (1, 0)]]
            if replace:
                for frame in frames:
                    frame[:, :89] = self.rng.normal(1000, 200, size=(240, 89))
            analyzer = Analyzer(frames[0], self.config)
            rows = [dict(analyzer.analyze(frame), frame=i) for i, frame in enumerate(frames)]
            self.assertTrue(all(r['valid'] for r in rows))
            self.assertAlmostEqual(rows[1]['dx'], -3.25, delta=.15)
            self.assertAlmostEqual(rows[1]['dy'], 5.5, delta=.15)
            return export_ofx(dict(frames=rows, width=168, height=240, config=asdict(self.config),
                                   reference=analyzer.reference))
        self.assertEqual(sidecar(False), sidecar(True))

    def test_lost_conflicting_or_out_of_range_marks_bypass(self):
        analyzer = Analyzer(self.frame, self.config)
        conflicting = self.shift(5, -3)
        conflicting[100:] = self.shift(-5, -3)[100:]
        missing = self.frame.copy()
        missing[100:] = 0
        for frame in (self.shift(0, 22), conflicting, missing):
            row = analyzer.analyze(frame)
            self.assertFalse(row['valid'])
            self.assertEqual((row['dx'], row['dy']), (0, 0))

    def test_search_must_stay_exterior_and_disjoint(self):
        for mark in ((98, 142, 142, 182), (106, 78, 142, 118), (106, 207, 142, 235)):
            self.config.film_margin_patches = ((106, 32, 142, 72), mark)
            with self.assertRaises(ValueError):
                Analyzer(self.frame, self.config)

    def test_straight_edge_cannot_measure_two_axes(self):
        self.frame[:] = 0
        self.frame[:, 125:] = 1
        with self.assertRaises(ValueError):
            Analyzer(self.frame, self.config)

    def test_y_only_never_moves_x(self):
        self.config.axes = 'y'
        self.frame[:] = 0
        for y in (55, 165):
            self.frame[y:y+9, 90:] = 1
        analyzer = Analyzer(self.frame, self.config)
        row = analyzer.analyze(self.shift(5, -7))
        self.assertTrue(row['valid'])
        self.assertAlmostEqual(row['dy'], 7., delta=.05)
        self.assertEqual(row['dx'], 0.)


class ShotReferenceTests(unittest.TestCase):
    def rows(self, dys):
        return [{'valid': True, 'dx': 0., 'dy': float(v)} for v in dys]

    def test_each_shot_keeps_its_own_placement(self):
        from film_margin import apply_shot_reference
        config = Config(gate=(0, 0, 10, 10), sides=(), film_margin_patches=((0, 0, 1, 1), (2, 2, 3, 3)), axes='y',
                        mark_shot_reference=True)
        # Shot 0 sits at -3 with a splice-frame outlier; shot 1 was printed 25 px lower.
        dys = [-3, -2, -4, -3, -3, -2, 9] + [-28, -29, -27, -28, -28, -30, -28]
        rows = self.rows(dys)
        offsets = apply_shot_reference(rows, config, [0]*7 + [1]*7)
        self.assertEqual([o[0] for o in offsets], [0, 7])
        self.assertAlmostEqual(offsets[1][1]['y'], -28.)
        self.assertAlmostEqual(rows[6]['dy'], 12.)  # the outlier is still corrected inside its shot
        self.assertAlmostEqual(rows[7]['dy'], 0.)   # the new shot is not pulled to the first shot's placement

    def test_false_cuts_inside_a_shot_are_merged(self):
        from film_margin import apply_shot_reference
        config = Config(gate=(0, 0, 10, 10), sides=(), film_margin_patches=((0, 0, 1, 1), (2, 2, 3, 3)), axes='y',
                        mark_shot_reference=True)
        rows = self.rows([1., -1.]*10)
        offsets = apply_shot_reference(rows, config, [0]*8 + [1]*2 + [2]*10)
        self.assertEqual(len(offsets), 1)
        self.assertEqual({r['shot'] for r in rows}, {0})

    def test_cannot_combine_with_similarity(self):
        config = Config(gate=(0, 0, 88, 239), sides=(), film_margin_patches=((106, 32, 142, 72), (106, 142, 142, 182)),
                        hole_search=(12, 22), hole_tolerance=1.5, axes='xy', mark_similarity=True, mark_shot_reference=True)
        with self.assertRaisesRegex(ValueError, 'exterior_mark_shot_reference'):
            config.validate((240, 168))


class PictureFallbackTests(unittest.TestCase):
    """Frames whose marks failed are placed from the picture, only when both neighbours agree."""

    def setUp(self):
        rng = np.random.default_rng(3)
        self.scene = cv2.GaussianBlur(rng.random((400, 400)).astype(np.float32), (0, 0), 3)
        self.config = Config(gate=(100, 100, 300, 300), sides=(), film_margin_patches=((0, 0, 1, 1), (2, 2, 3, 3)),
                             axes='y', mark_picture_fallback=True)

    def run_case(self, slips, labels, moving=None, wrong=None):
        from film_margin import picture_fallback
        frames = [np.roll(self.scene, (s, 40 if moving == i else 0), axis=(0, 1)) for i, s in enumerate(slips)]
        # Correct marks give dy = -slip; `wrong` gives a frame a wrong guessed value.
        rows = [{'valid': True, 'dx': 0., 'dy': float(-s), 'mark_solution': how} for s, how in zip(slips, labels)]
        for i, v in (wrong or {}).items():
            rows[i]['dy'] = v
        placed = picture_fallback(rows, self.config, lambda i: frames[i], [(0, len(slips))], False)
        return rows, placed

    def test_large_slip_is_placed(self):
        rows, placed = self.run_case([0, 3, 60, -2, 1], [None, None, 'interpolated', None, None], wrong={2: 0.})
        self.assertEqual(placed['y'], [2])
        self.assertAlmostEqual(rows[2]['dy'], -60., delta=.5)
        self.assertEqual(rows[2]['picture_fallback']['y']['anchors'], [0, 1, 3, 4])

    def test_measured_frames_are_untouched(self):
        rows, placed = self.run_case([0, 3, 5, -2, 1], [None]*5)
        self.assertEqual(placed['y'], [])
        self.assertEqual([r['dy'] for r in rows], [0., -3., -5., 2., -1.])

    def test_disagreeing_neighbours_leave_the_guess(self):
        # The next measured frame's picture has moved sideways (action), so the two matches
        # need not agree; the guess is kept unless they still do.
        rows, placed = self.run_case([0, 3, 60, -2, 1], [None, None, 'interpolated', None, None], moving=3, wrong={2: 0.})
        self.assertTrue(rows[2]['dy'] == 0. or abs(rows[2]['dy']+60) < .5)

    def test_one_mark_replaced_only_when_wrong(self):
        rows, placed = self.run_case([0, 3, 40, -2, 1], [None, None, 'one_mark', None, None])
        self.assertEqual(placed['y'], [])
        rows, placed = self.run_case([0, 3, 40, -2, 1], [None, None, 'one_mark', None, None], wrong={2: -10.})
        self.assertEqual(placed['y'], [2])
        self.assertAlmostEqual(rows[2]['dy'], -40., delta=.5)

    def test_misread_measured_frame_is_corrected(self):
        slips = [0, 2, -1, 3, 30, 1, -2, 2, 0]
        rows, placed = self.run_case(slips, [None]*9, wrong={4: 5.})  # marks misread by 35 px
        self.assertEqual(placed['y'], [4])
        self.assertAlmostEqual(rows[4]['dy'], -30., delta=.5)
        rows, placed = self.run_case(slips, [None]*9, wrong={4: -25.})  # 5 px off: below the misread limit
        self.assertEqual(placed['y'], [])

    def test_off_by_default(self):
        self.assertFalse(Config(gate=(0, 0, 10, 10), sides=(), film_margin_patches=((0, 0, 1, 1), (2, 2, 3, 3)),
                                axes='y').mark_picture_fallback)
