#!/bin/bash
cd /opt/gt4gxm/gt4; mkdir -p /tmp/ct; A=$1; B=$2; F=$3; shift 3; BA=${BA:-live_side}; BB=${BB:-live_side}
for S in "$@"; do
rm -f /tmp/ct/${S}_*; ST=tracks/$S.state; [ -e $ST ] || ST=$S.state
env $A PS2_PICTURE_EVERY=1 timeout 300 ../gt4vita/out/$BA core.elf gt4.iso $ST $F /tmp/ct/${S}_a ${EV:-2} gl > /tmp/ct/${S}_a.txt 2>&1 &
env $B PS2_PICTURE_EVERY=1 timeout 300 ../gt4vita/out/$BB core.elf gt4.iso $ST $F /tmp/ct/${S}_b ${EV:-2} gl > /tmp/ct/${S}_b.txt 2>&1; wait
grep -a -h "^\[gl\]\|no place left\|unknown command\|cannot" /tmp/ct/${S}_a.txt /tmp/ct/${S}_b.txt | sort | uniq -c | head -3
python3 -I - $S <<'P'
import sys,glob,numpy as np,cv2
def ppm(p):
    d=open(p,'rb').read(); f=d.split(b'\n',3); w,h=map(int,f[1].split()); return np.frombuffer(f[3],np.uint8).reshape(h,w,3).astype(np.int16)
s=sys.argv[1]; A={int(p[-9:-4]):p for p in glob.glob('/tmp/ct/%s_a_*.ppm'%s)}; B={int(p[-9:-4]):p for p in glob.glob('/tmp/ct/%s_b_*.ppm'%s)}
out=[]
for n in sorted(set(A)&set(B))[1:]:
    a,b=ppm(A[n]),ppm(B[n]); e=np.abs(a-b).max(2); out.append(((e>8).mean()*100,(e>24).mean()*100,n,int(e.max())))
if not out: print(s,'nothing',len(A),len(B)); sys.exit()
w=max(out); print('%-7s %3d pictures: more than 8 levels %.3f%%, more than 24 %.3f%%; worst %d: %.2f%% %.2f%% most %d'%(s,len(out),np.mean([o[0] for o in out]),np.mean([o[1] for o in out]),w[2],w[0],w[1],w[3]))
a,b=ppm(A[w[2]]),ppm(B[w[2]]); d=np.clip(np.abs(a-b)*4,0,255); v=np.hstack([a,b,d]).astype(np.uint8)[:,:,::-1]; cv2.imwrite('/tmp/ct/%s.png'%s,v)
P
done
