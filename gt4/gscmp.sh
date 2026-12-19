#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; mkdir -p $2
for s in "race2 48 12" "title 60 15" "s2100 40 20" "race 36 12" "t1 40 20" "s900 40 20" "s2600 40 20" "needle 40 20"; do set -- $s $1 $2
  timeout 400 ../gt4vita/out/$4 core.elf gt4.iso $1.state $2 $5/$1 $3 gl > $5/$1.txt 2>&1; echo "$1: $(tail -1 $5/$1.txt | cut -c1-160)"
  for f in $5/${1}_*.ppm; do b=/tmp/gsA/$(basename $f); [ -f $b ] && [ $5 != /tmp/gsA ] && (cmp -s $f $b && echo -n "same " || echo -n "DIFFERENT($(basename $f)) "); done; echo
  set -- $4 $5
done
