import sys,unittest
from pathlib import Path
import cv2,numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import gatelock as G
cv2.setNumThreads(2)
RECTS=((32,40,72,80),(328,40,368,80),(32,160,72,200),(328,160,368,200))
def film(dx=0.,dy=0.,scene=0,occluded=(),seed=1):
 rng=np.random.default_rng(seed);h,w=220,400;y,x=np.mgrid[:h,:w];base=(.12+.008*np.sin(x/9)+.004*np.cos(y/7)).astype('float32')
 for i,(l,t,r,b) in enumerate(RECTS):
  if i not in occluded:base[t:b,l:r]=.92
 base=cv2.GaussianBlur(base,(0,0),.8);base[:,100:300]+=(.05*np.sin((x[:,100:300]-scene)/11)).astype('float32');base+=rng.normal(0,.0008,base.shape).astype('float32')
 return cv2.warpAffine(base,np.array([[1,0,dx],[0,1,dy]],np.float32),(w,h),flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_CONSTANT,borderValue=.12)
def cfg(**kw):return G.Config(**{**dict(gate=(85,20,315,205),sides=(),axes='xy',side_policy='available',partial=True,hole_rects=RECTS,hole_search=(28,40),hole_tolerance=2,max_shift=60),**kw})
class HoleTrackingTests(unittest.TestCase):
 def test_short_strip_known_subpixel_and_large_moves(self):
  a=G.Analyzer(film(),cfg())
  for dx,dy in [(0,0),(2.25,-3.5),(-8.5,9.25),(24,-23)]:
   with self.subTest(dx=dx,dy=dy):
    r=a.analyze(film(dx,dy));self.assertTrue(r['valid'],r);self.assertAlmostEqual(r['dx'],-dx,delta=.15);self.assertAlmostEqual(r['dy'],-dy,delta=.15);self.assertEqual(r['hole'],['x','y'])
 def test_moving_picture_does_not_move_stationary_film(self):
  a=G.Analyzer(film(),cfg());r=a.analyze(film(scene=70));self.assertTrue(r['valid']);self.assertLess(max(abs(r['dx']),abs(r['dy'])),.05)
 def test_one_visible_hole_is_not_enough(self):
  a=G.Analyzer(film(),cfg());r=a.analyze(film(occluded=(1,2,3)));self.assertFalse(r['valid']);self.assertEqual((r['dx'],r['dy']),(0,0))
 def test_two_visible_holes_survive_other_occlusions(self):
  a=G.Analyzer(film(),cfg());r=a.analyze(film(4,-6,occluded=(2,3)));self.assertTrue(r['valid'],r);self.assertAlmostEqual(r['dy'],6,delta=.15)
 def test_hole_shape_damage_is_rejected(self):
  a=G.Analyzer(film(),cfg());im=film();im[15:105,10:75]=.92;im[15:105,330:395]=.92;im[130:215,10:75]=.92;im[130:215,330:395]=.92;r=a.analyze(im);self.assertFalse(r['valid'])
 def test_disabled_axis_stays_zero(self):
  a=G.Analyzer(film(),cfg(axes='y'));r=a.analyze(film(5,-6));self.assertTrue(r['valid']);self.assertEqual(r['dx'],0);self.assertAlmostEqual(r['dy'],6,delta=.15)
 def test_limits_and_pitch_alias_are_not_relaxed(self):
  with self.assertRaises(ValueError):G.Analyzer(film(),cfg(hole_search=(28,60)))
  a=G.Analyzer(film(),cfg(max_shift=4));r=a.analyze(film(0,12));self.assertFalse(r['valid'])
 def test_overlapping_reference_holes_are_rejected(self):
  with self.assertRaises(ValueError):G.Analyzer(film(),cfg(hole_rects=(RECTS[0],RECTS[0])))
 def test_uint16_and_float_agree(self):
  a=G.Analyzer(film(),cfg());b=G.Analyzer((film()*65535).astype('uint16'),cfg());x=a.analyze(film(2.25,-3.5));y=b.analyze((film(2.25,-3.5)*65535).astype('uint16'));self.assertAlmostEqual(x['dx'],y['dx'],delta=.01);self.assertAlmostEqual(x['dy'],y['dy'],delta=.01)
 def test_inverted_uint16_holes(self):
  convert=lambda x:((1-x)*65535).astype('uint16')
  a=G.Analyzer(convert(film()),cfg(polarity='bright'));r=a.analyze(convert(film(2.25,-3.5)));self.assertTrue(r['valid']);self.assertAlmostEqual(r['dx'],-2.25,delta=.15);self.assertAlmostEqual(r['dy'],3.5,delta=.15)
 def test_contradictory_complete_holes_do_not_take_a_majority_vote(self):
  a=G.Analyzer(film(),cfg());im=film();im[:,300:]=film(7,0)[:,300:];r=a.analyze(im)
  self.assertFalse(r['hole_measure']['axes']['x']['valid']);self.assertIsNone(r['axis_shift']['x']);self.assertEqual(r['dx'],0)
 def test_single_edge_guard_uses_physical_corroboration(self):
  ref=film();ref[:,100:300]+=.35
  options=dict(gate=(100,20,300,205),sides=('right',),axes='x',single_edge_guard=5)
  a=G.Analyzer(ref,cfg(**options));damaged=ref.copy();damaged[:,300:312]=.5
  r=a.analyze(damaged);self.assertTrue(r['valid']);self.assertLess(abs(r['dx']),.1);self.assertEqual(r['hole_guard']['x'],'not_corroborated');self.assertIn('x',r['hole'])
  moved=cv2.warpAffine(ref,np.array([[1,0,12],[0,1,0]],np.float32),(400,220),borderValue=.12)
  r=a.analyze(moved);self.assertTrue(r['valid']);self.assertAlmostEqual(r['dx'],-12,delta=.15);self.assertEqual(r['hole_guard']['x'],'corroborated')
 def test_lazy_dpx_matches_full_decode(self):
  import struct,tempfile
  with tempfile.TemporaryDirectory() as folder:
   paths=[]
   for i,image in enumerate((film(),film(2.25,-3.5))):
    h,w=image.shape;head=bytearray(2048);head[:4]=b'SDPX';head[4:8]=struct.pack('>I',2048);head[768:780]=struct.pack('>HHII',0,1,w,h);head[800]=50;head[803]=16
    path=Path(folder)/f'{i}.dpx';rgb=np.repeat((image*65535).astype('>u2')[...,None],3,axis=2);path.write_bytes(head+rgb.tobytes());paths.append(path)
   full=G.Analyzer(G.read_image(paths[0]),cfg()).analyze(G.read_image(paths[1]))
   lazy=G.Analyzer(G.read_image(paths[0]),cfg()).analyze(G.read_image(paths[1],lazy=True))
   self.assertTrue(lazy['valid']);self.assertEqual(full['hole_measure'],lazy['hole_measure']);self.assertEqual((full['dx'],full['dy']),(lazy['dx'],lazy['dy']))
 def test_one_row_requires_explicit_pitch_and_guard_requires_holes(self):
  with self.assertRaises(ValueError):G.Analyzer(film(),cfg(hole_rects=RECTS[:2]))
  self.assertTrue(G.Analyzer(film(),cfg(hole_rects=RECTS[:2],perf_pitch=120)).analyze(film(2,3))['valid'])
  for value in (-1,float('nan')):
   with self.assertRaises(ValueError):G.Analyzer(film(),cfg(single_edge_guard=value))
  with self.assertRaises(ValueError):G.Analyzer(film(),cfg(hole_rects=(),sides=('right',),axes='x',single_edge_guard=5))
 def test_exclusions_are_applied_to_current_holes(self):
  with self.assertRaises(ValueError):G.Analyzer(film(),cfg(exclusions=((35,45,50,60),)))
  a=G.Analyzer(film(),cfg(exclusions=((73,25,100,215),)))
  r=a.analyze(film(12,0));self.assertTrue(r['valid'])
  self.assertEqual([q['reason'] for q in r['hole_measure']['holes'][:1]],['excluded_hole'])
  self.assertEqual(r['hole_measure']['axes']['x']['holes'],[1,3])
 def test_duplicate_hole_patterns_are_refused(self):
  a=G.Analyzer(film(),cfg(hole_search=(120,40)));im=film()
  for hole in a.hole_tracker.holes:
   x0,y0,x1,y1=hole['crop'];offset=100 if x0<100 else -100
   im[y0:y1,x0+offset:x1+offset]=im[y0:y1,x0:x1]
  r=a.analyze(im);self.assertFalse(r['valid']);self.assertEqual((r['dx'],r['dy']),(0,0))
  self.assertTrue(all(h['reason']=='ambiguous_hole' for h in r['hole_measure']['holes']))
if __name__=='__main__':unittest.main()
