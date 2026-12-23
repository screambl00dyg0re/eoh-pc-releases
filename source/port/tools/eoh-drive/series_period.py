# SPDX-License-Identifier: GPL-2.0-or-later
# series_period.py PATH x0 y0 x1 y1: repeat period of a looping animation in a region of a
# SPARTAN_FRAME_SERIES recording (PATH without .gray/.txt), resampled to a 60 Hz grid; also how
# many distinct updates per second the region shows.
import sys, numpy as np
W,H=480,270
name=sys.argv[1]; x0,y0,x1,y1=[int(v) for v in sys.argv[2:6]]
a=np.fromfile(name+'.gray',np.uint8)
t=np.loadtxt(name+'.txt')[:,1]
n=min(len(a)//(W*H),len(t)); a=a[:n*W*H].reshape(n,H,W)[:,y0:y1,x0:x1].astype(float); t=t[:n]
d=np.abs(np.diff(a,axis=0)).mean(axis=(1,2))
updates=(d>0.05).sum()/((t[-1]-t[0])/1000)
grid=np.arange(t[0],t[-1],1000/60)
idx=np.searchsorted(t,grid,side='right')-1
s=a[idx].reshape(len(idx),-1); s=s-s.mean(axis=0)
den=(s*s).sum()
if den==0: print(f'{name}: region still'); sys.exit()
m=len(s)
ac=np.array([(s[:-k]*s[k:]).sum()/den for k in range(1,m//2)])
k0=np.argmax(ac<0) if (ac<0).any() else 0
k=k0+np.argmax(ac[k0:])+1
print(f'{name} {x0},{y0}-{x1},{y1}: repeats every {k/60*1000:.0f} ms (corr {ac[k-1]:.2f}), {updates:.0f} updates/s, {n} frames over {(t[-1]-t[0])/1000:.1f} s')
