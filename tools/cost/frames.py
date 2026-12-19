#!/usr/bin/env python3
import sys,subprocess,bisect,re
import numpy as np
elf,name=sys.argv[1],sys.argv[2]; MHZ=500.
if len(sys.argv)<4:
    rows=[[float(x) for x in l.split()] for l in open('/tmp/fr/%s.txt'%name) if l.strip()]
    a=np.array([r for r in rows if len(r)==9]); g=int(np.argmax([(a[:,k+1]>0).sum()*0+ (k==GAME) for k in range(8)])) if 0 else None
    import os; tot=a[int(os.environ.get("SKIP","5")):,1:]/MHZ
    for c in range(8):
        if tot[:,c].max()>0.5: print('thread %d: mean %.2f, median %.1f ms, 90%% %.1f, 99%% %.1f, worst %.1f'%(c,tot[:,c].mean(),np.median(tot[:,c]),*np.percentile(tot[:,c],[90,99,100])))
    sys.exit()
d=np.fromfile('/tmp/fr/%s.%s.bin'%(name,sys.argv[3]),np.uint32).reshape(-1,3); n=int(sys.argv[4]) if len(sys.argv)>4 else 25
syms=[]
for l in subprocess.run(['arm-linux-gnueabihf-nm','-C','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwWvV' and not p[2].startswith('$'): syms.append((int(p[0],16)&~1,p[2]))
syms=sorted(set(syms)); addr=[s[0] for s in syms]; by={}
for k,i,c in d:
    a=0x10000+int(k)*32+16; j=bisect.bisect_right(addr,a)-1
    e=by.setdefault(syms[j][1] if j>=0 and k else '(library)',[0,0]); e[0]+=int(i); e[1]+=int(c)
def short(s): return "(library)" if s=="(library)" else re.sub(r'\((?!anonymous).*','()',s.replace('(anonymous namespace)::','~').replace('ps2::','').replace('operator()','call'))[:80]
t=sum(e[1] for e in by.values()); print('frame %s: %.1f ms, %.2f M instructions'%(sys.argv[3],t/10000/MHZ,sum(e[0] for e in by.values())/1e6))
for s,e in sorted(by.items(),key=lambda x:-x[1][1])[:n]: print('%7.2f ms %5.1f%% %8.1f K instr  %s'%(e[1]/10000/MHZ,100*e[1]/t,e[0]/1e3,short(s)))
