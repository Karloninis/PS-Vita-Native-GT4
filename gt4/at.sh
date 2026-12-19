#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1
PS2_TRACE=/tmp/tr/o PS2_TRACE_AT=$3 timeout 300 ../gt4vita/out/live_old_trace core.elf gt4.iso $1.state $2 /tmp/hk/ef 1 null > /dev/null 2>&1
PS2_TRACE=/tmp/tr/n PS2_TRACE_AT=$3 timeout 300 ../gt4vita/out/${4:-live_keep} core.elf gt4.iso $1.state $2 /tmp/hk/ef 1 null > /dev/null 2>&1
head -1 /tmp/tr/o.regs; diff /tmp/tr/o.regs /tmp/tr/n.regs
python3 - <<'P'
import numpy as np
a=np.fromfile('/tmp/tr/o.ram',np.uint32);b=np.fromfile('/tmp/tr/n.ram',np.uint32)
k=np.flatnonzero(a!=b)
print(len(k),'words of memory differ')
for i in k[:24]: print(f'{(i*4 if i*4<0x2000000 else 0x70000000+i*4-0x2000000):08X} {a[i]:08X} {b[i]:08X}')
P
