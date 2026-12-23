# SPDX-License-Identifier: GPL-2.0-or-later
# series_motion.py PATH [x0 y0 x1 y1] [thr]: frame-to-frame change in a region of a
# SPARTAN_FRAME_SERIES recording (PATH without .gray/.txt; 480x270 grey, ms per frame); prints
# bursts of change: start, length (ms) and how many frames changed (updates).
import sys, numpy as np
W,H=480,270
name=sys.argv[1]
box=[int(v) for v in sys.argv[2:6]] if len(sys.argv)>5 else [0,0,480,270]
thr=float(sys.argv[6]) if len(sys.argv)>6 else 0.5
a=np.fromfile(name+'.gray',np.uint8)
t=np.loadtxt(name+'.txt')[:,1]
n=min(len(a)//(W*H),len(t)); a=a[:n*W*H].reshape(n,H,W).astype(np.int16); t=t[:n]
x0,y0,x1,y1=box
d=np.abs(np.diff(a[:,y0:y1,x0:x1],axis=0)).mean(axis=(1,2))
mv=d>thr
fps=(n-1)/((t[-1]-t[0])/1000)
bursts=[]; i=0
while i<len(d):
    if mv[i]:
        last=i; j=i
        while j<len(d) and t[j]-t[last]<=70:
            if mv[j]: last=j
            j+=1
        bursts.append((i,last)); i=last+1
    else: i+=1
print(f'{name}: {n} frames at {fps:.1f}/s, {len(bursts)} bursts')
for s,e in bursts:
    print(f'  start {t[s]/1000:6.2f}s  length {t[e+1]-t[s]:6.0f} ms  changed frames {int(mv[s:e+1].sum())}  peak {d[s:e+1].max():.1f}')
