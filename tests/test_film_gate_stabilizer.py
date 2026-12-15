"""Tests for FilmGate Stabilizer clean naming, plain-language config schema,
per-edge border_tone (mixed bright/dark surrounds), and direct video (.mov) analysis.
"""
import json
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
import film_gate_stabilizer as FGS
import gatelock as G
from test_gatelock import frame


def mixed_border_frame(dx=0.0, dy=0.0, w=320, h=240, gate=(48, 36, 272, 204)):
    """Synthetic archival silent-print frame: bright left/right margins, dark top/bottom framelines."""
    l, t, r, b = gate
    y, x = np.mgrid[:h, :w].astype(np.float32)
    pic = 0.38 + 0.08 * np.sin((x - dx) / 9.0) * np.cos((y - dy) / 11.0)
    im = np.full((h, w), 0.78, np.float32)  # bright clear film base on left/right
    # Aperture interior
    in_x = np.clip(np.minimum(x - (l + dx), (r + dx) - x) + 0.5, 0.0, 1.0)
    in_y = np.clip(np.minimum(y - (t + dy), (b + dy) - y) + 0.5, 0.0, 1.0)
    # Dark horizontal framelines top and bottom across the aperture width
    im = im * (1.0 - in_x) + 0.06 * in_x
    im = im * (1.0 - in_x * in_y) + pic * (in_x * in_y)
    return np.repeat(im[..., None], 3, axis=-1)


