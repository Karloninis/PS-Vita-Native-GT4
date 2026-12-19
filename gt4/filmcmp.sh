#!/bin/bash
cd /opt/gt4gxm/gt4; P="1550:start 1900:start 2200:cross 2500:cross 2800:cross"; rm -f /tmp/menu/[nf]_0*.ppm
PS2_NO_FILM_PIECES=1 timeout 280 ../gt4vita/out/$1 core.elf gt4.iso - $2 /tmp/menu/n 60 gl $P > /tmp/menu/n.txt 2>&1 &
timeout 280 ../gt4vita/out/$1 core.elf gt4.iso - $2 /tmp/menu/f 60 gl $P > /tmp/menu/f.txt 2>&1
wait; tail -2 /tmp/menu/n.txt | cut -c1-200;  tail -2 /tmp/menu/f.txt | cut -c1-200
s=0; for f in /tmp/menu/f_0*.ppm; do n=${f/f_/n_}; cmp -s $f $n && s=$((s+1)) || echo -n "DIFF($(basename $f)) "; done; echo "$s same"
