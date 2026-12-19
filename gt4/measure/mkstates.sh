#!/bin/bash
G=/opt/gt4gxm/gt4; B=/opt/gt4gxm/gt4vita/out/live_side; cd /tmp/live
one() {
  [ -s $G/tracks/$1.state ] && return
  P="$2"; at=725; for i in $(seq 1 $3); do P="$P $at:right:4"; at=$((at+14)); done
  cp $G/card.ps2 /tmp/live_card_$1.ps2
  PS2_LEAVE_OUT=1 PS2_SAVE_AT=${SAVE:-7180}:$G/tracks/$1.state timeout 400 $B $G/core.elf $G/gt4.iso $G/title.state ${FR:-3500} /tmp/live/st_$1 0 none 60:start 200:cross 400:cross $P 850:cross 1000:cross 1160:cross 1320:cross 1480:cross 1640:cross 1800:cross 2000:cross 2200:cross 2400:cross 2700:cross:780 > /tmp/live/st_$1.txt 2>&1
  echo "$1 $(ls -la $G/tracks/$1.state 2>/dev/null | awk '{print $5}') $SECONDS"
}
case "$1" in
 a) for n in 0 1 2 3 4; do one city$n "540:down 600:cross" $n; done; for n in 0 1 2; do one dirt$n "540:right 560:down 600:cross" $n; done; for n in 0 1 2 3; do one orig$n "540:right 600:cross" $n; done;;
 b) for n in 4 5 6 7 8; do one orig$n "540:right 600:cross" $n; done; for n in 0 1 2 3 4 5 6 7; do one world$n "600:cross" $n; done;;
 t) one orig0 "540:right 600:cross" 0;;
esac
