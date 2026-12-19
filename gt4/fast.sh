#!/bin/bash
/opt/gt4gxm/gt4/gen_ef.sh /tmp/eft --trace | tail -1
cd /opt/gt4gxm/gt4; mkdir -p ef_pc_tr; make -s -k -j2 -f Makefile.ef GEN=/tmp/eft OUT=ef_pc_tr X=-O0 2>&1 | grep error | head
for o in ef_pc_tr/*.o; do [ -f /tmp/eft/$(basename $o .o).cpp ] || rm $o; done
./live_ef.sh live_tr ef_pc_tr -DLIVE_TRACE
