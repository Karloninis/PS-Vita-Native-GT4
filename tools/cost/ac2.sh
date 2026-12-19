#!/bin/bash
export BIN=${BIN:-/opt/gt4gxm/gt4vita/out/live_arm_mod} LINES=${LINES:-60} PS2_PICTURE_EVERY=${PS2_PICTURE_EVERY:-2}
N=$1 S=$2 A=$3 C=$4; shift 4
cd /opt/gt4gxm/gt4 && ./armcost.sh $N /opt/gt4gxm/gt4/$S.state $A $C "$@" > /tmp/cost_$N.log 2>&1
for t in 3 2 1 0; do echo "t$t $(head -1 /tmp/cost/$N.t$t.txt)"; done
