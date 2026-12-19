#!/bin/bash
/opt/gt4gxm/gt4/gen_ef.sh /tmp/efs --trace --mark-stale | tail -1; cd /opt/gt4gxm/gt4; mkdir -p ef_pc_st
make -s -k -j2 -f Makefile.ef GEN=/tmp/efs OUT=ef_pc_st X="-O0 -DPS2_EE_STALE" 2>&1 | grep error | head
./live_ef.sh live_stale ef_pc_st "-DLIVE_TRACE -DPS2_EE_STALE"
PS2_NO_VU_THREAD=1 PS2_TRACE=/tmp/tr/st timeout 200 ../gt4vita/out/live_stale core.elf gt4.iso $1.state $2 /tmp/hk/b 1 null > /tmp/tr/st.log 2>&1
grep "\[stale\]" /tmp/tr/st.log | head -${3:-60}
