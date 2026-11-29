"""Position recovery on periodic perforations and competing scanner boundaries."""
import unittest
from dataclasses import replace

import numpy as np

import gatelock as gate
from strip_registration import measure_displacement, profile_sample, registration_shots


class StripRegistrationTests(unittest.TestCase):
    def setUp(self):
        self.cfg = gate.Config(gate=(36, 100, 240, 365), perforations=(4, 0, 28, 480),
                               perf_pitch=64, max_shift=88, shot_size=True, axes='y',
                               side_policy='available', register_perforations=True)
        y, x = np.mgrid[:480, :272]
        img = np.full(y.shape, .08, np.float32)
        img[:, 4:28] = np.where(y[:, 4:28] % 64 < 16, .95, .15)
        img[100:365, 36:240] = .58
        img[96:98, 36:240] = .24
        img[368:371, 36:240] = .38
        self.ref = img

    def test_strip_selects_correct_pitch_branch_in_both_directions(self):
        sample = profile_sample(self.ref, self.cfg, 1.)
        for displacement in (-77, -47, 0, 49, 78):
            with self.subTest(displacement=displacement):
                shifted = np.roll(self.ref, displacement, axis=0)
                shifted[234:245, 70:150] = .97  # independently moving picture
                hit = measure_displacement(sample, profile_sample(shifted,self.cfg,1.), self.cfg)
                self.assertIsNotNone(hit)
                self.assertAlmostEqual(hit['displacement'], displacement, delta=.2)

    def test_identical_holes_alone_cannot_distinguish_pitch_branches(self):
        sample = profile_sample(self.ref, self.cfg, 1.)
        current = np.roll(sample, 72, axis=1)
        self.assertIsNone(measure_displacement(sample, current, replace(self.cfg, sides=('left','right'))))
        self.assertIsNone(measure_displacement(sample, sample*0, self.cfg))

    def test_out_of_range_slip_cannot_return_a_one_pitch_alias(self):
        reference = profile_sample(self.ref, self.cfg, 1.)
        for displacement in (-105, -89, 88, 97, 128):
            moved = profile_sample(np.roll(self.ref, displacement, axis=0), self.cfg, 1.)
            with self.subTest(displacement=displacement):
                self.assertIsNone(measure_displacement(reference, moved, self.cfg))

    def test_strip_requires_vertical_axis_and_enough_unmasked_film(self):
        for change in (dict(axes='x'), dict(shot_size=False), dict(max_shift=float('inf')),
                       dict(max_shift=180), dict(exclusions=[(12,0,18,8)])):
            with self.subTest(change=change), self.assertRaises(ValueError):
                replace(self.cfg, **change).validate(self.ref.shape)

    def test_normal_solver_anchors_to_shot_median_and_enforces_frame_count(self):
        cfg = replace(self.cfg, partial=True)
        machine = gate.Analyzer(self.ref, cfg)
        offsets = [-75, 0, 12, 46, 70]
        images = [np.roll(self.ref, v, axis=0) for v in offsets]
        raw = [machine.analyze(im) for im in images]
        signatures = [np.zeros((48,64), np.float32)]*len(raw)
        rows = gate.solve_shots(machine, raw, signatures, iter(images))
        for row,v in zip(rows, offsets):
            self.assertAlmostEqual(row['dy'], np.median(offsets)-v, delta=.25)
            self.assertEqual(row['strip_registration']['anchor_frame'], 2)
            self.assertEqual(row['dx'], 0.)
        for bad in (images[:-1], images+[self.ref]):
            with self.assertRaises(ValueError):
                gate.solve_shots(machine, raw, signatures, iter(bad))
        single = gate.solve_shots(machine, raw[:1], signatures[:1], images[:1])[0]
        self.assertEqual(single['strip_registration']['reason'], 'insufficient_shot_support')

    def test_cut_detector_keeps_translation_and_splits_new_picture(self):
        rng = np.random.default_rng(18)
        scene = rng.random((48,64)).astype(np.float32)
        moved = np.roll(scene, (5,-3), axis=(0,1))
        other = rng.random(scene.shape).astype(np.float32)
        self.assertEqual(registration_shots([0,1,2],[scene,moved,other],self.cfg), [0,0,1])


class BoundaryIdentityTests(unittest.TestCase):
    def test_wide_pair_cannot_replace_visible_gate_with_scanner_edge(self):
        cfg = gate.Config(gate=(100, 48, 348, 214), radius=10, wide_radius=34,
                          refine=6, max_disagreement=2, max_shift=45, side_policy='available')
        ref = np.full((260,448), .06, np.float32)
        ref[48:214,100:348] = .58
        ref[48:214,348:354] = .24
        ref[48:214,354:374] = .71
        # The right picture boundary is still visible. The left edge disappears
        # into shadow and an interior vertical becomes the strongest wide left edge.
        cur = ref.copy()
        cur[48:214,80:126] = .06
        analyzer = gate.Analyzer(ref, cfg)
        normal = analyzer.measure(cur,['left','right'],cfg.radius)['edges']
        broad = analyzer.measure(cur,['left','right'],cfg.wide_radius)['edges']
        self.assertFalse(normal['left']['valid'])
        self.assertGreater(broad['right']['position']-normal['right']['position'], 22)
        row = analyzer.analyze(cur)
        self.assertTrue(row['valid'])
        self.assertAlmostEqual(row['dx'],0.,delta=.35)
        analyzer.context.clear()  # prove the unconstrained wide pair has the wrong geometry
        self.assertLess(analyzer.analyze(cur)['dx'],-22)


class EdgeHandoffTests(unittest.TestCase):
    def rows(self):
        # Left and right agree on motion, but differ in their absolute reference
        # positions by 15 pixels. During the dropout the physical gate slips by 4.
        measurements = [({'left': 14., 'right': -1.}, -1.),
                        ({'left': 18.}, 18.), ({'left': 17.}, 17.),
                        ({'left': 15., 'right': 0.}, None)]
        return [dict(shot=0, side_shift=sides, axis_shift={'x':x,'y':0.},
                     axis_reason={'x':'opposing_edges_disagree_x'} if x is None else {},
                     base_reason='ok') for sides,x in measurements]

    def test_motion_survives_short_loss_of_anchor_edge(self):
        rows = self.rows()
        gate.resolve_conflicts(rows, 2, False, 'x', bridge=2, max_shift=32)
        self.assertEqual([r['axis_shift']['x'] for r in rows], [-1., 3., 2., 0.])
        self.assertEqual(rows[1]['bridged_side']['x'], {'measured':'left','anchor':'right'})
        self.assertIn('filled_x', rows[1]['reason'])

    def test_anchor_must_return_within_shot_limit_and_agree(self):
        for case in ('cut', 'too_long', 'geometry_changes', 'over_limit'):
            rows=self.rows()
            if case=='cut':
                rows[-1]['shot']=1
            if case=='geometry_changes':
                rows[-1]['side_shift']['right']=8.
            gate.resolve_conflicts(rows, 2, False, 'x',
                                   bridge=1 if case=='too_long' else 2,
                                   max_shift=2 if case=='over_limit' else 32)
            with self.subTest(case=case):
                self.assertNotIn('bridged_side',rows[1])
