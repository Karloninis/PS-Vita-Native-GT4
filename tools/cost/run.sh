#!/bin/bash
G=/opt/gt4gxm/gt4; D=/opt/gt4gxm/gt4vita; B=${BIN:-$D/out/live_arm}; N=$1; S=$2; A=$3; C=$4; shift 4; mkdir -p /tmp/cost
b=$(arm-linux-gnueabihf-nm $B | awk '$3=="cost_begin"{print $1}'); e=$(arm-linux-gnueabihf-nm $B | awk '$3=="cost_end"{print $1}')
PS2_LEAVE_OUT=$LEAVE PS2_COST_FROM=$A PS2_COST_FRAMES=$C timeout ${T:-1500} /opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf -plugin $D/out/libcost.so,base=0x10000,size=0x4000000,begin=0x$b,end=0x$e,out=/tmp/cost/$N $B $G/core.elf $G/gt4.iso $S $((A+C+5)) /tmp/cost/x 0 null "$@" > /tmp/cost/$N.txt 2>&1
tail -2 /tmp/cost/$N.txt | cut -c1-200
for t in 3 2 1 0; do python3 $D/tools/cost/report.py $B /tmp/cost/$N $t $C ${LINES:-30} > /tmp/cost/$N.t$t.txt; head -1 /tmp/cost/$N.t$t.txt; done
