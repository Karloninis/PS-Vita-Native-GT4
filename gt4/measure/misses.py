import sys,subprocess,collections,os
import numpy as np
elf,name,a0,a1=sys.argv[1:5];N=int(sys.argv[5]);F=range(int(a0),int(a1))
cnt=collections.Counter();exc=collections.Counter();n=0
for f in F:
    p='/tmp/fr/%s.%d.bin'%(name,f)
    if not os.path.exists(p): continue
    n+=1
    for k,i,c in np.fromfile(p,np.uint32).reshape(-1,3).tolist(): cnt[k]+=i; exc[k]+=c-11*i
top=[k for k,_ in exc.most_common(N)]
print('instructions %.2f M, misses in all %.2f ms per frame'%(sum(cnt.values())/1e6/n,sum(exc.values())/1e4/500/n))
q=[0x10000+k*32+o for k in top for o in range(0,32,4)]
r=subprocess.run(['arm-linux-gnueabihf-addr2line','-f','-C','-e',elf],input='\n'.join('%x'%x for x in q),capture_output=True,text=True).stdout.split('\n')
for j,k in enumerate(top):
    part=r[j*16:j*16+16]; fn=part[0].split('(')[0].split('::')[-1]; ls=[]
    for l in part[1::2]:
        l=l.split('/')[-1].split(' ')[0]
        if l and l not in ls: ls.append(l)
    print('%.3f ms  %6.0f instr  %-18s %s'%(exc[k]/1e4/500/n,cnt[k]/n,fn[:18],' '.join(ls[:7])))
