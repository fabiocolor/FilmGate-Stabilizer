"""Recovery acceptance: physical geometry, operator limits and export behavior."""
import sys,unittest,json,tempfile,struct,subprocess,hashlib
from pathlib import Path
import cv2,numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from test_gatelock import frame
import gatelock as G
cv2.setNumThreads(2)

class RecoveryTests(unittest.TestCase):
 def config(self,**kwargs):
  return G.Config(**{**dict(gate=(40,35,280,205),radius=12,refine=4,max_shift=60,max_disagreement=2,side_policy='available',wide_radius=50,edge_candidates=8),**kwargs})
 def difficult(self):
  im=frame(0,28);im[80:86,42:279]=1.;return im
 def test_bright_uint16_recovery(self):
  conv=lambda im:((1-im)*65535).astype(np.uint16)
  a=G.Analyzer(conv(frame()),self.config(polarity='bright'))
  r=a.analyze(conv(self.difficult()));self.assertTrue(r['valid']);self.assertAlmostEqual(r['dy'],-28,delta=.2);self.assertIn('recovered_y',r['reason'])
 def test_limits_do_not_accept_large_recovery(self):
  a=G.Analyzer(frame(),self.config(max_shift=20))
  r=a.analyze(self.difficult());self.assertFalse(r['valid']);self.assertNotIn('y',r.get('recovered',[]));self.assertEqual(r['dy'],0)
 def test_disabled_axis_is_not_recovered(self):
  a=G.Analyzer(frame(),self.config(axes='x'))
  r=a.analyze(self.difficult());self.assertEqual(r['dy'],0);self.assertNotIn('y',r.get('recovered',[]));self.assertTrue(r['valid'])
 def test_required_sides_must_all_be_measured_after_recovery(self):
  a=G.Analyzer(frame(),self.config(side_policy='required'))
  r=a.analyze(self.difficult());self.assertTrue(r['valid']);self.assertAlmostEqual(r['dy'],-28,delta=.2)
  image=self.difficult();image[:,:65]=.3
  r=a.analyze(image);self.assertFalse(r['valid']);self.assertEqual((r['dx'],r['dy']),(0,0))
 def test_recovered_boundary_replaces_perforation_attribution(self):
  ref=frame();image=frame(0,24);image[80:86,42:279]=1.;y=np.arange(240)
  for im,shift in [(ref,0),(image,24)]:
   im[:,300:312]=.02+.8*np.clip(1.5*np.sin(2*np.pi*(y-shift)/100),0,1)[:,None]
  cfg=dict(perforations=(300,0,312,240),perf_pitch=100)
  baseline=G.Analyzer(ref,self.config(**cfg,edge_candidates=1)).analyze(image)
  self.assertEqual(baseline['reason'],'perf_y')
  recovered=G.Analyzer(ref,self.config(**cfg)).analyze(image)
  self.assertTrue(recovered['valid']);self.assertAlmostEqual(recovered['dy'],-24,delta=.2)
  self.assertEqual(recovered['reason'],'recovered_y');self.assertNotIn('perf',recovered)
  self.assertIn('perf_measure',recovered)  # retain the unused measurement for audit
 def test_operator_disabled_edge_is_not_restored(self):
  a=G.Analyzer(frame(),self.config(sides=('left','right','bottom')))
  r=a.analyze(self.difficult());self.assertNotIn('top',r['edges']);self.assertNotIn('y',r.get('recovered',[]))
 def test_fully_excluded_search_does_not_vote(self):
  a=G.Analyzer(frame(),self.config())
  a.config.exclusions=((0,0,320,100),)
  self.assertEqual(a.hypotheses(self.difficult(),'top',{'valid':False}),[])
 def test_shot_size_recovers_after_trusted_measurements(self):
  a=G.Analyzer(frame(),self.config(shot_size=True))
  images=[frame()]*3+[self.difficult()];rows=[a.analyze(im) for im in images]
  self.assertNotIn('recovered',rows[-1])
  got=G.solve_shots(a,rows,[np.zeros((48,64),np.float32)]*4)
  self.assertTrue(got[-1]['valid']);self.assertAlmostEqual(got[-1]['dy'],-28,delta=.2);self.assertIn('recovered_y',got[-1]['reason']);self.assertAlmostEqual(got[-1]['gate_size']['y'],170,delta=.2)
 def test_no_cross_cut_size_estimate(self):
  a=G.Analyzer(frame(),self.config(shot_size=True))
  rows=[a.analyze(im) for im in [frame()]*3+[self.difficult()]]
  got=G.solve_shots(a,rows,[np.zeros((48,64),np.float32)]*3+[np.ones((48,64),np.float32)])
  self.assertEqual(got[-1]['shot'],1);self.assertIsNone(got[-1]['gate_size']['y']);self.assertAlmostEqual(got[-1]['dy'],-28,delta=.2)
 def test_duplicate_physical_gates_remain_ambiguous(self):
  a=G.Analyzer(frame(),self.config())
  def e(p):return dict(valid=True,position=p,support=1.,contrast=.5,scatter=0.)
  row=dict(edges={**a.reference['edges'],'top':{'valid':False},'bottom':{'valid':False}},edge_hypotheses={'top':[e(40),e(60)],'bottom':[e(210),e(230)]})
  edges,recovered,audit=a.recover_edges(row);self.assertFalse(recovered);self.assertFalse(edges['top']['valid']);self.assertEqual(audit['y'],'ambiguous_translations')
 def test_mismatched_gate_size_is_rejected(self):
  a=G.Analyzer(frame(),self.config())
  def e(p):return dict(valid=True,position=p,support=1.,contrast=.5,scatter=0.)
  row=dict(edges=a.reference['edges'],edge_hypotheses={'top':[e(50)],'bottom':[e(190)]})
  _,recovered,audit=a.recover_edges(row);self.assertFalse(recovered);self.assertEqual(audit['y'],'no_agreeing_pair')
 def test_lazy_dpx_recovery_matches_full_decode(self):
  def write(p,image):
   h,w=image.shape;head=bytearray(2048);head[:4]=b'SDPX';head[4:8]=struct.pack('>I',2048);head[768:780]=struct.pack('>HHII',0,1,w,h);head[800]=50;head[803]=16
   p.write_bytes(head+np.repeat((image*65535).astype('>u2')[:,:,None],3,axis=2).tobytes())
  with tempfile.TemporaryDirectory() as d:
   p=Path(d)/'source.dpx';ref=Path(d)/'reference.dpx';write(p,self.difficult());write(ref,frame());a=G.Analyzer(G.read_dpx(ref),self.config())
   full=a.analyze(G.read_dpx(p));lazy=a.analyze(G.LazyDPX(p));self.assertEqual(full,lazy);self.assertAlmostEqual(lazy['dy'],-28,delta=.2)
 def test_wide_zero_pair_uses_normal_search(self):
  a=G.Analyzer(frame(),self.config(wide_radius=[0,0]));r=a.analyze(frame(2,-3));self.assertTrue(r['valid']);self.assertAlmostEqual(r['dy'],3,delta=.2)
 def test_invalid_candidate_count_is_rejected(self):
  for n in [0,9,-1,2.5,'8']:
   with self.subTest(n=n),self.assertRaises(ValueError):G.Analyzer(frame(),self.config(edge_candidates=n))
 def test_cli_recovered_frames_export_identically_with_parallel_workers(self):
  with tempfile.TemporaryDirectory() as d:
   d=Path(d)
   for i,im in enumerate([frame(),frame(),frame(),self.difficult()]):
    self.assertTrue(cv2.imwrite(str(d/f'f.{i:04d}.png'),(im*65535).astype(np.uint16)))
   from dataclasses import asdict
   (d/'config.json').write_text(json.dumps(asdict(self.config(shot_size=True))))
   outputs=[]
   for jobs in (1,2):
    out=d/f'jobs{jobs}'
    result=subprocess.run([sys.executable,str(Path(G.__file__)),
        '--input',str(d/'f.*.png'),'--config',str(d/'config.json'),
        '--output',str(out),'--first','1001','--jobs',str(jobs)],
        check=True,capture_output=True,text=True)
    summary=json.loads(result.stdout);self.assertEqual(summary['recovered'],[1004])
    data=json.loads((out/'analysis.json').read_text());r=data['frames'][-1]
    self.assertEqual(r['recovered'],['y']);self.assertAlmostEqual(r['dy'],-28,delta=.2)
    self.assertEqual(r['sha256'],hashlib.sha256((d/'f.0003.png').read_bytes()).hexdigest())
    self.assertIn('boundary pairs: [1004]',(out/'review.txt').read_text())
    sidecar=(out/'GateLock.ofx.txt').read_text();self.assertTrue(sidecar.startswith('gatelock-ofx 2\n'))
    row=sidecar.splitlines()[-1].split();self.assertEqual(row[0],'1004');self.assertEqual(row[4],'1');self.assertAlmostEqual(float(row[3]),r['dy'],delta=1e-8)
    outputs.append({name:(out/name).read_bytes() for name in ['analysis.json','GateLock.ofx.txt','GateLock.nk','GateLock_transform.nk','GateLock.setting','review.txt']})
   self.assertEqual(outputs[0],outputs[1])

if __name__=='__main__':unittest.main()
