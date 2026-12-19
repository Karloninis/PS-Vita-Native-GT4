#!/bin/bash
D=/opt/gt4gxm/gt4vita; G=/opt/gt4gxm/gt4; cd $D; N=${2:-40}
F="-std=gnu++20 -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -w"
arm-linux-gnueabihf-g++ $F -fno-builtin -c tools/cost/memhist.cpp -o /tmp/memhist.o || exit 1
arm-linux-gnueabihf-g++ -no-pie /tmp/memhist.o build_arm/live_arm_b/*.o $G/obj_hot/*.o $G/gen_iop/iop_vita.o $G/obj_vita_vu/*.o -o out/live_arm_mem -lpthread 2>&1 | grep -E "error|undefined" | head
cd $G; PS2_COST_FROM=3 PS2_COST_FRAMES=$N PS2_BESIDE=1 PS2_BESIDE_SOON=1 PS2_SOUND_THREAD=1 PS2_DISC_THREAD=1 PS2_IOP_THREAD=1 PS2_PICTURE_EVERY=1 timeout 400 /opt/gt4gxm/tc/qemu/b/qemu-arm -L /usr/arm-linux-gnueabihf $D/out/live_arm_mem core.elf gt4.iso $1.state $((N+8)) /tmp/fr/x 0 null > /tmp/memhist.log 2>&1
python3 -I $D/tools/cost/memhist.py $D/out/live_arm_mem $N
