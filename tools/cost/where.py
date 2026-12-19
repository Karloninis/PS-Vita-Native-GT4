#!/usr/bin/env python3
import sys,subprocess
import numpy as np
elf,prefix,thread,frames,sym=sys.argv[1:6]; thread=int(thread); frames=float(frames)
d=np.fromfile('%s.%d'%(prefix,thread),np.uint32).reshape(-1,5).astype(np.float64)/frames
a=n=0
for l in subprocess.run(['arm-linux-gnueabihf-nm','-C','-S','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',3)
    if len(p)==4 and p[2] in 'tTwW' and sym in p[3]: a,n=int(p[0],16)&~1,int(p[1],16); print(l); break
tot=0
for i,k in enumerate(range((a-0x10000)//32,(a+n-0x10000)//32+1)):
    tot+=d[k,0]; print('%x %7.1f'%(0x10000+k*32,d[k,0]/1e3), end='  ')
    if i%8==7: print()
print('\ntotal %.1f K'%(tot/1e3))
