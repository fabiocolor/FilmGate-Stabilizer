"""Replay prepared positive-stride cases through native OFX Metal or CUDA buffers.

The original cases remain unchanged. RGB fixtures become opaque RGBA copies;
negative CPU strides are covered by run_scenarios.py, not native GPU buffers.
This is a contract-host test, not a test inside Resolve or Nuke.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--cases', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--backend', choices=('metal','cuda'), default='metal')
    args = parser.parse_args()
    gpu = args.backend
    label = 'Metal' if gpu == 'metal' else 'CUDA'
    if gpu == 'metal' and sys.platform != 'darwin':
        parser.error('Direct Metal buffer tests require macOS')
    build, cases, out = (p.resolve() for p in (args.build, args.cases, args.out))
    folder = {'darwin': 'MacOS', 'win32': 'Win64'}.get(sys.platform, 'Linux-x86-64')
    binary = build/'FilmGateStabilizer.ofx.bundle/Contents'/folder/'FilmGateStabilizer.ofx'
    host = build/('gatelock_scenario_host.exe' if sys.platform == 'win32' else 'gatelock_scenario_host')
    if not binary.is_file() or not host.is_file():
        parser.error('Build the plugin and scenario host first')
    if out.exists():
        parser.error('Use a new output directory to preserve earlier evidence')
    records = json.loads((cases/'manifest.json').read_text())
    out.mkdir(parents=True)
    rows = []
    for record in records:
        name = record['case']
        source = cases/name
        lines = (source/'case.txt').read_text().splitlines()
        values = lines[0].split()
        w, h, channels, frames, sign = map(int, values[:5])
        if sign < 0 or (len(lines) > 1 and 'OfxBitDepthFloat' not in lines[1]):
            continue
        target = out/name
        shutil.copytree(source, target)
        if (target/'analysis2.txt').exists():
            (target/'analysis.txt').write_bytes((cases/'baseline_rgb/analysis.txt').read_bytes())
        if channels == 3:
            for filename in ('source.f32', 'expected.f32', 'expected2.f32'):
                path = target/filename
                if path.exists():
                    pixels = np.fromfile(path, np.float32).reshape(frames, h, w, 3)
                    alpha = np.ones((frames, h, w, 1), np.float32)
                    np.concatenate([pixels, alpha], axis=-1).tofile(path)
            values[2] = '4'
            lines[0] = ' '.join(values)
            (target/'case.txt').write_text('\n'.join(lines)+'\n')
        env = {**os.environ, 'FGS_OFX_LOG': str(target/'plugin.log')}
        started = time.monotonic()
        try:
            result = subprocess.run([str(host), str(binary), str(target), gpu],
                                    env=env, capture_output=True, text=True, timeout=120)
            row = {'case': name, 'passed': result.returncode == 0,
                   'returncode': result.returncode, 'stdout': result.stdout,
                   'stderr': result.stderr}
        except subprocess.TimeoutExpired:
            row = {'case': name, 'passed': False, 'error': '120s timeout'}
        row['seconds'] = time.monotonic()-started
        rows.append(row)
        print('PASS' if row['passed'] else 'FAIL', name, row.get('stdout', '').strip(), flush=True)
        (out/'results.json').write_text(json.dumps({
            'scope': f'OFX contract host with native {label} buffers',
            'backend': f'{label} buffers',
            'plugin_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
            'rows': rows,
        }, indent=2)+'\n')
    print(f'{sum(row["passed"] for row in rows)}/{len(rows)} passed')
    return 0 if rows and all(row['passed'] for row in rows) else 1


if __name__ == '__main__':
    sys.exit(main())
