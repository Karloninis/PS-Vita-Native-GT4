#!/bin/bash
cd /opt/gt4gxm/gt4; A=""; for p in $5; do A="$A --press $p"; done
T=${T:-170} ./run.sh $3 $4 --load-state $1.state --save-state $(($3-1)):$2.state $A; python3 sheet.py /tmp/s.png
