#!/bin/bash
G=/opt/gt4gxm/gt4; B=/opt/gt4gxm/gt4vita/out/live_seen; cd /tmp/seen; rm -f *.txt *.log
run() { n=$1; st=$2; fr=$3; shift 3; PS2_PICTURE_EVERY=${PE:-2} PS2_MISSES=/tmp/seen/$n.miss PS2_SEEN_TO=/tmp/seen/$n.txt timeout 150 $B $G/core.elf $G/gt4.iso $st $fr /tmp/seen/x 0 null "$@" > $n.log 2>&1; }
track() {
  P="$2"; at=725; for i in $(seq 1 $3); do P="$P $at:right:4"; at=$((at+14)); done; P="$P 850:cross"
  run $1 $G/title.state 5200 60:start 200:cross 400:cross $P 1000:cross 1160:cross 1320:cross 1480:cross 1640:cross 1800:cross 2000:cross 2200:cross 2400:cross 2600:cross:1500 4200:square:60 4300:cross:300 4650:start 4750:down 4800:cross 4900:cross
}
monkey() { P=""; RANDOM=$1; t=60; while [ $t -lt 6800 ]; do k=$((RANDOM % 12)); b=(cross cross cross cross circle up down left right start triangle square); P="$P $t:${b[$k]}"; t=$((t + 30 + RANDOM % 90)); done; run monkey$1 ${2:-$G/title.state} 7000 $P; }
job() { case $1 in
 0) run boot - 2600 1500:start 1700:cross 1900:cross 2100:cross 2300:cross; run race2 $G/race2.state 4000 1:cross:3500; track world0 "600:cross" 0; track city0 "540:down 600:cross" 0; track dirt0 "540:right 560:down 600:cross" 0; monkey 1; monkey 2; monkey 3; track orig2 "540:right 600:cross" 2; run car2 $G/m_car.state 3000 60:right 400:circle 600:right 800:cross 1200:cross 1500:triangle 1700:cross; monkey 7 $G/m_single.state;;
 1) run race $G/race.state 4000 1:cross:3500; run night $G/m_night.state 4000 1:cross:3500; PE=1 run race1 $G/race2.state 2500 1:cross:700 800:square:200 1100:cross:900 2100:triangle:50; track orig0 "540:right 600:cross" 0; track world2 "600:cross" 2; track city3 "540:down 600:cross" 3; track dirt1 "540:right 560:down 600:cross" 1; monkey 4; monkey 5; monkey 6; run long - 9000; monkey 8 $G/m_single.state;;
esac; }
job 0 & job 1; wait; echo done > /tmp/seen/finished
