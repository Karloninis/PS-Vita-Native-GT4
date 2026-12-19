#!/bin/bash
cd /opt/gt4gxm/gt4vita; export BIN=${BIN:-$PWD/out/live_arm_b} PS2_BESIDE=1 PS2_BESIDE_SOON=1; ST=/opt/gt4gxm/gt4/$2.state; [ -e $ST ] || ST=/opt/gt4gxm/gt4/tracks/$2.state
WHO=$1 tools/cost/frames.sh c$1 $ST 45 1000 > /dev/null
python3 -I tools/cost/many.py $BIN c$1 10 40 ${3:-30}
