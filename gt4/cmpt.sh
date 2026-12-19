#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; S=$1; N=$2; B=${3:-live_tr}
[ -f /tmp/tr/old.$S.$N ] && [ -f /tmp/tr/old.$S.$N.mem ] || PS2_DUMP_RAM="$((N-1)) /tmp/tr/old.$S.$N.mem" PS2_TRACE=/tmp/tr/old.$S.$N timeout 300 ../gt4vita/out/live_old_trace core.elf gt4.iso $S.state $N /tmp/hk/ef 1 null > /tmp/tr/old.log 2>&1
PS2_DUMP_RAM="$((N-1)) /tmp/tr/new.mem" PS2_TRACE_SAFE=1 PS2_BAILS=1 PS2_TRACE=/tmp/tr/new timeout 300 ../gt4vita/out/$B core.elf gt4.iso $S.state $N /tmp/hk/ef 1 null > /tmp/tr/new.log 2>&1
python3 ../gt4vita/tools/live/same.py --times /tmp/tr/old.$S.$N /tmp/tr/new; grep "ee\]" /tmp/tr/new.log | head -${4:-6}
python3 - /tmp/tr/old.$S.$N.mem /tmp/tr/new.mem <<'P'
import numpy as np, sys
a,b=(np.fromfile(p,np.uint32) for p in sys.argv[1:3]); k=np.flatnonzero(a!=b)
r=[]
for i in k:
    if r and i*4-r[-1][1]<=256: r[-1][1]=i*4+4; r[-1][2]+=1
    else: r.append([i*4,i*4+4,1])
print(len(k),'words of memory differ in',len(r),'places:',' '.join(f'{x[0]:X}-{x[1]:X}:{x[2]}' for x in r[:40]))
P
