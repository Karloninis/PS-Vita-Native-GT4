#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; Q="/opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf"; O=/opt/gt4gxm/gt4vita/out; A=${3:-live_arm_old}; B=${4:-live_arm_ef}
PS2_STRIPS_LOG=/tmp/armt/$1.a.strips timeout ${T:-560} $Q $O/$A core.elf gt4.iso $1.state $2 /tmp/armt/x 0 null > /tmp/armt/$1.a.txt 2>&1 &
PS2_STRIPS_LOG=/tmp/armt/$1.b.strips timeout ${T:-560} $Q $O/$B core.elf gt4.iso $1.state $2 /tmp/armt/x 0 null > /tmp/armt/$1.b.txt 2>&1
wait
tail -1 /tmp/armt/$1.a.txt | cut -c1-200; tail -1 /tmp/armt/$1.b.txt | cut -c1-200
python3 /opt/gt4gxm/gt4vita/tools/live/strips2.py /tmp/armt/$1.a.strips /tmp/armt/$1.b.strips
