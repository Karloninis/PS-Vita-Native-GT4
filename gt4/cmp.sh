#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; S=$1; N=$2; B=${3:-live_keep}
[ -f /tmp/tr/old.$S.$N ] || (PS2_TRACE=/tmp/tr/old.$S.$N timeout 300 ../gt4vita/out/live_old_trace core.elf gt4.iso $S.state $N /tmp/hk/ef 1 null > /tmp/tr/old.log 2>&1)
PS2_BAILS=1 PS2_TRACE=/tmp/tr/new timeout 200 ../gt4vita/out/$B core.elf gt4.iso $S.state $N /tmp/hk/ef 1 null > /tmp/tr/new.log 2>&1
python3 ../gt4vita/tools/live/same.py /tmp/tr/old.$S.$N /tmp/tr/new; grep "ee\]" /tmp/tr/new.log | head -${4:-12}
