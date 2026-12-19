#!/usr/bin/env python3
import subprocess,sys,re
elf,frames=sys.argv[1],float(sys.argv[2]); names=['memcpy','memmove','memset','memcmp']
L=[l.split() for l in open('/tmp/memhist.txt')]
A=sorted({int(l[1],16) for l in L})
o=subprocess.run(['arm-linux-gnueabihf-addr2line','-f','-C','-i','-e',elf]+['%x'%(a-2) for a in A],capture_output=True,text=True).stdout.split('\n')
who={}
for a in A:
    r=subprocess.run(['arm-linux-gnueabihf-addr2line','-f','-C','-i','-e',elf,'%x'%(a-2)],capture_output=True,text=True).stdout.split('\n')
    f=[(re.sub(r'\((?!anonymous).*','',r[k].replace('(anonymous namespace)::','~').replace('ps2::','')),r[k+1].split('/')[-1]) for k in range(0,len(r)-1,2)]
    who[a]=' < '.join('%s %s'%(x[0][:34],x[1]) for x in f[:3])
for t in sorted({int(l[0]) for l in L}):
    M=[l for l in L if int(l[0])==t]; print('== thread %d'%t)
    for l in sorted(M,key=lambda l:-(int(l[3])*40+int(l[4])))[:16]:
        print('%-7s %7.1f calls %9.1f bytes/frame  to 8/16/32/64/128/256/1K/more: %s  %s'%(names[int(l[2])],int(l[3])/frames,int(l[4])/frames,'/'.join('%d'%(int(x)/frames) for x in l[5:]),who[int(l[1],16)]))
