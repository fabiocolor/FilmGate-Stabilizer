"""Enabled axes determine validity, including shot repair and partial-side exports."""
import copy
import sys
import unittest
from dataclasses import asdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import gatelock as G
from test_gatelock import frame


class AxisValidityTests(unittest.TestCase):
    def test_disabled_axis_cannot_make_failed_enabled_axis_partial(self):
        for axis, side in [('x', 'right'), ('y', 'bottom')]:
            for policy, partial in [('required', False), ('available', False), ('available', True)]:
                with self.subTest(axis=axis, policy=policy, partial=partial):
                    cfg = G.Config((40, 35, 280, 205), axes=axis, sides=(side,),
                                   side_policy=policy, partial=partial)
                    analyzer = G.Analyzer(frame(), cfg)
                    good = analyzer.analyze(frame(2, -3))
                    self.assertTrue(good['valid'])
                    bad = analyzer.analyze(np.zeros_like(frame()))
                    self.assertFalse(bad['valid'])
                    self.assertEqual(bad['reason'], 'unreliable_' + side)
                    self.assertEqual((bad['dx'], bad['dy']), (0., 0.))
                    solved = G.solve_shots(analyzer, [good, bad, copy.deepcopy(good)],
                                          [np.zeros((48, 64), np.float32)] * 3)
                    self.assertFalse(solved[1]['valid'])
                    self.assertIsNone(solved[1]['axis_shift'][axis])

    def test_gap_repair_validates_only_after_enabled_axis_is_repaired(self):
        for axis, side in [('x', 'right'), ('y', 'bottom')]:
            cfg = G.Config((40, 35, 280, 205), axes=axis, sides=(side,),
                           side_policy='available', partial=True, shot_size=True, fill_gaps=1)
            analyzer = G.Analyzer(frame(), cfg)
            rows = [analyzer.analyze(im) for im in [frame(), np.zeros_like(frame()), frame()]]
            self.assertFalse(rows[1]['valid'])
            solved = G.solve_shots(analyzer, rows, [np.zeros((48, 64), np.float32)] * 3)
            self.assertTrue(solved[1]['valid'])
            self.assertEqual(solved[1]['filled'], [axis])
            self.assertEqual(solved[1]['reason'], 'filled_' + axis)

    def test_partial_side_ofx_keeps_missing_probes_explicit(self):
        cfg = G.Config((40, 35, 280, 205), axes='x', sides=('right',),
                       side_policy='available', partial=True)
        analyzer = G.Analyzer(frame(), cfg)
        rows = [analyzer.analyze(im) for im in [frame(), np.zeros_like(frame())]]
        for i, row in enumerate(rows):
            row.update(frame=i, source=f'f.{i:04d}.png')
        data = dict(config=asdict(cfg), reference=analyzer.reference, width=320,
                    height=240, frames=rows)
        lines = G.export_ofx(data).splitlines()
        self.assertEqual(lines[0], 'gatelock-ofx 2')
        for line in lines[-2:]:
            fields = line.split()
            self.assertEqual([fields[i] for i in (5, 7, 8)], ['nan'] * 3)
        self.assertEqual(lines[-1].split()[4], '0')


if __name__ == '__main__':
    unittest.main()
