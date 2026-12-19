#!/bin/bash
export BIN=${BIN:-/opt/gt4gxm/gt4vita/out/live_arm_mod} LINES=${LINES:-60} PS2_PICTURE_EVERY=${PS2_PICTURE_EVERY:-2}
cd /opt/gt4gxm/gt4 && ./armcost.sh $1 /opt/gt4gxm/gt4/$2.state $3 $4 > /tmp/cost_$1.log 2>&1
for t in 3 2 1 0; do echo "t$t $(head -1 /tmp/cost/$1.t$t.txt)"; done
