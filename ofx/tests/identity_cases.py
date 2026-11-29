"""Independent-seed identity regressions, including cache transitions and flat scenes.
Generate with: python ofx/tests/identity_cases.py NEW_DIRECTORY
Replay with replay_cases.py. Blended/foreign/ambiguous frames must be unchanged.
"""
import json
from pathlib import Path
import sys
import numpy as np
from run_scenarios import fixture, sidecar, shifted

root = Path(sys.argv[1]); root.mkdir(parents=True, exist_ok=False)
source, moves, gate = fixture(w=193, h=147, seed=8492)
records = []

def write(name, images, expected, text):
    p=root/name; p.mkdir()
    n,h,w,c=images.shape
    (p/'case.txt').write_text(f'{w} {h} {c} {n} 1 13 0 0 0 0 32 0 1 2 1 1\nOfxFieldNone OfxBitDepthFloat\n'+' '.join(str(1001+i) for i in range(n))+'\n')
    (p/'analysis.txt').write_text(text)
    images.astype(np.float32).tofile(p/'source.f32'); expected.astype(np.float32).tofile(p/'expected.f32')
    records.append({'case':name,'frames':n,'shape':[w,h,c],'expected_status':0})

analysis=sidecar(source,moves,gate)
for fraction in [.05,.1,.25,.5,.75,.9,.95]:
    blend=source[:-1]*(1-fraction)+source[1:]*fraction
    write(f'blend_{fraction}',blend,blend,analysis)
foreign=source.copy();l,t,r,b=gate
foreign[:,t+8:b-8,l+8:r-8]=1-foreign[:,t+8:b-8,l+8:r-8]
write('foreign_picture_same_gate',foreign,foreign,analysis)

# No scene texture: boundary profiles still distinguish a double/averaged gate.
y,x=np.mgrid[:147,:193]; flat=[]
for dx,dy in moves:
    a=np.clip(np.minimum.reduce([x-l-dx,r+dx-x,y-t-dy,b+dy-y])/2+.5,0,1)
    flat.append(.01+a[...,None]*(np.array([.4,.6,.5])-.01))
flat=np.array(flat,dtype=np.float32)
for fraction in [.1,.5,.9]:
    blend=flat[:-1]*(1-fraction)+flat[1:]*fraction
    write(f'flat_blend_{fraction}',blend,blend,sidecar(flat,moves,gate))

# Acquiring a correct lock must not permit a later synthesized frame through it.
mix=source.copy();mix[8:16]=(source[8:16]+source[9:17])*.5
expected=shifted(source,-moves);expected[8:16]=mix[8:16]
write('real_blend_real',mix,expected,analysis)
(root/'real_blend_real'/'case.txt').write_text((root/'real_blend_real'/'case.txt').read_text().replace('32 0 1 2 1 1','32 0 -1 2 1 1'))

# Exact duplicate pictures with incompatible corrections have no inferable identity.
identical=np.repeat(source[:1],12,axis=0)
write('duplicate_picture_ambiguous',identical,identical,sidecar(identical,moves[:12],gate))
(root/'manifest.json').write_text(json.dumps(records,indent=2)+'\n')
