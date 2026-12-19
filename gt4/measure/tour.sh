#!/bin/bash
cd /opt/gt4gxm/gt4; ST=$1; F=$2; EV=$3; OUT=$4; P=$5; rm -f /tmp/tour_x_*
N=$(basename $ST .state); if [ -e /tmp/tour/$N.card ]; then cp /tmp/tour/$N.card /tmp/live_card.ps2; else rm -f /tmp/live_card.ps2; fi
[ "$ST" = - ] || [ -e "$ST" ] || ST=/tmp/tour/$1.state; [ "$ST" = - ] || [ -e "$ST" ] || ST=$1.state
timeout ${T:-900} env ${ENV:-A=1} ../gt4vita/out/${BIN:-live_side} core.elf gt4.iso $ST $F /tmp/tour_x $EV gl $P > /tmp/tour.log 2>&1; echo "exit $?"; tail -2 /tmp/tour.log | cut -c1-300
python3 -I - $OUT <<'P'
import sys,glob,numpy as np,cv2
def ppm(p):
    d=open(p,'rb').read(); f=d.split(b'\n',3); w,h=map(int,f[1].split()); return np.frombuffer(f[3],np.uint8).reshape(h,w,3)[:,:,::-1]
fs=sorted(glob.glob('/tmp/tour_x_*.ppm')); a=[]
for p in fs:
    i=cv2.resize(ppm(p),(384,288)); i=i.copy(); cv2.putText(i,p.split('_')[-1][:-4].lstrip('0') or '0',(6,20),cv2.FONT_HERSHEY_SIMPLEX,0.6,(0,255,255),2); a.append(i)
if not a: print('no pictures'); sys.exit()
while len(a)%6: a.append(a[0]*0)
cv2.imwrite(sys.argv[1],np.vstack([np.hstack(a[k:k+6]) for k in range(0,len(a),6)])); print(len(fs),'pictures')
P
