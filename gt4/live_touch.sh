#!/bin/bash
export GENS="$(ls /opt/gt4gxm/gt4/ef_touch/*.o | tr '\n' ' ') /opt/gt4gxm/gt4/gen_iop/iop_pc.o" EE=fast
cd /opt/gt4gxm/gt4vita; clang++ -std=gnu++20 -O2 -w -DPS2_HW -DPS2_GPU_VU -DPS2_EE_TOUCH -Icore/runtime/include -Icore/runtime/src -c tools/live/touch.cpp -o /tmp/touch.o || exit 1
export GENS="$GENS /tmp/touch.o"; rm -f out/live_touch; tools/live/build.sh live_touch 2>&1 | grep -E "error|undefined|multiple" | sort | uniq -c | head
