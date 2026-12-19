#!/bin/bash
cd /opt/gt4gxm/gt4vita; export BIN=${BIN:-$PWD/out/live_arm_b} PS2_BESIDE=1 PS2_BESIDE_SOON=1
for s in "$@"; do ST=/opt/gt4gxm/gt4/$s.state; [ -e $ST ] || ST=/opt/gt4gxm/gt4/tracks/$s.state
WHO=9 tools/cost/frames.sh at_$s $ST 60 100000000 5:x:60 > /dev/null
python3 -I - $s <<'P'
import sys
s=sys.argv[1]; r=[list(map(int,l.split())) for l in open('/tmp/fr/at_%s.txt'%s)]
r=[x for x in r if 15<=x[0]<58]; n=len(r)
names=['drawing','?','IOP','sound','pictures','cars','vector','game']
m=[sum(x[1+k] for x in r)/n/500. for k in range(8)]
w=[max(x[1+k] for x in r)/500. for k in range(8)]
print('%-7s %s = %.1f'%(s,'  '.join('%s %.1f'%(names[k],m[k]) for k in (7,5,4,6,0,3,2)),sum(m)))
P
done
