#!/usr/bin/env python3
import numpy as np,subprocess,bisect,re,sys
elf,name,a0,a1=sys.argv[1:5]; N=int(sys.argv[5]) if len(sys.argv)>5 else 40; MHZ=500.
syms=[]
for l in subprocess.run(['arm-linux-gnueabihf-nm','-C','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwWvV' and not p[2].startswith('$'): syms.append((int(p[0],16)&~1,p[2]))
syms=sorted(set(syms)); addr=[s[0] for s in syms]; by={}; F=range(int(a0),int(a1))
for f in F:
    import os
    if not os.path.exists('/tmp/fr/%s.%d.bin'%(name,f)): continue
    d=np.fromfile('/tmp/fr/%s.%d.bin'%(name,f),np.uint32).reshape(-1,3)
    for k,i,c in d:
        a=0x10000+int(k)*32+16; j=bisect.bisect_right(addr,a)-1
        e=by.setdefault(syms[j][1] if j>=0 and k else '(library)',[0,0]); e[0]+=int(i); e[1]+=int(c)
def short(s): return re.sub(r'\((?!anonymous).*','()',s.replace('(anonymous namespace)::','~').replace('ps2::','').replace('operator()','call'))[:80] if s!='(library)' else s
t=sum(e[1] for e in by.values()); n=len(F); print('%.2f ms, %.2f M instr per frame'%(t/10000/MHZ/n,sum(e[0] for e in by.values())/1e6/n))
for s,e in sorted(by.items(),key=lambda x:-x[1][1])[:N]: print('%7.2f ms %5.1f%% %8.1f K instr  %s'%(e[1]/10000/MHZ/n,100*e[1]/t,e[0]/1e3/n,short(s)))
