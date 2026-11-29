import sys
import subprocess
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cv2
import numpy as np
from gatelock import export_ofx, export_nuke_transform, Analyzer, Config, export_nuke, export_fusion, solve_shots, find_shots


def frame(dx=0., dy=0., scene=0, bright=False, missing=()):
    h,w=240,320
    y,x=np.mgrid[:h,:w].astype(np.float32)
    # Soft original camera aperture, moving independently from scene and sprockets.
    gate=np.minimum.reduce([x-40-dx, 280+dx-x, y-35-dy, 205+dy-y])
    alpha=np.clip(gate+.5,0,1)
    content=.5+.1*np.sin((x+scene*31)/11)+.08*np.cos((y-scene*19)/9)
    image=alpha*content+.015*(1-alpha)
    image[80:120,120+scene%30:150+scene%30]=.9
    # Scanner-locked sprocket-like marks outside the analysis strips.
    image[10:25,5:20]=.8
    for side in missing:
        if side=='left': image[:,:65]=.4
        if side=='top': image[:60,:]=.4
    if bright: image=1-image
    return image.astype(np.float32)


class GateTests(unittest.TestCase):
    def test_available_sides_survive_a_lost_edge(self):
        strict=Analyzer(frame(),Config((40,35,280,205),radius=12))
        lenient=Analyzer(frame(),Config((40,35,280,205),radius=12,side_policy='available'))
        image=frame(2.25,-1.5,missing=('left',))
        self.assertFalse(strict.analyze(image)['valid'])
        row=lenient.analyze(image)
        self.assertTrue(row['valid'])
        self.assertAlmostEqual(row['dx'],-2.25,delta=.15)
        self.assertAlmostEqual(row['dy'],1.5,delta=.15)

    def test_available_sides_still_fail_when_an_axis_has_none(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=12,side_policy='available',sides=('left','top','bottom')))
        self.assertFalse(a.analyze(frame(missing=('left',)))['valid'])

    def test_steadier_edge_gets_more_weight(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=12,side_policy='available',max_disagreement=8))
        image=frame(1.5,0).copy()
        rng=np.random.default_rng(3)
        # Roughen only the left edge so its per-line positions scatter.
        for y in range(35,205):
            image[y,int(30+rng.integers(0,8)):int(52+rng.integers(-6,6))]=.015
        row=a.analyze(image)
        if row['valid']:
            self.assertLess(row['edges']['right']['scatter'],row['edges']['left'].get('scatter',9))
            self.assertAlmostEqual(row['dx'],-1.5,delta=1.2)

    def test_refine_finds_a_large_jump_and_ignores_scene_edges(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=[12,28],refine=4,max_shift=30))
        row=a.analyze(frame(0,-24.5,scene=7))
        self.assertTrue(row['valid'])
        self.assertAlmostEqual(row['dy'],24.5,delta=.15)

    def test_refine_clamps_a_search_past_the_image(self):
        c=Config((40,35,280,205),radius=[12,50],refine=4)
        self.assertTrue(Analyzer(frame(),c).reference['valid'])
        with self.assertRaises(ValueError):
            Analyzer(frame(),Config((40,35,280,205),radius=[12,50]))

    def test_invalid_new_options_are_rejected(self):
        for bad in (dict(side_policy='maybe'),dict(refine=-1),dict(radius=[12,1]),dict(radius=[1,2,3])):
            with self.assertRaises(ValueError):
                Analyzer(frame(),Config((40,35,280,205),**{'radius':12,**bad}))

    def test_search_range_follows_reference_edge_not_inexact_gate(self):
        # The gate is 8 px from the true edges; a 16 px shift must still be found both ways.
        a=Analyzer(frame(),Config((48,43,288,213),radius=16))
        for dx,dy in [(16,16),(-16,-16)]:
            r=a.analyze(frame(dx,dy))
            self.assertTrue(r['valid'],r)
            self.assertAlmostEqual(r['dx'],-dx,delta=.3)
            self.assertAlmostEqual(r['dy'],-dy,delta=.3)

    def test_read_dpx_16_and_10_bit(self):
        import struct,tempfile
        from gatelock import read_dpx
        w,h=3,2
        rgb=np.arange(w*h*3,dtype=np.uint16).reshape(h,w,3)*1000
        def header(order,bits,packing):
            head=bytearray(2048)
            head[:4]=b'SDPX' if order=='>' else b'XPDS'
            head[4:8]=struct.pack(order+'I',2048)
            head[768:780]=struct.pack(order+'HHII',0,1,w,h)
            head[800]=50;head[803]=bits
            head[804:808]=struct.pack(order+'HH',packing,0)
            return bytes(head)
        with tempfile.TemporaryDirectory() as d:
            for order in '><':
                p=Path(d)/'a.dpx'
                p.write_bytes(header(order,16,0)+rgb.astype(order+'u2').tobytes())
                np.testing.assert_array_equal(read_dpx(p),rgb[...,::-1])
            ten=rgb>>6
            words=(ten[...,0].astype(np.uint32)<<22)|(ten[...,1].astype(np.uint32)<<12)|(ten[...,2].astype(np.uint32)<<2)
            p=Path(d)/'b.dpx'
            p.write_bytes(header('>',10,1)+words.astype('>u4').tobytes())
            np.testing.assert_array_equal(read_dpx(p),(ten<<6)[...,::-1])
            p.write_bytes(header('>',12,1)+words.astype('>u4').tobytes())
            with self.assertRaises(ValueError):
                read_dpx(p)

    def test_bin_recovers_edge_through_heavy_grain(self):
        rng=np.random.default_rng(3)
        grain=lambda image: (image+rng.normal(0,.5,image.shape)).astype(np.float32)
        config=dict(gate=(40,35,280,205),radius=12,refine=4,max_spread=1.5,min_support=.4,side_policy='available')
        reference=grain(frame())
        support=lambda c: Analyzer(reference,c).reference['edges']['left']['support']
        self.assertGreater(support(Config(bin=4,**config)),support(Config(**config)))
        a=Analyzer(reference,Config(bin=4,**config))
        r=a.analyze(grain(frame(4.5,-3.25)))
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-4.5,delta=1)
        self.assertAlmostEqual(r['dy'],3.25,delta=1)

    def test_bin_respects_exclusions(self):
        damage=lambda image: (image.__setitem__((slice(60,120),slice(30,60)),.9),image)[1]
        a=Analyzer(damage(frame()),Config((40,35,280,205),radius=12,bin=4,exclusions=[(20,60,70,120)],sides=('left','top')))
        r=a.analyze(damage(frame(3,0)))
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-3,delta=.3)

    def wider(self,dx=0.,widen=0.,lost=False):
        # Same centre as frame(dx), but the gate is `widen` px wider, as after a cut.
        image=frame(dx)
        h,w=image.shape
        y,x=np.mgrid[:h,:w].astype(np.float32)
        alpha=np.clip(np.minimum(280+dx+widen/2-x,x-40-dx+widen/2)+.5,0,1)*np.clip(np.minimum(y-35,205-y)+.5,0,1)
        image=(alpha*.6+.015*(1-alpha)).astype(np.float32)
        if lost:  # A dark picture hides the left edge.
            image[:,:75]=.015
        return image

    def test_shot_size_keeps_single_side_frames_in_line_with_their_shot(self):
        config=Config((40,35,280,205),radius=14,side_policy='available',max_disagreement=3,shot_size=True,sides=('left','right','top','bottom'))
        a=Analyzer(frame(),config)
        # Shot two is 10 px wider and one of its frames has no left edge. A shot's own size is
        # trusted from three agreeing two-edge frames.
        frames=[frame(),frame(1),frame(2),self.wider(1,10),self.wider(1,10,lost=True),self.wider(3,10),self.wider(2,10)]
        signatures=[np.full((48,64),v,np.float32) for v in (.1,.1,.1,.5,.5,.5,.5)]
        rows=[a.analyze(f) for f in frames]
        self.assertTrue(rows[4]['valid'])
        self.assertAlmostEqual(rows[4]['dx'],-6,delta=.3)  # Single pass: off by half the widening.
        self.assertEqual(rows[3]['reason'],'opposing_edges_disagree_x')
        rows=solve_shots(a,rows,signatures)
        self.assertEqual([r['shot'] for r in rows],[0,0,0,1,1,1,1])
        for r,expected in zip(rows,(0,-1,-2,-1,-1,-3,-2)):
            self.assertTrue(r['valid'],r)
            self.assertAlmostEqual(r['dx'],expected,delta=.3)
        self.assertAlmostEqual(rows[4]['gate_size']['x'],250,delta=.3)

    def test_shot_without_both_sides_is_steady_on_the_reference_size(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=14,side_policy='available',max_disagreement=3,shot_size=True))
        # Shot two shows only its right edge. Its frames are placed with the reference size, so
        # they carry one constant framing offset (half the size change) and no jitter.
        frames=[self.wider(0,10)]*3+[self.wider(d,10,lost=True) for d in (2,0,3)]
        rows=solve_shots(a,[a.analyze(f) for f in frames],[np.full((48,64),v,np.float32) for v in (.1,.1,.1,.5,.5,.5)])
        self.assertEqual([r['shot'] for r in rows],[0,0,0,1,1,1])
        self.assertIsNone(rows[3]['gate_size']['x'])
        offsets=[r['dx']+d for r,d in zip(rows[3:],(2,0,3))]
        self.assertLess(max(offsets)-min(offsets),.3)

    def test_shot_size_needs_agreeing_frames(self):
        # One two-edge frame in a long shot (a picture edge taken for the gate) is not enough to
        # change the size used for that shot's one-edge frames; the reference size is used.
        a=Analyzer(frame(),Config((40,35,280,205),radius=14,side_policy='available',max_disagreement=3,shot_size=True))
        frames=[self.wider(2,0,lost=True)]*9+[self.wider(2,8)]
        rows=solve_shots(a,[a.analyze(f) for f in frames],[np.zeros((48,64),np.float32)]*10)
        self.assertIsNone(rows[0]['gate_size']['x'])
        self.assertAlmostEqual(rows[0]['dx'],-2,delta=.3)

    def test_fill_gaps_interpolates_only_the_lost_axis_inside_a_shot(self):
        config=Config((40,35,280,205),radius=14,side_policy='available',shot_size=True,fill_gaps=2)
        a=Analyzer(frame(),config)
        def lost_x(dx,dy):
            image=frame(dx,dy); image[:,:75]=.015; image[:,250:]=.015
            return image
        frames=[frame(2,1),lost_x(4,2),lost_x(6,3),frame(8,4),lost_x(9,5),lost_x(9,5),lost_x(9,5),frame(9,5),lost_x(9,5)]
        signatures=[np.zeros((48,64),np.float32)]*len(frames)
        rows=solve_shots(a,[a.analyze(f) for f in frames],signatures)
        self.assertEqual(rows[1]['reason'],'filled_x')
        for i,(dx,dy) in ((1,(4,2)),(2,(6,3))):
            self.assertAlmostEqual(rows[i]['dx'],-dx,delta=.3)
            self.assertAlmostEqual(rows[i]['dy'],-dy,delta=.3)  # Measured, not interpolated.
        self.assertFalse(any(rows[i]['valid'] for i in (4,5,6)))  # Gap too long.
        self.assertEqual(rows[8]['reason'],'held_x')  # Last frame: holds the frame before.

    def test_fill_gaps_holds_at_shot_edges_only(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=14,side_policy='available',shot_size=True,fill_gaps=1))
        lost=lambda dx: (lambda im: (im.__setitem__((slice(None),slice(0,75)),.015),im.__setitem__((slice(None),slice(250,None)),.015),im)[2])(frame(dx))
        frames=[frame(1),frame(2),lost(9),frame(4),lost(9),lost(9)]
        sig=[np.full((48,64),v,np.float32) for v in (0,0,0,.5,.5,.5)]
        rows=solve_shots(a,[a.analyze(f) for f in frames],sig)
        self.assertEqual(rows[2]['reason'],'held_x')  # Last frame of shot 0.
        self.assertAlmostEqual(rows[2]['dx'],-2,delta=.3)
        self.assertFalse(rows[4]['valid'] or rows[5]['valid'])  # Two frames exceed fill_gaps=1.

    def test_fill_gaps_never_crosses_a_cut(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=14,side_policy='available',shot_size=True,fill_gaps=3))
        lost=frame(3); lost[:,:75]=.015; lost[:,250:]=.015
        rows=solve_shots(a,[a.analyze(f) for f in (frame(1),lost,frame(5))],[np.full((48,64),v,np.float32) for v in (0,0,.5)])
        # Last frame of its shot: held from frame 0, never interpolated toward the next shot.
        self.assertEqual(rows[1]['reason'],'held_x')
        self.assertAlmostEqual(rows[1]['dx'],-1,delta=.3)

    def test_one_odd_frame_is_not_a_cut(self):
        sig=lambda *v: [np.full((48,64),x,np.float32) for x in v]
        self.assertEqual(find_shots(sig(0,0,1,0,0),.1),[0,0,0,0,0])  # flash or black frame
        self.assertEqual(find_shots(sig(0,0,1,1,1),.1),[0,0,1,1,1])  # real cut

    def test_wide_search_finds_a_slip_beyond_radius(self):
        base=dict(gate=(40,35,280,205),radius=6,side_policy='available',max_shift=30)
        self.assertFalse(Analyzer(frame(),Config(**base)).analyze(frame(12,0))['valid'])
        r=Analyzer(frame(),Config(wide_radius=20,**base)).analyze(frame(12,0))
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-12,delta=.3)

    def test_wide_search_accepts_one_edge_only_when_the_other_is_off_scan(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=6,refine=4,side_policy='available',max_shift=60,wide_radius=50))
        r=a.analyze(frame(45,0))  # right edge at 325, past the 320 px scan
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-45,delta=.3)
        self.assertEqual(r['edges']['right']['reason'],'off_scan')

    def test_scratch_beside_an_edge_is_outvoted_by_continuity_even_for_most_of_a_shot(self):
        def scratched(dx):
            image=frame(dx); x=int(round(40+dx))+5; image[:,x-3:x]=.015; image[:,x:x+2]=.98
            return image
        a=Analyzer(frame(),Config((40,35,280,205),radius=12,side_policy='available',max_disagreement=2,shot_size=True))
        # Three clean frames (the smallest group of sizes that counts), then six scratched ones.
        frames=[frame(0),frame(1),frame(0)]+[scratched(d) for d in (2,1,0,-1,1,2)]
        rows=solve_shots(a,[a.analyze(f) for f in frames],[np.zeros((48,64),np.float32)]*len(frames))
        self.assertAlmostEqual(rows[3]['gate_size']['x'],240,delta=.3)  # not the scratched width
        for r,d in zip(rows,(0,1,0,2,1,0,-1,1,2)):
            self.assertTrue(r['valid'],r['reason'])
            self.assertAlmostEqual(r['dx'],-d,delta=.3)
        self.assertEqual(rows[4]['reason'],'one_side_right')

    def test_soft_edge_measures_blurred_gate_through_exposure_change(self):
        def soft(dx=0.,dy=0.,gain=1.):
            h,w=240,320
            y,x=np.mgrid[:h,:w].astype(np.float32)
            gate=np.minimum.reduce([x-40-dx,280+dx-x,y-35-dy,205+dy-y])
            alpha=1/(1+np.exp(-gate/3))  # a blur about 15 px wide
            rng=np.random.default_rng(abs(int(dx*10+dy)))
            # Picture texture moves with the film, as the gate does.
            return (alpha*gain*(.5+.05*np.sin((x-dx)/7))+.04*(1-alpha)+rng.normal(0,.01,(h,w))).astype(np.float32)
        cfg=dict(gate=(40,35,280,205),radius=14,side_policy='available',max_spread=2)
        a=Analyzer(soft(),Config(soft_edge=10,**cfg))
        for dx,dy,gain in ((3.5,-2.25,1),(-4,3,.4),(2,2,1.6)):
            r=a.analyze(soft(dx,dy,gain))
            self.assertTrue(r['valid'],r['reason'])
            self.assertAlmostEqual(r['dx'],-dx,delta=.25)
            self.assertAlmostEqual(r['dy'],-dy,delta=.25)

    def test_partial_corrects_the_readable_axis_only(self):
        dark=frame(3,-4); dark[:,:75]=.015; dark[:,250:]=.015  # left and right edges unreadable
        cfg=dict(gate=(40,35,280,205),radius=14,side_policy='available')
        self.assertFalse(Analyzer(frame(),Config(**cfg)).analyze(dark)['valid'])
        r=Analyzer(frame(),Config(partial=True,**cfg)).analyze(dark)
        self.assertTrue(r['valid'])
        self.assertEqual(r['reason'],'partial_x')
        self.assertEqual(r['dx'],0.)
        self.assertAlmostEqual(r['dy'],4,delta=.3)

    def test_coverage_lets_the_visible_part_of_a_dark_edge_count(self):
        def half_dark(dx):
            image=frame(dx); image[120:,:int(40+dx)+30]=.02  # dark picture over the lower left edge
            return image
        cfg=dict(gate=(40,35,280,205),radius=12,side_policy='available',min_support=.65)
        self.assertFalse(Analyzer(frame(),Config(**cfg)).analyze(half_dark(3))['edges']['left']['valid'])
        r=Analyzer(frame(),Config(coverage=.3,**cfg)).analyze(half_dark(3))
        self.assertTrue(r['edges']['left']['valid'],r['edges']['left'])
        self.assertAlmostEqual(r['dx'],-3,delta=.3)
        gone=frame(3); gone[:,:75]=.02  # the whole left edge dark: still refused
        self.assertFalse(Analyzer(frame(),Config(coverage=.3,**cfg)).analyze(gone)['edges']['left']['valid'])

    def test_template_matching_on_soft_edges_beats_halfway_crossing(self):
        def soft(dx=0.,dy=0.,gain=1.,seed=0):
            h,w=240,320
            y,x=np.mgrid[:h,:w].astype(np.float32)
            gate=np.minimum.reduce([x-40-dx,280+dx-x,y-35-dy,205+dy-y])
            alpha=1/(1+np.exp(-gate/4))
            rng=np.random.default_rng(seed)
            return (alpha*gain*(.5+.05*np.sin((x-dx)/7))+.04*(1-alpha)+rng.normal(0,.03,(h,w))).astype(np.float32)
        base=dict(gate=(40,35,280,205),radius=12,side_policy='available',max_spread=3,min_support=.5)
        err={}
        for name,extra in (('soft',dict(soft_edge=12)),('template',dict(template=12,refine=4))):
            a=Analyzer(soft(),Config(**base,**extra)); e=[]
            for k,(dx,dy,gain) in enumerate(((2.3,-1.7,1),(-3.6,2.2,.5),(1.1,3.4,1.5),(0,0,.7))):
                r=a.analyze(soft(dx,dy,gain,seed=k+1)); self.assertTrue(r['valid'],(name,r['reason']))
                e.append(max(abs(r['dx']+dx),abs(r['dy']+dy)))
            err[name]=max(e)
        self.assertLess(err['template'],.25)
        self.assertLessEqual(err['template'],err['soft'])

    def test_cli_parallel_jobs_give_identical_results(self):
        import json,subprocess,tempfile
        with tempfile.TemporaryDirectory() as d:
            d=Path(d)
            for i,(dx,dy) in enumerate([(0,0),(2,-1),(-3,2),(1,1),(4,-2),(0,3)]):
                cv2.imwrite(str(d/f'f.{i:04d}.png'),(frame(dx,dy,scene=i)*65535).astype(np.uint16))
            (d/'c.json').write_text(json.dumps({'gate':[40,35,280,205],'radius':12,'side_policy':'available','shot_size':True}))
            script=str(Path(__file__).resolve().parents[1]/'gatelock.py')
            out={}
            for jobs in (1,3):
                subprocess.run([sys.executable,script,'--input',str(d/'f.*.png'),'--config',str(d/'c.json'),
                                '--output',str(d/f'o{jobs}'),'--jobs',str(jobs)],check=True,capture_output=True)
                out[jobs]=json.loads((d/f'o{jobs}'/'analysis.json').read_text())['frames']
            self.assertEqual(out[1],out[3])
            self.assertAlmostEqual(out[1][4]['dx'],-4,delta=.3)

    def test_perforations_give_vertical_position_when_both_vertical_edges_are_dark(self):
        def strip(dx,dy,dark=False):
            image=frame(dx,dy)
            h=image.shape[0]
            # Perforations every 40 px in a column outside the gate, moving with the film.
            y=np.arange(h)
            holes=np.clip(1.5*np.sin(2*np.pi*(y-dy)/40),0,1).astype(np.float32)  # soft, like a scan
            image[:,300:312]=.02+.8*holes[:,None]
            if dark:
                image[:60,:]=.015; image[180:,:]=.015  # top and bottom edges unreadable
            return image
        cfg=dict(gate=(40,35,280,205),radius=12,side_policy='available',perforations=(300,0,312,240),perf_pitch=40)
        a=Analyzer(strip(0,0),Config(**cfg))
        r=a.analyze(strip(2,7.5,dark=True))
        self.assertTrue(r['valid'],r['reason'])
        self.assertEqual(r['reason'],'perf_y')
        self.assertAlmostEqual(r['dy'],-7.5,delta=.3)
        self.assertAlmostEqual(r['dx'],-2,delta=.3)
        self.assertEqual(a.analyze(strip(2,7.5))['reason'],'ok')  # edges readable: perforations unused

    def test_lazy_dpx_gives_identical_analysis(self):
        import struct,tempfile
        from gatelock import read_dpx, LazyDPX
        def write(p,image,bits):
            h,w=image.shape
            head=bytearray(2048); head[:4]=b'SDPX'; head[4:8]=struct.pack('>I',2048)
            head[768:780]=struct.pack('>HHII',0,1,w,h); head[800]=50; head[803]=bits
            head[804:808]=struct.pack('>HH',1 if bits==10 else 0,0)
            v=np.clip(image,0,1)
            if bits==16:
                rgb=np.dstack([v*65535,v*60000,v*50000]).astype('>u2'); p.write_bytes(bytes(head)+rgb.tobytes())
            else:
                r,g,b=[(v*k).astype(np.uint32) for k in (1023,980,900)]
                p.write_bytes(bytes(head)+((r<<22)|(g<<12)|(b<<2)).astype('>u4').tobytes())
        cfg=Config((40,35,280,205),radius=12,side_policy='available',refine=4,template=8,
                   perforations=(300,0,312,240),perf_pitch=40)
        with tempfile.TemporaryDirectory() as d:
            for bits in (16,10):
                ref=Path(d)/f'ref{bits}.dpx'; write(ref,frame(),bits)
                a=Analyzer(read_dpx(ref),cfg)
                for i,(dx,dy) in enumerate([(2.5,-1.25),(-6,3)]):
                    p=Path(d)/f'f{bits}_{i}.dpx'; write(p,frame(dx,dy,scene=i),bits)
                    full=a.analyze(read_dpx(p)); s_full=a.signature(read_dpx(p))
                    lazy=a.analyze(LazyDPX(p)); s_lazy=a.signature(LazyDPX(p))
                    self.assertEqual(full,lazy)
                    np.testing.assert_array_equal(s_full,s_lazy)
                    self.assertAlmostEqual(lazy['dx'],-dx,delta=.3)

    def test_exact_render_shift_matches_whole_pixel_moves_and_measures_fractional_ones(self):
        import render
        rng=np.random.default_rng(2)
        image=cv2.GaussianBlur(rng.random((120,160,3)).astype(np.float32),(0,0),1.2)
        moved=render.shift_exact(image,3,-2)
        expected=np.zeros_like(image); expected[:-2,3:]=image[2:,:-3]
        np.testing.assert_allclose(moved[10:-10,10:-10],expected[10:-10,10:-10],atol=1e-5)
        self.assertEqual(float(np.abs(moved[:,:3]).max()),0.)  # uncovered area is black
        # A smooth analytic picture, shifted by a fraction, against the same formula evaluated
        # at the shifted position.
        y,x=np.mgrid[:120,:160].astype(np.float64)
        f=lambda x,y: .5+.2*np.sin(x/5.3)*np.cos(y/7.1)+.1*np.exp(-((x-80)**2+(y-60)**2)/300)
        frac=render.shift_exact(f(x,y).astype(np.float32),2.4,-1.3)
        np.testing.assert_allclose(frac[20:-20,20:-20],f(x-2.4,y+1.3)[20:-20,20:-20],atol=2e-3)

    def test_sinc_render_shift_is_accurate_and_aligned(self):
        import render
        y,x=np.mgrid[:200,:260].astype(np.float64)
        f=lambda x,y: .5+.2*np.sin(x/3.1)*np.cos(y/4.3)+.1*np.sin((x+2*y)/2.2)
        img=f(x,y).astype(np.float32)
        for dx,dy in ((2.37,-1.81),(-3.5,.5)):
            out=render.shift_sinc(img,dx,dy)
            np.testing.assert_allclose(out[40:-40,40:-40],f(x-dx,y-dy)[40:-40,40:-40],atol=1e-4)
        self.assertEqual(float(np.abs(render.shift_sinc(img,2.4,0)[:,:2]).max()),0.)

    def test_translation_and_independent_scene_motion(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=12))
        errors=[]
        for i,(dx,dy) in enumerate([(0,0),(3,-4),(-7,6),(2.25,-3.5),(8.5,7.25)]):
            r=a.analyze(frame(dx,dy,scene=i*9))
            self.assertTrue(r['valid'],r)
            errors.append(max(abs(r['dx']+dx),abs(r['dy']+dy)))
        self.assertLess(max(errors),.3)
        print('maximum synthetic translation error (pixels):', max(errors))

    def test_bright_gate_and_uint16(self):
        a=Analyzer((frame(bright=True)*65535).astype(np.uint16),Config((40,35,280,205),polarity='bright'))
        r=a.analyze((frame(3,-2,bright=True)*65535).astype(np.uint16))
        self.assertTrue(r['valid'])
        self.assertAlmostEqual(r['dx'],-3,delta=.2)
        self.assertAlmostEqual(r['dy'],2,delta=.2)

    def test_missing_gate_bypasses(self):
        a=Analyzer(frame(),Config((40,35,280,205)))
        for image in [np.ones((240,320),np.float32)*.5,frame(3,2,missing=('left',))]:
            r=a.analyze(image)
            self.assertFalse(r['valid'])
            self.assertEqual((r['dx'],r['dy']),(0,0))

    def test_excluded_side_still_constrains_axes(self):
        c=Config((40,35,280,205),sides=('right','top','bottom'))
        a=Analyzer(frame(missing=('left',)),c)
        r=a.analyze(frame(4,-3,missing=('left',)))
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-4,delta=.2)

    def test_unsafe_shift_bypasses(self):
        a=Analyzer(frame(),Config((40,35,280,205),radius=12,max_shift=4))
        r=a.analyze(frame(7,0))
        self.assertFalse(r['valid'])
        self.assertEqual(r['reason'],'unsafe_offset')
        self.assertEqual(r['dx'],0)

    def test_opposing_edges_disagree_bypasses(self):
        a=Analyzer(frame(),Config((40,35,280,205)))
        image=frame(5,0)
        image[:,160:]=frame(-4,0)[:,160:]
        r=a.analyze(image)
        self.assertFalse(r['valid'])
        self.assertIn('disagree',r['reason'])

    def test_single_axis_requires_explicit_choice(self):
        with self.assertRaises(ValueError): Analyzer(frame(),Config((40,35,280,205),sides=('left',)))
        a=Analyzer(frame(),Config((40,35,280,205),sides=('left',),axes='x'))
        r=a.analyze(frame(3,4))
        self.assertTrue(r['valid'])
        self.assertEqual(r['dy'],0)

    def test_exclusion_rectangles(self):
        a=Analyzer(frame(),Config((40,35,280,205),exclusions=((20,80,60,120),)))
        damaged=frame(3,2)
        damaged[80:120,20:60]=.8
        r=a.analyze(damaged)
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-3,delta=.2)

    def test_invalid_reference_and_dimensions(self):
        with self.assertRaises(ValueError): Analyzer(np.zeros((240,320),np.float32),Config((40,35,280,205)))
        a=Analyzer(frame(),Config((40,35,280,205)))
        with self.assertRaises(ValueError): a.analyze(frame()[:100])

    def test_partial_crop_with_only_top_and_left(self):
        c=Config((40,35,280,205),sides=('left','top'))
        a=Analyzer(frame(),c)
        r=a.analyze(frame(-3,5,scene=90))
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],3,delta=.2)
        self.assertAlmostEqual(r['dy'],-5,delta=.2)

    def test_grain_and_partial_dirt(self):
        a=Analyzer(frame(),Config((40,35,280,205)))
        rng=np.random.default_rng(42)
        image=frame(3,-2)+rng.normal(0,.01,(240,320)).astype(np.float32)
        image[70:85,25:60]=.7
        r=a.analyze(image)
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],-3,delta=.3)
        self.assertAlmostEqual(r['dy'],2,delta=.3)

    def test_exposure_change_without_motion(self):
        a=Analyzer(frame(),Config((40,35,280,205)))
        r=a.analyze(frame(scene=42)*.6+.1)
        self.assertTrue(r['valid'],r)
        self.assertAlmostEqual(r['dx'],0,delta=.2)
        self.assertAlmostEqual(r['dy'],0,delta=.2)

    def test_nonfinite_source_rejected(self):
        a=Analyzer(frame(),Config((40,35,280,205)))
        image=frame();image[10,10]=np.nan
        with self.assertRaises(ValueError): a.analyze(image)

    def test_export_coordinate_conventions(self):
        data={'width':320,'height':240,'frames':[{'frame':1001,'dx':-4,'dy':3}]}
        self.assertIn('x1001 -3',export_nuke_transform(data))
        self.assertIn('filter Lanczos6',export_nuke_transform(data))
        self.assertIn('dx {{curve x1001 -4}}',export_nuke(data))
        self.assertIn('dy {{curve x1001 3}}',export_nuke(data))  # the group keeps image coordinates
        self.assertIn('translate {{floor(parent.dx)} {-floor(parent.dy)}}',export_nuke(data))
        self.assertIn('0.4875',export_fusion(data))
        self.assertIn('[0]',export_fusion(data))
        self.assertNotIn('[1001]',export_fusion(data))
        self.assertIn('[86400]',export_fusion(data,86400))

    def test_nuke_group_taps_shift_like_render(self):
        # Evaluate the group's horizontal Matrix expressions as Nuke would (normalized, output(x)
        # = sum of tap j times input(x+j-lobes), verified against render.py in Nuke 17.1) and
        # compare with an ideal shift of a band-limited signal.
        import math,re
        from render import shift_sinc
        data={'width':320,'height':240,'frames':[{'frame':1,'dx':0.,'dy':0.}]}
        text=export_nuke(data,lobes=8)
        row=text[text.index('name horizontal')-20000:text.index('name horizontal')]
        row=row[row.rindex('matrix {'):]
        exprs=re.findall(r'\{(sin\(pi\*[^{}]*)\}',row)+['0']
        self.assertEqual(len(exprs),17)
        x=np.arange(200); signal=np.sin(x/3.1)+.5*np.cos(x/1.7)
        for dx in (.25,.5,.83,-1.4):
            frac=dx-math.floor(dx)
            w=np.array([eval(e.replace('parent.dx-floor(parent.dx)',repr(frac)),{'sin':math.sin,'pi':math.pi}) for e in exprs])
            w/=w.sum(); moved=np.array([sum(w[j]*signal[i+j-8] for j in range(17)) for i in range(20,180)])
            ideal=shift_sinc(signal[None,:].astype(np.float32),frac,0,8)[0,20:180]
            self.assertLess(np.abs(moved-ideal).max(),1e-3,dx)

    def test_ofx_sidecar_and_probe_follow_the_gate(self):
        # The OFX plugin recognises frames by these probe values, so they must move with the gate
        # and be written for every frame, with the correction and the source frame number.
        import tempfile,json
        with tempfile.TemporaryDirectory() as d:
            d=Path(d); shifts=[(0,0),(2.5,-1.25),(-3,2),(1,1)]
            for i,(dx,dy) in enumerate(shifts):
                cv2.imwrite(str(d/f'scan_{86400+i}.png'),(frame(dx,dy)*65535).astype(np.uint16))
            (d/'c.json').write_text(json.dumps({'gate':[40,35,280,205],'radius':12,'side_policy':'available'}))
            subprocess.run([sys.executable,str(Path(__file__).resolve().parents[1]/'gatelock.py'),'--input',str(d/'scan_*.png'),
                            '--config',str(d/'c.json'),'--output',str(d/'out'),'--no-hash'],check=True,capture_output=True)
            lines=(d/'out'/'GateLock.ofx.txt').read_text().splitlines()
        self.assertEqual(lines[0],'gatelock-ofx 2')
        self.assertTrue(all(len(r) == 9+(8*8+128)*3 for r in [l.split() for l in lines if l[:1].isdigit()]))
        rows=[l.split() for l in lines if l[:1].isdigit()]
        self.assertEqual(len(rows),4)
        self.assertEqual([r[1] for r in rows],['86400','86401','86402','86403'])
        left=np.array([float(r[5]) for r in rows]); top=np.array([float(r[7]) for r in rows])
        # The probe only recognises frames: on this hard-edged fixture it follows the gate to within
        # half a pixel, and different gate positions give clearly different values.
        np.testing.assert_allclose(left-left[0],[dx for dx,_ in shifts],atol=.5)
        np.testing.assert_allclose(top-top[0],[dy for _,dy in shifts],atol=.5)
        self.assertGreater(min(abs(a-b)+abs(c-e) for i,(a,c) in enumerate(zip(left,top)) for j,(b,e) in enumerate(zip(left,top)) if i<j),.5)
        self.assertAlmostEqual(float(rows[1][2]),-2.5,delta=.3)  # dx is the correction

if __name__=='__main__': unittest.main()
