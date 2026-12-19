#!/usr/bin/env python3
import sys
import numpy as np
V=np.dtype([('x','<u2'),('y','<u2'),('z','<f4'),('c','<u4'),('s','<f4'),('t','<f4'),('q','<f4'),('f','<u4')])
def read(p):
    d=open(p,'rb').read(); o=0; r=[]
    while o+20<=len(d):
        prim,n,i,base=np.frombuffer(d,'<u4',4,o); q=np.frombuffer(d,'<f4',1,o+16)[0]; o+=20
        if o+n*28+i*2>len(d): break
        v=np.frombuffer(d,V,n,o); o+=int(n)*28
        t=np.frombuffer(d,'<u2',i,o).astype(int)-int(base); o+=int(i)*2
        r.append((int(prim),v,t,q))
    return r
a,b=read(sys.argv[1]),read(sys.argv[2])
print(len(a),len(b),'strips;',sum(len(x[1]) for x in a),sum(len(x[1]) for x in b),'vertices;',sum(len(x[2]) for x in a)//3,sum(len(x[2]) for x in b)//3,'triangles')
bad={}; shown=0
for k,(x,y) in enumerate(zip(a,b)):
    why=[]
    if x[0]!=y[0]: why.append('prim')
    if len(x[1])!=len(y[1]): why.append('count')
    else:
        if len(x[2])!=len(y[2]) or (x[2]!=y[2]).any(): why.append('triangles')
        u=np.unique(np.concatenate([x[2],y[2]]))
        for n in V.names:
            if len(u) and (x[1][n][u]!=y[1][n][u]).any() and not (x[1][n].dtype.kind=='f' and np.allclose(x[1][n][u],y[1][n][u],rtol=0,atol=0,equal_nan=True)): why.append(n)
    for w in why: bad[w]=bad.get(w,0)+1
    if why and shown<8:
        shown+=1; print('strip',k,why,'%d vertices, %d / %d triangles'%(len(x[1]),len(x[2])//3,len(y[2])//3))
        if 'count' in why: break
        if 'triangles' in why:
            s=lambda t:{tuple(q) for q in t.reshape(-1,3).tolist()}
            print('  only first',sorted(s(x[2])-s(y[2]))[:6],'only second',sorted(s(y[2])-s(x[2]))[:6])
        else:
            u=np.unique(x[2]); w=[j for j in u if x[1][j]!=y[1][j]][:2]
            for j in w: print('  ',j,x[1][j],y[1][j])
print('differences:',bad)
