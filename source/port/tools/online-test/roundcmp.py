import sys
# roundcmp.py RUN [A B ...]: compare prints.txt of every copy after the first with the first's (default A and B),
# round by round (a round starts when the frame number drops).
run=sys.argv[1]; copies=sys.argv[2:] or ['A','B']
def load(c):
    rounds=[{}]; last=-1
    for line in open(run+'/'+c+'/prints.txt',errors='replace'):
        p=line.split()
        if len(p)<4 or not p[0].lstrip('-').isdigit(): continue
        f=int(p[0])
        if f<last-60: rounds.append({})   # a rewind goes back a few frames; short 30 FPS fights end before frame 1000
        last=f; rounds[-1][f]=p
    return [r for r in rounds if r]
ca=copies[0]; A=load(ca)
for cb in copies[1:]:
    B=load(cb); pair='' if len(copies)==2 else ' '+ca+'/'+cb
    for i in range(min(len(A),len(B))):
        a,b=A[i],B[i]; common=sorted(set(a)&set(b)); first={}
        for f in common:
            for name,col in (('mt index',1),('mt state',2),('fighters',3)):
                if a[f][col]!=b[f][col] and name not in first: first[name]=f
        print(run+pair,'round',i+1,'frames',ca,min(a),'-',max(a),cb,min(b),'-',max(b),'common',len(common),
              'first differences',first or 'none')
