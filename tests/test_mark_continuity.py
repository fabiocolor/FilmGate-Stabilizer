import unittest

import numpy as np

from film_margin import apply_gain, mark_centres, solve_sequence, solve_similarity, spread_limit
from gatelock import Config


def row(shifts, tolerance=1.5, limit=48.):
    """A per-frame tracker row from per-mark shifts (None = mark not found)."""
    marks = [{'score': .9, 'valid': s is not None, **({'shift': list(map(float, s))} if s is not None else {})}
             for s in shifts]
    found = [np.array(s, float) for s in shifts if s is not None]
    r = dict(valid=False, dx=0., dy=0., edges={}, film_margin_marks=marks)
    if len(found) < 2:
        return dict(r, reason='insufficient_film_margin_marks')
    if np.max(np.ptp(found, axis=0)) > tolerance:
        return dict(r, reason='film_margin_marks_disagree')
    dx, dy = np.median(found, axis=0)
    return dict(r, valid=True, reason='film_margin_marks', dx=-float(dx), dy=-float(dy))


class MarkContinuityTests(unittest.TestCase):
    def setUp(self):
        self.config = Config(gate=(300, 0, 2000, 1400), sides=(), axes='xy',
                             film_margin_patches=((50, 100, 200, 260), (50, 1080, 200, 1240)),
                             hole_search=(30, 50), hole_tolerance=1.5, max_shift=50)
        self.weave = [np.array([3*np.sin(i/3.), 6*np.cos(i/4.)]) for i in range(40)]

    def test_spread_limit_scales_with_mark_separation(self):
        self.assertAlmostEqual(spread_limit(self.config), .008*980)
        self.config.mark_spread = 3.
        self.assertEqual(spread_limit(self.config), 3.)

    def test_strict_agreement_is_unchanged(self):
        rows = [row([w+.2, w-.2]) for w in self.weave]
        before = [(r['dx'], r['dy'], r['reason']) for r in rows]
        solve_sequence(rows, self.config)
        self.assertEqual(before, [(r['dx'], r['dy'], r['reason']) for r in rows])

    def test_steady_bend_uses_mark_median(self):
        # The marks drift 2-6 px apart over the shot, as a bending print does.
        bend = [np.array([0., 2+4*i/39]) for i in range(40)]
        rows = [row([w+b/2, w-b/2]) for w, b in zip(self.weave, bend)]
        self.assertGreater(sum(not r['valid'] for r in rows), 20)
        solve_sequence(rows, self.config)
        for r, w in zip(rows, self.weave):
            self.assertTrue(r['valid'])
            self.assertAlmostEqual(r['dx'], -w[0], places=6)
            self.assertAlmostEqual(r['dy'], -w[1], places=6)

    def test_false_match_on_one_mark_keeps_the_other(self):
        rows = [row([w+[0, 1], w-[0, 1]]) for w in self.weave]
        bad = self.weave[20]
        rows[20] = row([bad+[0, 1], bad+[0, 31]])
        rows[25] = row([self.weave[25]+[0, 1], None])
        solve_sequence(rows, self.config)
        for i in (20, 25):
            self.assertEqual(rows[i]['mark_solution'], 'one_mark')
            self.assertAlmostEqual(rows[i]['dy'], -self.weave[i][1], delta=.05)

    def test_short_gap_is_interpolated_not_bypassed(self):
        rows = [row([w, w]) for w in self.weave]
        for i in range(10, 14):
            rows[i] = row([None, None])
        solve_sequence(rows, self.config)
        a, b = self.weave[9], self.weave[14]
        for k, i in enumerate(range(10, 14), start=1):
            self.assertEqual(rows[i]['mark_solution'], 'interpolated')
            self.assertAlmostEqual(rows[i]['dy'], -(a+(b-a)*k/5)[1], places=9)

    def test_long_gap_fades_without_a_step(self):
        self.config.mark_gap = 4
        rows = [row([np.array([0., 20.])]*2) for _ in range(40)]
        for i in range(5, 35):
            rows[i] = row([None, None])
        solve_sequence(rows, self.config)
        dy = np.array([r['dy'] for r in rows])
        self.assertLessEqual(np.max(np.abs(np.diff(dy))), 20/(self.config.mark_fade+1)+1e-9)
        self.assertEqual(dy[20], 0)
        self.assertFalse(rows[20]['valid'])

    def test_unanchored_island_beside_long_gaps_stays_uncorrected(self):
        rows = [row([None, None]) for _ in range(120)]
        for i in range(50, 70):  # 20 frames of disagreeing marks, never a strict agreement
            rows[i] = row([np.array([0., 20.]), np.array([0., 24.])])
        solve_sequence(rows, self.config)
        self.assertTrue(all(not r['valid'] and r['dy'] == 0 for r in rows))
        self.assertEqual(rows[60]['reason'], 'film_margin_isolated')

    def test_whole_unanchored_clip_is_still_solved(self):
        rows = [row([w+[0, 2], w-[0, 2]]) for w in self.weave]
        rows[0] = row([None, None])
        solve_sequence(rows, self.config)
        self.assertTrue(all(r['valid'] for r in rows))

    def test_continuity_can_be_disabled(self):
        self.config.mark_continuity = False
        rows = [row([w+[0, 2], w-[0, 2]]) for w in self.weave]
        solve_sequence(rows, self.config)
        self.assertTrue(all(not r['valid'] and r['dy'] == 0 for r in rows))

    def test_similarity_recovers_both_marks_about_their_midpoint(self):
        centres = mark_centres(self.config)
        pivot = centres.mean(axis=0)
        shifts = []
        for slope in (.001+.0005j, .0012+.00075j, .0014+.001j):
            shifts.append([3+2j+slope*complex(*(centre-pivot)) for centre in centres])
        rows = [row([[v.real, v.imag] for v in s]) for s in shifts]
        rows[1] = row([None, None])
        solve_sequence(rows, self.config)
        solve_similarity(rows, self.config, centres)
        for i, (r, s) in enumerate(zip(rows, shifts)):
            a, b = r['mark_similarity']
            for p, shift in zip(centres, s):
                expected = complex(*p)+shift
                sample = complex(*pivot)-complex(r['dx'], r['dy'])+complex(a, b)*complex(*(p-pivot))
                self.assertAlmostEqual(sample, expected, places=8)
            self.assertEqual(r['mark_similarity_source'], 'interpolated' if i == 1 else 'measured')

    def test_similarity_config_requires_two_xy_marks(self):
        self.config.mark_similarity = True
        self.config.validate((1480, 2048))
        self.config.axes = 'y'
        with self.assertRaisesRegex(ValueError, 'exterior_mark_similarity'):
            self.config.validate((1480, 2048))

    def _noisy(self, amplitude, noise, seed=1):
        rng = np.random.default_rng(seed)
        rows = []
        for i in range(120):
            w = amplitude*np.array([np.sin(i*1.7), np.cos(i*2.3)])
            rows.append(row([w+rng.normal(0, noise, 2), w+rng.normal(0, noise, 2)], tolerance=50))
        return rows

    def test_gain_default_leaves_corrections_unchanged(self):
        rows = self._noisy(3, .3)
        before = [(r['dx'], r['dy']) for r in rows]
        report = apply_gain(rows, self.config)
        self.assertEqual(before, [(r['dx'], r['dy']) for r in rows])
        self.assertGreater(report['y']['motion_to_noise'], 5)

    def test_auto_gain_keeps_clean_weave_and_drops_mark_noise(self):
        self.config.mark_gain = 'auto'
        clean = apply_gain(self._noisy(3, .2), self.config)
        self.assertGreater(min(g['gain'] for g in clean.values()), .95)
        rows = self._noisy(0, 1.)
        noisy = apply_gain(rows, self.config)
        self.assertEqual([g['gain'] for g in noisy.values()], [0., 0.])
        self.assertTrue(all(r['dx'] == 0 and r['dy'] == 0 for r in rows if r['valid']))

    def test_auto_gain_applies_nothing_when_marks_never_corroborate(self):
        self.config.mark_gain = 'auto'
        rows = self._noisy(3, .2)
        for i, r in enumerate(rows):  # one of the two marks unread on every other frame
            if i % 2:
                r['film_margin_marks'][1] = {'valid': False}
        report = apply_gain(rows, self.config)
        self.assertEqual([g['gain'] for g in report.values()], [0., 0.])
        self.assertIsNone(report['y']['motion_to_noise'])
        self.assertTrue(all(r['dx'] == 0 and r['dy'] == 0 for r in rows if r['valid']))

    def test_fixed_gain_scales_correction(self):
        self.config.mark_gain = .5
        rows = self._noisy(3, .2)
        before = [r['dy'] for r in rows]
        apply_gain(rows, self.config)
        self.assertEqual([.5*v for v in before], [r['dy'] for r in rows])

    def test_gain_validation(self):
        for value in (1.5, -.1, 'on', True):
            with self.assertRaises(ValueError):
                Config.from_dict(dict(gate_box=[300, 0, 2000, 1400], tracked_edges=[],
                                      film_margin_patches=[[50, 100, 200, 260], [50, 1080, 200, 1240]],
                                      exterior_mark_gain=value)).validate((2048, 2048))
        Config.from_dict(dict(gate_box=[300, 0, 2000, 1400], tracked_edges=[],
                              film_margin_patches=[[50, 100, 200, 260], [50, 1080, 200, 1240]],
                              exterior_mark_gain='auto', exterior_mark_min_snr=2)).validate((2048, 2048))

    def test_plain_language_keys(self):
        config = Config.from_dict(dict(gate_box=[300, 0, 2000, 1400], tracked_edges=[],
                                       film_margin_patches=[[50, 100, 200, 260], [50, 1080, 200, 1240]],
                                       exterior_mark_spread=5, exterior_mark_gap=12))
        self.assertEqual((config.mark_spread, config.mark_gap), (5, 12))
        config.validate((1480, 2048))
        config.mark_gap = -1
        with self.assertRaises(ValueError):
            config.validate((1480, 2048))


