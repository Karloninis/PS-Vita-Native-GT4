#!/usr/bin/env python3
import sys,subprocess,bisect
import numpy as np
elf,prefix,thread,frames=sys.argv[1],sys.argv[2],int(sys.argv[3]),float(sys.argv[4]); lines=int(sys.argv[5]) if len(sys.argv)>5 else 40
base=0x10000
d=np.fromfile('%s.%d'%(prefix,thread),np.uint32).reshape(-1,5).astype(np.float64)/frames
MHZ=444.; CPI,I1,I2,D1,D2=1.1,20,110,14,100
cost=d@np.array([CPI,I1,I2,D1,D2])
syms=[]
for l in subprocess.run(['arm-linux-gnueabihf-nm','-C','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwWvV' and not p[2].startswith('$'): syms.append((int(p[0],16)&~1,p[2]))
syms=sorted(set(syms)); addr=[s[0] for s in syms]
by={}
for k in np.nonzero(d[:,0]+d[:,1]+d[:,3])[0]:
    a=base+int(k)*32+16; i=bisect.bisect_right(addr,a)-1
    n=syms[i][1] if i>=0 and k else '(outside)'
    e=by.setdefault(n,np.zeros(6)); e[:5]+=d[k]; e[5]+=cost[k]
t=d.sum(0); total=cost.sum()
print('thread %d per frame: %.2f M instructions, %.0f K L1I misses (%.0f K to memory), %.0f K L1D (%.0f K to memory): %.1f ms (%.1f execution, %.1f code misses, %.1f data misses)'%(thread,t[0]/1e6,t[1]/1e3,t[2]/1e3,t[3]/1e3,t[4]/1e3,total/MHZ/1e3,t[0]*CPI/MHZ/1e3,(t[1]*I1+t[2]*I2)/MHZ/1e3,(t[3]*D1+t[4]*D2)/MHZ/1e3))
import re
def short(n):
    n=n.replace('(anonymous namespace)::','~').replace('ps2::','').replace('operator()','call')
    return re.sub(r'\((?!anonymous).*','()',n)[:90]
for n,e in sorted(by.items(),key=lambda x:-x[1][5])[:lines]: print('%6.2f ms %5.1f%%  %8.1f K instr  I %6.1f/%5.1f K  D %6.1f/%5.1f K  %s'%(e[5]/MHZ/1e3,100*e[5]/total,e[0]/1e3,e[1]/1e3,e[2]/1e3,e[3]/1e3,e[4]/1e3,short(n)))
