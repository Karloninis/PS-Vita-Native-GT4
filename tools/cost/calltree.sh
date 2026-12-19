#!/bin/bash
G=/opt/gt4gxm/gt4; D=/opt/gt4gxm/gt4vita; B=${BIN:-$D/out/live_arm_r}; N=$1; S=$2; F=$3; A=$4; shift 4; mkdir -p /tmp/tree
arm-linux-gnueabihf-nm --defined-only $B | awk '$2 ~ /^[tTwW]$/ {print $1}' | python3 -I -c "
import sys
print('\n'.join('%x'%a for a in sorted({int(l,16)&~1 for l in sys.stdin})))" > /tmp/tree/$N.entries
m=$(arm-linux-gnueabihf-nm $B | awk '$3=="cost_frame"{print $1}')
PS2_SOUND_THREAD=1 PS2_DISC_THREAD=1 PS2_IOP_THREAD=${IOP:-1} PS2_PICTURE_EVERY=${EVERY:-1} timeout ${T:-560} /opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf -plugin $D/out/libframes.so,base=0x10000,size=0x4000000,mark=0x$m,${WHO:+who=$WHO,}least=100000000,out=/tmp/tree/$N,tree=/tmp/tree/$N.tree,entries=/tmp/tree/$N.entries,after=$A $B $G/core.elf $G/gt4.iso $S $F /tmp/tree/x 0 null "$@" > /tmp/tree/$N.log 2>&1
ls -la /tmp/tree/$N.tree
