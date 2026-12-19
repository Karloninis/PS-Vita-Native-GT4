#!/usr/bin/env python3
import sys
n=float(sys.argv[2]); d={}
st={}
for l in open(sys.argv[1]):
    a,b,c=l.split(); d[int(a,16)]=int(b); st[int(a,16)]=int(c)
total=sum(d.values()); print('steps per picture %.0f'%(total/n))
runs=[];cur=None
for pc in sorted(d):
    c=d[pc]
    if cur and pc==cur[1]+8 and abs(c-cur[2])<=0.12*max(c,cur[2]): cur[1]=pc; cur[3]+=c; cur[2]=(cur[2]+c)/2
    else:
        cur=[pc,pc,c,c]; runs.append(cur)
for r in sorted(runs,key=lambda r:-r[3])[:45]: print('%04X-%04X %3d instr, %6.0f times, %5.1f%%'%(r[0],r[1],(r[1]-r[0])//8+1,r[2]/n,100*r[3]/total))
print('entries:'); 
for pc in sorted(st,key=lambda p:-st[p])[:40]:
    if st[pc]: print('%04X %.1f'%(pc,st[pc]/n),end='; ')
print()
