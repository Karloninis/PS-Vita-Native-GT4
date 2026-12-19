#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; Q="/opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf"; O=/opt/gt4gxm/gt4vita/out
PS2_DUMP_RAM="$2 /tmp/armt/old.ram" timeout ${T:-500} $Q $O/live_arm core.elf gt4.iso $1.state $(($2+1)) /tmp/armt/x 0 null > /tmp/armt/old.txt 2>&1 &
PS2_DUMP_RAM="$2 /tmp/armt/new.ram" timeout ${T:-500} $Q $O/live_arm_ef core.elf gt4.iso $1.state $(($2+1)) /tmp/armt/x 0 null > /tmp/armt/new.txt 2>&1
wait
tail -1 /tmp/armt/old.txt; tail -1 /tmp/armt/new.txt
python3 - <<'P'
import numpy as np
a=np.fromfile('/tmp/armt/old.ram',np.uint32);b=np.fromfile('/tmp/armt/new.ram',np.uint32)
n=min(len(a),len(b));k=np.flatnonzero(a[:n]!=b[:n])
print(len(a),len(b),len(k),'words of memory differ')
last=-99;s=[]
for i in k:
    if i-last>16: s.append([i,i,0])
    s[-1][1]=i;s[-1][2]+=1;last=i
for x in s[:40]: print(f'{x[0]*4:08X}-{x[1]*4:08X} {x[2]} words: {a[x[0]]:08X} {b[x[0]]:08X}')
P
