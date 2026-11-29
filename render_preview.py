"""Render a diagnostic candidate sequence. Native host is preferred for finishing.
Uses original decoded pixels, no analysis prefilter, no color conversion.
"""
import argparse
import hashlib
import json
from pathlib import Path
import cv2
import numpy as np


def render(analysis, output):
    data=json.loads(Path(analysis).read_text())
    out=Path(output); out.mkdir(parents=True,exist_ok=False)
    for row in data['frames']:
        if hashlib.sha256(Path(row['source']).read_bytes()).hexdigest()!=row['sha256']:
            raise ValueError('Source changed after analysis: '+row['source'])
        source=cv2.imread(row['source'],cv2.IMREAD_UNCHANGED)
        if source is None: raise ValueError('Cannot read '+row['source'])
        h,w=source.shape[:2]
        if (w,h)!=(data['width'],data['height']): raise ValueError('Source dimensions changed')
        # An invalid frame is copied pixel-for-pixel, avoiding identity resampling.
        result=source if row['dx']==row['dy']==0 else cv2.warpAffine(
            source,np.array([[1,0,row['dx']],[0,1,row['dy']]],np.float64),(w,h),
            flags=cv2.INTER_CUBIC,borderMode=cv2.BORDER_CONSTANT,borderValue=0)
        if not cv2.imwrite(str(out/f'gate.{row["frame"]:06}.png'),result):
            raise IOError('Failed writing preview')

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('analysis');p.add_argument('output')
    args=p.parse_args();render(args.analysis,args.output)
