#!/bin/bash
cd /opt/gt4gxm/gt4; export PS2_NO_VU_THREAD=1; mkdir -p /tmp/same/a /tmp/same/b; rm -f /tmp/same/a/*.ppm /tmp/same/b/*.ppm
for s in "race2 48 12" "race 36 12" "title 40 10" "s2100 40 20" "t1 40 20" "s900 40 20" "s2600 40 20" "needle 40 20"; do set -- $s $1 $2
  env $5 timeout 300 ../gt4vita/out/$4 core.elf gt4.iso $1.state $2 /tmp/same/a/$1 $3 gl > /tmp/same/a/$1.txt 2>&1 &
  timeout 300 ../gt4vita/out/$4 core.elf gt4.iso $1.state $2 /tmp/same/b/$1 $3 gl > /tmp/same/b/$1.txt 2>&1; wait
  echo -n "$1: "; for f in /tmp/same/b/$1_*.ppm; do cmp -s $f /tmp/same/a/$(basename $f) && echo -n "same " || echo -n "DIFFERENT($(basename $f)) "; done; echo "$(grep 'pictures in' /tmp/same/b/$1.txt | cut -c1-150)"
  set -- $4 "$5"
done
