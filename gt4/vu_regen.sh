#!/bin/bash
cd /opt/gt4gxm/gt4vita && clang++ -std=c++20 -O1 -w -Icore/runtime/include -Icore/runtime/src -Icore/recomp core/recomp/vurecomp_vita.cpp core/recomp/r5900.cpp -o out/vurecomp_vita 2>&1 | grep -E "error|undefined" | head
mkdir -p /tmp/genvu && out/vurecomp_vita /opt/gt4gxm/gt4/vu1 /tmp/genvu more | tail -3
for f in /tmp/genvu/*.cpp; do cmp -s $f /opt/gt4gxm/gt4/gen_vu_vita/$(basename $f) || { cp $f /opt/gt4gxm/gt4/gen_vu_vita/; echo -n "$(basename $f) "; }; done; echo
/opt/gt4gxm/gt4/build_vita_vu.sh 2>&1 | grep -E "error|finished" | head
/opt/gt4gxm/gt4vita/out/vurecomp_vita --unit0 /opt/gt4gxm/gt4/gen_vu0/vu0_1254DB323022AD3C.bin /opt/gt4gxm/gt4/gen_vu0/vu0.cpp 058 078 0B8 0F8 2E8 308 460 478 548 678 700 858 900 930
