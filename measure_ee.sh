#!/bin/bash
cd /opt/gt4gxm/gt4vita
Q=/opt/gt4gxm/tc/qemu/b/qemu-arm; P=/opt/gt4gxm/tc/qplug/libcount.so
cnt(){ COUNT_OUT=/tmp/c_$1_$2.txt $Q -plugin $P ./build_arm/test_arm ps2test/ps2test.elf $1 $3 $2 >/dev/null 2>&1; awk '{s+=$2*$3} END{printf "%.0f", s}' /tmp/c_$1_$2.txt; }
for m in 1 2 3 4; do a=$(cnt $m 5 6); b=$(cnt $m 15 6); python3 -c "
a,b=$a,$b; per=(b-a)/10; print('mode $m: %.2f ARM instructions per PS2 instruction' % (per/4915200))"; done
for m in 1 4; do x=$(LIMIT=40 ./out/host_aot ps2test/ps2test.elf $m 6 12 2>/dev/null | grep checks | cut -d' ' -f3-6); y=$(LIMIT=40 qemu-arm ./build_arm/test_arm ps2test/ps2test.elf $m 6 12 2>/dev/null | grep checks | cut -d' ' -f3-6); [ "$x" = "$y" ] && echo "mode $m same as PC: $x" || echo "MODE $m DIFFERS: $x / $y"; done
