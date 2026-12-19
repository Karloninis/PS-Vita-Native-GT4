#!/bin/bash
G=/opt/gt4gxm/gt4; D=/opt/gt4gxm/gt4vita; B=${BIN:-$D/out/live_arm_f}; N=$1; S=$2; F=$3; L=$4; shift 4; mkdir -p /tmp/fr; rm -f /tmp/fr/$N.*
m=$(arm-linux-gnueabihf-nm $B | awk '$3=="cost_frame"{print $1}')
PS2_SOUND_THREAD=1 PS2_DISC_THREAD=1 PS2_IOP_THREAD=${IOP:-1} PS2_PICTURE_EVERY=${EVERY:-1} timeout ${T:-560} /opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf -plugin $D/out/libframes.so,base=0x10000,size=0x4000000,mark=0x$m,${WHO:+who=$WHO,}${SPLIT:+split=$SPLIT,}${ONLY:+only=$ONLY,}least=$L,out=/tmp/fr/$N $B $G/core.elf $G/gt4.iso $S $F /tmp/fr/x 0 null "$@" > /tmp/fr/$N.log 2>&1
tail -1 /tmp/fr/$N.log | cut -c1-160
