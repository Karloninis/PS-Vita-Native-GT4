#!/usr/bin/env python3
import sys
import numpy as np
V=np.dtype([('x','<u2'),('y','<u2'),('z','<f4'),('c','<u4'),('s','<f4'),('t','<f4'),('q','<f4'),('f','<u4')])
def read(p):
    d=open(p,'rb').read(); o=0; out=[]; prims=[]; n_=0; packets=[]; done=0
    while o+20<=len(d):
        prim,n,i,base=np.frombuffer(d,'<u4',4,o); o+=20
        if prim==0xFFFFFFFF:
            if o+int(n)*16>len(d): break
            packets.append((done,d[o:o+int(n)*16])); o+=int(n)*16; continue
        if o+n*28+i*2>len(d): break
        v=np.frombuffer(d,V,n,o); o+=int(n)*28
        t=np.frombuffer(d,'<u2',i,o).astype(int)-int(base); o+=int(i)*2; n_+=1
        if len(t): out.append(v[t]); prims.append(np.full(len(t),prim)); done+=len(t)//3
    return np.concatenate(out),np.concatenate(prims),n_,packets
a,pa,na,ka=read(sys.argv[1]);b,pb,nb,kb=read(sys.argv[2])
print(na,nb,'strips;',len(a)//3,len(b)//3,'triangles;',len(ka),len(kb),'other packets')
n=min(len(a),len(b))
bad=np.zeros(n,bool)
for f in V.names:
    d=(a[f][:n]!=b[f][:n])&~((a[f][:n]!=a[f][:n])&(b[f][:n]!=b[f][:n])) if a[f].dtype.kind=='f' else a[f][:n]!=b[f][:n]
    if f in 'stq': d&=(pa[:n]&16)!=0
    if d.any():
        k=np.flatnonzero(d); far=np.abs(a[f][k].astype(float)-b[f][k].astype(float)).max()
        print(' ',f,':',len(k),'corners differ, first in triangle',k[0]//3,'by at most',far)
    bad|=d
print('prim differs' if (pa[:n]!=pb[:n]).any() else 'same prims', '; corners that differ:',bad.sum(),'of',n)
m=min(len(ka),len(kb)); other=[k for k in range(m) if ka[k]!=kb[k]]
if other:
    k=other[0]; print('other packets:',len(other),'of',m,'differ, first number',k,'after',ka[k][0],'and',kb[k][0],'triangles;',len(ka[k][1])//16,len(kb[k][1])//16,'qwords')
    for name,p in (('A',ka[k][1]),('B',kb[k][1])):
        for q in range(0,min(len(p),160),16): print(' ',name,' '.join('%08X'%x for x in np.frombuffer(p,'<u4',4,q)))
else: print('other packets: all',m,'the same, in the same places')
