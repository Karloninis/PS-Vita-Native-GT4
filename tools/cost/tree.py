#!/usr/bin/env python3
import sys,collections
C={}
for l in open(sys.argv[1]):
    p=l.split(); a=int(p[0],16); C[a]=(float(p[1]),float(p[2]),float(p[3]),[(int(x.split(':')[0],16),float(x.split(':')[1])) for x in p[4:]])
kids=collections.defaultdict(list)
for a,(w,o,n,fr) in C.items():
    for f,c in fr: kids[f].append((c,a))
tot=sum(c[1] for c in C.values()); print('all functions together: %.0f K cycles per frame'%(tot/1000))
least=tot*0.004
def show(a,c,d,seen):
    w,o,n,_=C[a]
    print('%s%08X %7.1f K (own %.1f K, %.2f calls)'%('  '*d,a,c/1000,o/1000,n))
    if a in seen or d>14: return
    for k,b in sorted(kids[a],reverse=True):
        if k>=least and b!=a: show(b,k,d+1,seen|{a})
roots=[int(x,16) for x in sys.argv[2:]]
if not roots:
    for k,b in sorted(kids[0],reverse=True):
        if k>=tot*0.001: print('%08X %7.1f K  own %.1f K  %.2f calls'%(b,k/1000,C[b][1]/1000,C[b][2]))
for r in roots: show(r,C[r][0],0,frozenset())
