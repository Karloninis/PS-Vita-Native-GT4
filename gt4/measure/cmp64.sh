#!/bin/bash
O=$1; N=$2; F=$3; V=$4; shift 4; cd /opt/gt4gxm/gt4; mkdir -p /tmp/c64/o /tmp/c64/n
for s in "$@"; do st=$([ -e $s.state ] && echo $s.state || echo tracks/$s.state); b=$(basename $s); rm -f /tmp/c64/o/$b* /tmp/c64/n/$b*
 PS2_PICTURE_EVERY=1 timeout 400 ../gt4vita/out/$O core.elf gt4.iso $st $F /tmp/c64/o/$b $V gl > /tmp/c64/o/$b.txt 2>&1 &
 PS2_PICTURE_EVERY=1 timeout 400 ../gt4vita/out/$N core.elf gt4.iso $st $F /tmp/c64/n/$b $V gl > /tmp/c64/n/$b.txt 2>&1; wait
 python3 -I - $b <<'P'
import sys,glob,numpy as np
from PIL import Image
s=sys.argv[1]; worst=(-1,'')
L=[]
for p in sorted(glob.glob('/tmp/c64/n/%s_*.ppm'%s)):
    a=np.asarray(Image.open(p.replace('/n/','/o/'))).astype(int); b=np.asarray(Image.open(p)).astype(int)
    e=np.abs(a-b).max(axis=2); m=(e>8).mean()*100; L.append((m,e.max(),(b-a).mean()))
    if m>worst[0]: worst=(m,p)
if L:
    print('%-10s %2d pictures: pixels off by more than 8: mean %.3f %%, worst %.3f %% (%s), largest step %d, brighter by %.3f on average'%(s,len(L),sum(x[0] for x in L)/len(L),worst[0],worst[1].split('_')[-1],max(x[1] for x in L),sum(x[2] for x in L)/len(L)))
P
done
