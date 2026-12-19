#!/bin/bash
G=/opt/gt4gxm/gt4; D=/opt/gt4gxm/gt4vita; B=${BIN:-$D/out/live_arm_b}; S=$1; F=$2; shift 2
R=$(python3 -I $D/tools/cost/kinds.py $B /tmp/kinds.bin 2>/dev/null); m=$(arm-linux-gnueabihf-nm $B | awk '$3=="cost_frame"{print $1}')
for w in "$@"; do PS2_SOUND_THREAD=1 PS2_DISC_THREAD=1 PS2_IOP_THREAD=1 PS2_PICTURE_EVERY=${EVERY:-1} timeout 500 /opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf -plugin $D/out/libmix.so,$R,who=$w,kinds=/tmp/kinds.bin,mark=0x$m,after=15 $B $G/core.elf $G/gt4.iso $G/$S.state $F /tmp/fr/x 0 null 2>&1 | grep -a "^\[mix\]" | sed "s/\[mix\]/$w:/" > /tmp/mix.$w; done
paste $(for w in "$@"; do echo /tmp/mix.$w; done)
