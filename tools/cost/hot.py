#!/usr/bin/env python3
import sys,subprocess
import numpy as np
elf,prefix,thread,frames,sym=sys.argv[1],sys.argv[2],int(sys.argv[3]),float(sys.argv[4]),sys.argv[5]; n=int(sys.argv[6]) if len(sys.argv)>6 else 3
base=0x10000
d=np.fromfile('%s.%d'%(prefix,thread),np.uint32).reshape(-1,5).astype(float)/frames
cost=d@np.array([1.1,20,110,14,100])
out=subprocess.run(['arm-linux-gnueabihf-nm','-C','-S','--defined-only',elf],capture_output=True,text=True).stdout
for l in out.splitlines():
    p=l.split(' ',3)
    if len(p)==4 and p[2] in 'tTwW' and sym in p[3]: a,s=int(p[0],16)&~1,int(p[1],16); break
k0,k1=(a-base)//32,(a+s-base)//32
c=cost[k0:k1+1]; print(p[3][:60],'%X + %X'%(a,s),'%.2f ms'%(c.sum()/444e3), 'bytes touched %d of %d'%((d[k0:k1+1,0]>0).sum()*32,s))
w=24
best=[]
t=np.convolve(c,np.ones(w),'valid')
for _ in range(n):
    i=int(t.argmax()); best.append(i); t[max(0,i-w):i+w]=0
for i in best:
    s0=base+(k0+i)*32; print('---- %X  %.2f ms, %.0f executions of its busiest line'%(s0,c[i:i+w].sum()/444e3, d[k0+i:k0+i+w,0].max()/10))
    print(subprocess.run(['arm-linux-gnueabihf-objdump','-d','-M','force-thumb','--no-show-raw-insn','--start-address=0x%x'%s0,'--stop-address=0x%x'%(s0+w*32),elf],capture_output=True,text=True).stdout.split('\n',7)[7][:6000])
