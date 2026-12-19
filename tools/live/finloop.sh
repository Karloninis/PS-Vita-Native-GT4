#!/bin/bash
cd /opt/gt4gxm/gt4; ST=$1; F=$2; N=$3; shift 3
for ((k=0;k<N;k++)); do
  env "$@" PS2_LISTS_SIZE=1 PS2_DRIVE=1 PS2_CARD=/tmp/ev/fl$k.card PS2_BESIDE=1 PS2_BESIDE_SOON=1 PS2_SIDE=1 PS2_IOP_THREAD=1 PS2_SOUND_THREAD=1 PS2_DISC_THREAD=1 timeout 120 ../gt4vita/out/live_side core.elf gt4.iso $ST $F /tmp/ev/fl 0 null > /tmp/ev/fl_$k.txt 2>&1
  echo "$k: exit $? $(grep -a "stopped at\|stopped after" /tmp/ev/fl_$k.txt | head -2 | tr '\n' ' ') $(grep -ac "both have" /tmp/ev/fl_$k.txt) both, over 600 KB: $(grep -a "\[lists\]" /tmp/ev/fl_$k.txt | awk '{v=$(NF-3)+0; if (v>600) n++} END {print n+0}')"
done
