#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; Q="/opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf"; P=${PROG:-/opt/gt4gxm/gt4vita/out/live_arm_ef}
env $3 PS2_STRIPS_LOG=/tmp/armt/$1.a.strips timeout ${T:-560} $Q $P core.elf gt4.iso $1.state $2 /tmp/armt/x 0 null > /tmp/armt/$1.a.txt 2>&1 &
env $4 PS2_STRIPS_LOG=/tmp/armt/$1.b.strips timeout ${T:-560} $Q $P core.elf gt4.iso $1.state $2 /tmp/armt/x 0 null > /tmp/armt/$1.b.txt 2>&1
wait
python3 /opt/gt4gxm/gt4vita/tools/live/strips2.py /tmp/armt/$1.a.strips /tmp/armt/$1.b.strips