class FilmGateStabilizerTests(unittest.TestCase):
    def test_plain_language_config_aliases_and_validation(self):
        raw = {
            'gate_box': [40, 35, 280, 205],
            'search_range': [14, 12],
            'tracked_edges': ['left', 'right', 'top', 'bottom'],
            'border_tone': ['bright', 'dark'],
            'edge_fallback': 'use_visible_edges',
            'allow_single_axis': True,
            'max_correction': 20,
            'grain_averaging': 4,
            'refinement_window': 5,
            'per_shot_gate_size': True,
            'bridge_gaps': 2,
            'ignore_regions': [[50, 50, 70, 70]],
        }
        cfg = FGS.Config.from_dict(raw)
        self.assertEqual(cfg.gate, [40, 35, 280, 205])
        self.assertEqual(cfg.radius, [14, 12])
        self.assertEqual(cfg.side_policy, 'available')
        self.assertTrue(cfg.partial)
        self.assertEqual(cfg.max_shift, 20)
        self.assertEqual(cfg.bin, 4)
        self.assertEqual(cfg.refine, 5)
        self.assertTrue(cfg.shot_size)
        self.assertEqual(cfg.fill_gaps, 2)
        self.assertEqual(FGS.side_polarity(cfg.polarity, 'left'), 'bright')
        self.assertEqual(FGS.side_polarity(cfg.polarity, 'right'), 'bright')
        self.assertEqual(FGS.side_polarity(cfg.polarity, 'top'), 'dark')
        self.assertEqual(FGS.side_polarity(cfg.polarity, 'bottom'), 'dark')
        self.assertEqual(FGS.format_polarity_header(cfg.polarity), 'bright bright dark dark')
        cfg.validate((240, 320, 3))

    def test_mixed_border_tone_tracks_bright_x_and_dark_y(self):
        gate = (48, 36, 272, 204)
        cfg = FGS.Config.from_dict({
            'gate_box': gate,
            'search_range': 12,
            'border_tone': ['bright', 'dark'],
            'edge_fallback': 'use_visible_edges',
            'max_correction': 16,
        })
        ref = mixed_border_frame(0.0, 0.0, gate=gate)
        analyzer = FGS.Analyzer(ref, cfg)
        for dx, dy in [(2.25, -1.75), (-3.5, 2.5), (0.75, 1.25)]:
            row = analyzer.analyze(mixed_border_frame(dx, dy, gate=gate))
            self.assertTrue(row['valid'], row)
            self.assertAlmostEqual(row['dx'], -dx, delta=0.15)
            self.assertAlmostEqual(row['dy'], -dy, delta=0.15)
            # Probe should move identically with the gate on all four edges
            self.assertIsNotNone(row['probe']['left'])
            self.assertIsNotNone(row['probe']['right'])
            self.assertIsNotNone(row['probe']['top'])
            self.assertIsNotNone(row['probe']['bottom'])

    def test_canonical_cli_outputs_clean_names_and_headers(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            shifts = [(0, 0), (2.0, -1.5), (-2.5, 1.0)]
            for i, (dx, dy) in enumerate(shifts):
                cv2.imwrite(str(d / f'clip_{100 + i}.png'), (frame(dx, dy) * 65535).astype(np.uint16))
            cfg_path = d / 'config.json'
            cfg_path.write_text(json.dumps({
                'gate_box': [40, 35, 280, 205],
                'search_range': 12,
                'border_tone': 'dark',
                'edge_fallback': 'use_visible_edges',
            }))
            out = d / 'out'
            subprocess.run(
                [sys.executable, str(ROOT / 'film_gate_stabilizer.py'),
                 '--input', str(d / 'clip_*.png'), '--config', str(cfg_path),
                 '--output', str(out), '--no-hash'],
                check=True, capture_output=True, text=True,
            )
            self.assertTrue((out / 'FilmGateStabilizer.ofx.txt').is_file())
            self.assertTrue((out / 'FilmGateStabilizer.nk').is_file())
            self.assertTrue((out / 'FilmGateStabilizer_transform.nk').is_file())
            self.assertTrue((out / 'FilmGateStabilizer.setting').is_file())
            lines = (out / 'FilmGateStabilizer.ofx.txt').read_text().splitlines()
            self.assertEqual(lines[0], 'film-gate-stabilizer-ofx 2')
            self.assertEqual(lines[2], 'border_tone dark')
            nk = (out / 'FilmGateStabilizer.nk').read_text()
            self.assertIn('name FilmGateStabilizer', nk)
            self.assertNotIn('GateLock', nk)
            setting = (out / 'FilmGateStabilizer.setting').read_text()
            self.assertIn('FilmGateStabilizerX', setting)
            self.assertNotIn('GateLock', setting)

    def _decoder(self, program):
        """Stream a one-pixel frame from a real child without requiring a codec."""
        start = subprocess.Popen
        children = []

        def launch(cmd, **options):
            child = start([sys.executable, '-c', program], **options)
            children.append(child)
            # A blocked pipe must fail the test without hanging the suite.
            timeout = threading.Timer(10, child.kill)
            timeout.start()
            self.addCleanup(timeout.cancel)
            return child

        for replacement in (mock.patch.object(G.shutil, 'which', return_value=sys.executable),
                            mock.patch.object(G, 'probe_video', return_value=(1, 1, 1)),
                            mock.patch.object(G, 'passthrough_sync_options', return_value=[]),
                            mock.patch.object(G.subprocess, 'Popen', side_effect=launch)):
            replacement.start()
            self.addCleanup(replacement.stop)
        return G.iter_video_frames('clip.mov'), children

    def test_video_reader_closes_early(self):
        frames, children = self._decoder(
            "import sys\nwhile True:\n    sys.stdout.buffer.write(bytes(6 * 1024))")
        self.addCleanup(frames.close)
        index, image = next(frames)
        self.assertEqual((index, image.shape), (0, (1, 1, 3)))
        frames.close()
        self.assertIsNotNone(children[0].poll())
        self.assertTrue(children[0].stdout.closed)

    def test_video_reader_reports_failure(self):
        frames, children = self._decoder(
            "import sys\nprint('broken frame', 'x' * 1048576, file=sys.stderr)\nsys.exit(7)")
        with self.assertRaisesRegex(RuntimeError, r'ffmpeg failed \(7\): broken frame') as failure:
            list(frames)
        self.assertLess(len(str(failure.exception)), 17000)
        self.assertTrue(children[0].stdout.closed)

    def test_video_reader_rejects_partial_frame(self):
        frames, children = self._decoder("import sys; sys.stdout.buffer.write(bytes(5))")
        with self.assertRaisesRegex(ValueError, 'Short read on video frame 0'):
            list(frames)
        self.assertTrue(children[0].stdout.closed)

    @unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe'), 'ffmpeg/ffprobe required')
    def test_direct_video_input_mov_prores(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            shifts = [(0.0, 0.0), (2.5, -1.5), (-2.0, 2.0), (1.0, -0.5)]
            for i, (dx, dy) in enumerate(shifts):
                cv2.imwrite(str(d / f'f_{i:04d}.png'), (mixed_border_frame(dx, dy) * 65535).astype(np.uint16))
            mov = d / 'test_clip.mov'
            subprocess.run(
                ['ffmpeg', '-y', '-v', 'error', '-framerate', '16', '-i', str(d / 'f_%04d.png'),
                 '-c:v', 'prores_ks', '-profile:v', '3', '-pix_fmt', 'yuv422p10le', str(mov)],
                check=True,
            )
            selected = list(G.iter_video_frames(mov, start=1, length=2))
            self.assertEqual([index for index, _ in selected], [1, 2])
            for index, image in selected:
                np.testing.assert_array_equal(image, G.read_video_frame(mov, index))
            cfg_path = d / 'config.json'
            cfg_path.write_text(json.dumps({
                'gate_box': [48, 36, 272, 204],
                'search_range': 12,
                'border_tone': ['bright', 'dark'],
                'edge_fallback': 'use_visible_edges',
            }))
            out = d / 'out'
            subprocess.run(
                [sys.executable, str(ROOT / 'film_gate_stabilizer.py'),
                 '--input', str(mov), '--config', str(cfg_path),
                 '--output', str(out), '--no-hash'],
                check=True, capture_output=True, text=True,
            )
            data = json.loads((out / 'analysis.json').read_text())
            self.assertEqual(len(data['frames']), 4)
            for row, (dx, dy) in zip(data['frames'], shifts):
                self.assertTrue(row['valid'], row)
                self.assertAlmostEqual(row['dx'], -dx, delta=0.25)
                self.assertAlmostEqual(row['dy'], -dy, delta=0.25)
            lines = (out / 'FilmGateStabilizer.ofx.txt').read_text().splitlines()
            self.assertEqual(lines[0], 'film-gate-stabilizer-ofx 2')
            self.assertEqual(lines[2], 'border_tone bright bright dark dark')


if __name__ == '__main__':
    unittest.main()
