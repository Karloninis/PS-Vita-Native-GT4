#!/bin/bash
O=$1;N=$2;S=$3;F=$4;E=$5;shift 5
cd /opt/gt4gxm/gt4; mkdir -p /tmp/cm/o /tmp/cm/n; rm -f /tmp/cm/o/$S* /tmp/cm/n/$S*
../gt4vita/out/$O core.elf gt4.iso $S.state $F /tmp/cm/o/$S $E gl "$@" > /tmp/cm/o/$S.txt 2>&1 &
../gt4vita/out/$N core.elf gt4.iso $S.state $F /tmp/cm/n/$S $E gl "$@" > /tmp/cm/n/$S.txt 2>&1; wait
python3 - $S <<'P'
import sys,glob,numpy as np
def ppm(p):
    d=open(p,'rb').read(); f=d.split(b'\n',3); w,h=map(int,f[1].split()); return np.frombuffer(f[3],np.uint8).reshape(h,w,3).astype(int)
n=0; worst=(0,'')
for p in sorted(glob.glob('/tmp/cm/n/%s_*.ppm'%sys.argv[1])):
    try: a,b=ppm(p.replace('/n/','/o/')),ppm(p)
    except FileNotFoundError: print('missing',p); continue
    if a.shape!=b.shape: print('size',p); continue
    e=np.abs(a-b).max(axis=2); n+=1; m=(e>8).mean()*100; worst=max(worst,(m,p.split('/')[-1]))
print(sys.argv[1],n,'pictures; most pixels off by >8: %.3f%% (%s)'%worst)
P
