"""Opt-in short-strip perforation measurements. No picture or temporal tracking.

An operator supplies complete reference-hole rectangles. Matching proposes a
location; four independently measured edges, fixed hole dimensions and agreement
between at least two non-overlapping holes are required before an axis can vote.
"""
from itertools import combinations
import cv2
import numpy as np

SIDES=('left','top','right','bottom')

def subpixel(v,k):
    if not 0<k<len(v)-1:return float(k)
    a,b,c=map(float,v[k-1:k+2]);den=a-2*b+c
    return k+float(np.clip(.5*(a-c)/den,-.5,.5)) if abs(den)>1e-10 else float(k)

def highpass(image):
    image=np.asarray(image,np.float32)
    return cv2.GaussianBlur(image,(0,0),1)-cv2.GaussianBlur(image,(0,0),8)

def edge(image,rect,side,scale,min_contrast,radius=12,polarity='dark'):
    l,t,r,b=rect;vertical=side in ('left','right');center=dict(zip(SIDES,rect))[side]
    start,end=(t,b) if vertical else (l,r);scan=np.arange(int(np.ceil(start+.25*(end-start))),int(end-.25*(end-start))+1)
    scan=scan[::max(1,len(scan)//48)]
    lo=int(round(center))-radius;hi=int(round(center))+radius+1;h,w=image.shape[:2]
    if lo<0 or hi>(w if vertical else h) or min(scan)<0 or max(scan)>=(h if vertical else w):return dict(valid=False,reason='edge_off_scan')
    # LazyGray's integer-array access is a contiguous slice, so index the
    # requested scan lines only after reading the small rectangular region.
    region=image[int(scan[0]):int(scan[-1])+1,lo:hi] if vertical else image[lo:hi,int(scan[0]):int(scan[-1])+1].T
    strip=np.asarray(region,np.float32)[scan-scan[0]]/scale
    strip=cv2.GaussianBlur(strip,(5,1),1);d=(strip[:,4:]-strip[:,:-4])*(1 if side in ('left','top') else -1)*(-1 if polarity=='bright' else 1)
    positions=[];lines=[]
    for line,v in zip(scan,d):
        k=int(np.argmax(v))
        if 0<k<len(v)-1 and v[k]>=min_contrast:positions.append(lo+2+subpixel(v,k));lines.append(int(line))
    if len(positions)<max(16,int(np.ceil(.65*len(scan)))):return dict(valid=False,reason='edge_support',support=len(positions)/len(scan))
    p=np.asarray(positions);median=float(np.median(p));mad=float(np.median(np.abs(p-median)))
    if mad>2:return dict(valid=False,reason='edge_scatter',scatter=mad)
    slope=float(np.polyfit(lines,p,1)[0]) if len(set(lines))>1 else 0.
    return dict(valid=True,position=median,scatter=mad,support=len(p)/len(scan),slope=slope)

def measure_edges(image,rect,scale,min_contrast,polarity='dark'):
    edges={s:edge(image,rect,s,scale,min_contrast,polarity=polarity) for s in SIDES}
    if not all(v['valid'] for v in edges.values()):return dict(valid=False,reason='incomplete_hole',edges=edges)
    box=[edges[s]['position'] for s in SIDES]
    return dict(valid=True,edges=edges,box=box,size=[box[2]-box[0],box[3]-box[1]])

class HoleTracker:
    def __init__(self,reference,rects,search,scale,min_contrast=.04,tolerance=2.,exclusions=(),polarity='dark'):
        self.scale=scale;self.search=tuple(search);self.tolerance=tolerance;self.contrast=min_contrast;self.holes=[];self.exclusions=exclusions;self.polarity=polarity
        for rect in rects:
            measured=measure_edges(reference,rect,scale,min_contrast,polarity)
            if not measured['valid']:raise ValueError('Reference perforation has unreliable edges: '+measured['reason'])
            if min(measured['size'])<32:raise ValueError('Measured reference hole is too small for independent edge support')
            l,t,r,b=measured['box'];crop=(int(np.floor(l))-12,int(np.floor(t))-12,int(np.ceil(r))+13,int(np.ceil(b))+13);x0,y0,x1,y1=crop
            if x0<0 or y0<0 or x1>reference.shape[1] or y1>reference.shape[0]:raise ValueError('Reference perforation needs its complete outside margin')
            patch=highpass(reference[y0:y1,x0:x1]/scale)
            self.holes.append(dict(reference=measured,crop=crop,template=patch))

    def measure(self,image,max_shift):
        rx,ry=self.search;h,w=image.shape[:2];holes=[]
        for number,hole in enumerate(self.holes):
            x0,y0,x1,y1=hole['crop'];left=max(0,x0-rx);top=max(0,y0-ry);right=min(w,x1+rx);bottom=min(h,y1+ry)
            search=highpass(image[top:bottom,left:right]/self.scale);template=hole['template']
            if any(a<b for a,b in zip(search.shape,template.shape)):
                holes.append(dict(index=number,valid=False,reason='search_off_scan'));continue
            scores=cv2.matchTemplate(search,template,cv2.TM_CCOEFF_NORMED);_,peak,_,(x,y)=cv2.minMaxLoc(scores)
            if not np.isfinite(peak) or peak<.6 or x==0 or y==0 or x==scores.shape[1]-1 or y==scores.shape[0]-1:
                holes.append(dict(index=number,valid=False,reason='weak_or_search_limit',score=float(peak)));continue
            other=scores.copy();mx=max(8,template.shape[1]//3);my=max(8,template.shape[0]//3);other[max(0,y-my):y+my+1,max(0,x-mx):x+mx+1]=-1
            second=float(np.max(other));dx=left+x-x0;dy=top+y-y0
            if peak-second<.08:
                holes.append(dict(index=number,valid=False,reason='ambiguous_hole',score=float(peak),second=second));continue
            box=hole['reference']['box'];pred=[box[0]+dx,box[1]+dy,box[2]+dx,box[3]+dy];found=measure_edges(image,pred,self.scale,self.contrast,self.polarity)
            boxes = [pred] + ([found['box']] if found['valid'] else [])
            if any(box[0]<e[2] and box[2]>e[0] and box[1]<e[3] and box[3]>e[1] for box in boxes for e in self.exclusions):
                holes.append(dict(index=number,valid=False,reason='excluded_hole'));continue
            if not found['valid']:
                holes.append(dict(index=number,valid=False,reason=found['reason'],score=float(peak)));continue
            if max(abs(a-b) for a,b in zip(found['size'],hole['reference']['size']))>self.tolerance:
                holes.append(dict(index=number,valid=False,reason='hole_size_changed',size=found['size'],reference_size=hole['reference']['size'],score=float(peak)));continue
            shift=[(found['box'][j]+found['box'][j+2]-box[j]-box[j+2])/2 for j in range(2)]
            if max(abs(v) for v in shift)>max_shift:
                holes.append(dict(index=number,valid=False,reason='unsafe_hole_shift',translation=shift));continue
            holes.append(dict(index=number,valid=True,translation=shift,edges=found['edges'],box=found['box'],size=found['size'],score=float(peak)))
        axes={}
        measured=[q for q in holes if q['valid']]
        overlapping=any(a['box'][0]<b['box'][2] and a['box'][2]>b['box'][0] and a['box'][1]<b['box'][3] and a['box'][3]>b['box'][1] for a,b in combinations(measured,2))
        for j,axis in enumerate('xy'):
            valid=[hole for hole in holes if hole['valid']]
            if overlapping:axes[axis]=dict(valid=False,reason='overlapping_hole_matches');continue
            if len(valid)<2:axes[axis]=dict(valid=False,reason='no_agreeing_holes');continue
            # An isolated but otherwise valid contradictory hole is evidence
            # against translation, not something to discard with a majority vote.
            used={q['index']:q for q in valid};values=[q['translation'][j] for q in valid]
            if max(values)-min(values)>self.tolerance:axes[axis]=dict(valid=False,reason='ambiguous_hole_translations');continue
            axes[axis]=dict(valid=True,shift=float(np.median(values)),holes=sorted(used),spread=max(values)-min(values))
        return dict(axes=axes,holes=holes)
