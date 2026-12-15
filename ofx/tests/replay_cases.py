"""Replay prepared cases on a worker with Python's standard library only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--binary', type=Path, required=True)
    p.add_argument('--host', type=Path, required=True)
    p.add_argument('--cases', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--cuda', action='store_true')
    args = p.parse_args()
    rows = []
    args.out.parent.mkdir(parents=True, exist_ok=True)
    for record in json.loads((args.cases/'manifest.json').read_text()):
        # Live RGBA tests use the same device buffers as Resolve.
        if args.cuda and not record['case'].startswith('live_') and record['case'] not in ('opaque_rgba', 'transparent_border', 'sparse_alpha', 'nonopaque_rgba', 'buffer_1_13_0', 'buffer_1_5_13', 'reentrant_rgba', 'empty_image_field', 'action_both_progressive', 'action_both_unknown', 'action_both_interlaced') and not record['case'].startswith('geometry_gpu_'):
            continue
        path = args.cases/record['case']
        if args.cuda and record['case'].startswith('live_'):
            lines = (path/'case.txt').read_text().splitlines()
            values = lines[0].split()
            if int(values[2]) != 4 or int(values[4]) < 0 or 'OfxBitDepthFloat' not in lines[1]:
                continue
        if (path/'analysis2.txt').exists():
            (path/'analysis.txt').write_bytes((args.cases/'baseline_rgb'/'analysis.txt').read_bytes())
        env = {**os.environ, 'FGS_OFX_LOG': str(path/'replay.log')}
        start = time.monotonic()
        try:
            command = [str(args.host.resolve()), str(args.binary.resolve()), str(path.resolve())]
            if args.cuda: command.append('cuda')
            r = subprocess.run(command, env=env,
                               capture_output=True, text=True, timeout=300)
            row = {**record, 'passed': r.returncode == 0, 'returncode': r.returncode, 'stdout': r.stdout, 'stderr': r.stderr}
        except subprocess.TimeoutExpired:
            row = {**record, 'passed': False, 'error': '300s timeout'}
        row['seconds'] = time.monotonic()-start
        rows.append(row)
        print(('PASS' if row['passed'] else 'FAIL'), record['case'], row.get('stdout', '').strip(), flush=True)
        args.out.write_text(json.dumps({'scope': 'compiled OFX contract host; not a native application',
                                       'platform': platform.platform(), 'backend': 'CUDA' if args.cuda else 'CPU',
                                       'plugin_sha256': hashlib.sha256(args.binary.read_bytes()).hexdigest(), 'rows': rows}, indent=2)+'\n')
    if not rows:
        p.error("No compatible cases found")
    print(f'{sum(r["passed"] for r in rows)}/{len(rows)} passed')
    return 0 if all(r["passed"] for r in rows) else 1


if __name__ == '__main__':
    sys.exit(main())
