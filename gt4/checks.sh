#!/bin/bash
cd /opt/gt4gxm/gt4; L="race2:60 race:40 title:40 s900:60 s2100:60 s2600:60 needle:60 t1:60"; [ "$2" = quick ] && L="race2:20 title:20 s2100:30"
if [ "$1" = keep ]; then
  ./gen_ef.sh /tmp/efk --keep-all --trace | tail -1; make -s -k -j2 -f Makefile.ef GEN=/tmp/efk OUT=ef_pc_keep X=-O0 2>&1 | grep error | head
  for o in ef_pc_keep/*.o; do [ -f /tmp/efk/$(basename $o .o).cpp ] || rm $o; done; ./live_ef.sh live_keep ef_pc_keep -DLIVE_TRACE
  for s in $L; do echo "== $s $(./cmp.sh ${s%:*} ${s#*:} live_keep 8 | grep -v "helps out at 005B7B54\|halted: enough\|stopped after")"; done
else
  ./fast.sh
  for s in $L; do echo "== $s $(./cmpt.sh ${s%:*} ${s#*:} live_tr 8 | grep -v "helps out at 005B7B54\|halted: enough\|stopped after" | cut -c1-300)"; done
fi
