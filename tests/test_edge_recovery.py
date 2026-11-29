import sys,unittest
from pathlib import Path
import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from test_gatelock import frame
import gatelock as C

class CandidateTests(unittest.TestCase):
 def test_pair_recovers_gate_beyond_stronger_spurious_line(self):
  cfg=dict(gate=(40,35,280,205),radius=12,refine=4,max_shift=60,max_disagreement=2,side_policy='available',wide_radius=50)
  image=frame(0,28);image[80:86,42:279]=1.
  baseline=C.Analyzer(frame(),C.Config(**cfg)).analyze(image)
  actual=C.Analyzer(frame(),C.Config(**cfg,edge_candidates=8)).analyze(image)
  self.assertTrue(actual['valid']);self.assertAlmostEqual(actual['dy'],-28,delta=.2)
  self.assertIn('y',actual.get('recovered',[]))
  self.assertGreater(abs(baseline['dy']+28),3)
 def test_ambiguous_pairs_do_not_choose_one(self):
  a=C.Analyzer(frame(),C.Config((40,35,280,205),edge_candidates=4,max_shift=60))
  def edge(p):return {'valid':True,'position':p,'support':1.,'contrast':.5,'scatter':0.}
  row={'edges':{'left':edge(40),'right':edge(280),'top':{'valid':False},'bottom':{'valid':False}},'edge_hypotheses':{'top':[edge(40),edge(60)],'bottom':[edge(210),edge(230)]}}
  e,recovered,audit=a.recover_edges(row)
  self.assertFalse(recovered);self.assertEqual(audit['y'],'ambiguous_translations');self.assertFalse(e['top']['valid'])
 def test_unreadable_picture_does_not_create_a_gate(self):
  a=C.Analyzer(frame(),C.Config((40,35,280,205),edge_candidates=8,radius=12,wide_radius=30,refine=4))
  row=a.analyze(np.full_like(frame(),.3));self.assertFalse(row['valid']);self.assertFalse(row.get('recovered'))
 def test_reliable_edges_do_not_change_with_recovery_enabled(self):
  settings=dict(gate=(40,35,280,205),radius=12,side_policy='available')
  a=C.Analyzer(frame(),C.Config(**settings,edge_candidates=8));b=C.Analyzer(frame(),C.Config(**settings))
  for x,y in [(0,0),(2.2,-1.8),(-3.5,6.1)]:
   lhs=a.analyze(frame(x,y));rhs=b.analyze(frame(x,y));self.assertEqual(lhs['dx'],rhs['dx']);self.assertEqual(lhs['dy'],rhs['dy']);self.assertEqual(lhs['edges'],rhs['edges']);self.assertEqual(lhs['valid'],rhs['valid']);self.assertFalse(lhs.get('recovered'))
if __name__=='__main__':unittest.main()
