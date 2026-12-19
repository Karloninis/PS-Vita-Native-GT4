cd /opt/gt4gxm/gt4; B=../gt4vita/out/live_side; for n in 60 100; do PS2_SAVE_TEXTURES=$n:/tmp/sun/tex/t$n- PS2_PICTURE_EVERY=1 timeout 60 $B core.elf gt4.iso title.state 130 /tmp/sun/tex/p 0 gl > /tmp/sun/tex.txt 2>&1; done; ls /tmp/sun/tex | wc -l
python3 -I - <<'P'
import glob,numpy as np
from PIL import Image
fs=sorted(glob.glob('/tmp/sun/tex/*.pam')); print(len(fs)); W=Image.new('RGB',(4*402,max(1,(len(fs)+3)//4)*300),(255,0,255))
for i,f in enumerate(fs):
    d=open(f,'rb').read(); k=d.index(b'ENDHDR\n')+7; h=dict(l.split(b' ',1) for l in d[:k].split(b'\n')[1:5]); w,hh=int(h[b'WIDTH']),int(h[b'HEIGHT']); a=np.frombuffer(d[k:],np.uint8).reshape(hh,w,4).copy(); print(i,f.split('/')[-1],w,hh,'alpha',a[:,:,3].min(),a[:,:,3].max())
    a[:,:,3]=np.minimum(a[:,:,3].astype(int)*2,255); im=Image.fromarray(a,'RGBA'); bg=Image.new('RGBA',im.size,(255,0,255,255)); bg.alpha_composite(im); bg=bg.convert('RGB'); bg.thumbnail((400,296)); W.paste(bg,((i%4)*402,(i//4)*300))
W.save('/tmp/sun/tex.png')
P
