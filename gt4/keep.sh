#!/bin/bash
/opt/gt4gxm/gt4/gen_ef.sh /tmp/efk --keep-all --trace | tail -1
cd /opt/gt4gxm/gt4; make -s -k -j2 -f Makefile.ef GEN=/tmp/efk OUT=ef_pc_keep X=-O0 2>&1 | grep error | head
for o in ef_pc_keep/*.o; do [ -f /tmp/efk/$(basename $o .o).cpp ] || rm $o; done
./live_ef.sh live_keep ef_pc_keep -DLIVE_TRACE; ./cmp.sh ${1:-race2} ${2:-4}
