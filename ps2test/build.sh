#!/bin/bash
set -e
cd "$(dirname "$0")"
CF="-O2 -march=r5900 -mabi=n32 -mno-abicalls -fno-pic -G0 -ffreestanding -msingle-float -fno-builtin -fno-strict-aliasing -fsingle-precision-constant -Wall -Wdouble-promotion -fno-tree-loop-distribute-patterns -mno-check-zero-division"
mkdir -p obj
python3 ../tools/vuasm.py car.vsm vu_code.h
for f in crt0.S util.c physics.c logic.c model.c main.c; do mipsel-linux-gnu-gcc $CF -c $f -o obj/${f%.*}.o; done
mipsel-linux-gnu-ld -T ps2test.ld -o ps2test.elf obj/crt0.o obj/util.o obj/physics.o obj/logic.o obj/model.o obj/main.o
