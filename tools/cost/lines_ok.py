#!/usr/bin/env python3
import sys,subprocess,bisect,re,collections
import numpy as np
elf,name,a0,a1,want=sys.argv[1:6]; N=int(sys.argv[6]) if len(sys.argv)>6 else 40; F=range(int(a0),int(a1)); MHZ=500.
syms=[]
for l in subprocess.run(['arm-linux-gnueabihf-nm','-S','-C','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',3)
    if len(p)==4 and p[2] in 'tTwWvV' and want in p[3]: syms.append((int(p[0],16)&~1,int(p[1],16),p[3]))
at=collections.Counter(); cy=collections.Counter()
for f in F:
    import os
    if not os.path.exists('/tmp/fr/%s.%d.bin'%(name,f)): continue
    d=np.fromfile('/tmp/fr/%s.%d.bin'%(name,f),np.uint32).reshape(-1,3)
    for k,i,c in d:
        a=0x10000+int(k)*32
        for s,n,_ in syms:
            if s-31<=a<s+n: at[a]+=int(i); cy[a]+=int(c); break
A=sorted(at); n=len(F)
out=subprocess.run(['arm-linux-gnueabihf-objdump','-d','--no-show-raw-insn']+(['--start-address=0x%x'%min(s[0] for s in syms),'--stop-address=0x%x'%max(s[0]+s[1] for s in syms)])+[elf],capture_output=True,text=True).stdout
ins=[int(m.group(1),16) for m in re.finditer(r'^\s+([0-9a-f]+):\t',out,re.M)]
per=collections.Counter(x&~31 for x in ins); q=[x for x in ins if at.get(x&~31)]
r=subprocess.run(['arm-linux-gnueabihf-addr2line','-e',elf]+['%x'%x for x in q],capture_output=True,text=True).stdout.split('\n')
L=collections.Counter(); C=collections.Counter()
for x,l in zip(q,r):
    l=l.split('/')[-1].split(' ')[0]; b=x&~31; L[l]+=at[b]/per[b]; C[l]+=cy[b]/per[b]
print('%s: %.1f K instr, %.2f ms per frame'%(want,sum(at.values())/1e3/n,sum(cy.values())/10000/MHZ/n))
src={}
def text(l):
    f,k=(l.split(':')+['0'])[:2]
    if f not in src:
        p=subprocess.run(['find','/opt/gt4gxm/gt4vita/core','-name',f],capture_output=True,text=True).stdout.split('\n')[0]; src[f]=open(p).read().split('\n') if p else []
    k=int(k) if k.isdigit() else 0
    return src[f][k-1].strip()[:110] if 0<k<=len(src[f]) else ''
for l,v in L.most_common(N): print('%7.1f K %6.3f ms  %-18s %s'%(v/1e3/n,C[l]/10000/MHZ/n,l,text(l)))