if __name__ == '__main__':
    unittest.main()


class ZeroGapFadeTests(unittest.TestCase):
    setUp = MarkContinuityTests.setUp

    def test_zero_gap_keeps_one_mark_recovery(self):
        self.config.mark_gap = 0
        self.config.mark_fade = 0
        rows = [row([w+[0, 1], w-[0, 1]]) for w in self.weave]
        rows[25] = row([self.weave[25]+[0, 1], None])
        solve_sequence(rows, self.config)
        self.assertEqual(rows[25]['mark_solution'], 'one_mark')
        self.assertAlmostEqual(rows[25]['dy'], -self.weave[25][1], delta=.05)

    def test_zero_fade_leaves_long_gap_uncorrected(self):
        self.config.mark_gap = 0
        self.config.mark_fade = 0
        rows = [row([w+[0, 1], w-[0, 1]]) for w in self.weave]
        for i in range(10, 13):
            rows[i] = row([None, None])
        solve_sequence(rows, self.config)
        for i in range(10, 13):
            self.assertFalse(rows[i]['valid'])
            self.assertEqual((rows[i]['dx'], rows[i]['dy']), (0., 0.))
            self.assertNotEqual(rows[i].get('mark_solution'), 'faded')

    def test_majority_survives_large_slip_with_one_false_mark(self):
        config = Config(gate=(300, 0, 2000, 1400), sides=(), axes='xy',
                        film_margin_patches=((50, 100, 200, 260), (50, 600, 200, 760), (50, 1080, 200, 1240)),
                        hole_search=(30, 50), hole_tolerance=1.5, max_shift=80)
        offsets = [np.array([0., 4.]), np.array([0., -4.]), np.array([0., 0.])]  # a steady tilt
        weave = [np.array([1., 2*np.sin(i/2.)]) for i in range(30)]
        weave[15] = np.array([1., 40.])  # a single-frame slip far beyond the one-mark limit
        rows = [row([w+o for o in offsets]) for w in weave]
        rows[15] = row([weave[15]+offsets[0], weave[15]+np.array([0., -70.]), weave[15]+offsets[2]])
        solve_sequence(rows, config)
        self.assertEqual(rows[15]['mark_solution'], 'majority')
        self.assertAlmostEqual(rows[15]['dy'], -40., delta=.05)
