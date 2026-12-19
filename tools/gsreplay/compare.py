import sys,glob
from PIL import Image
import numpy as np
a=sorted(glob.glob(sys.argv[1]+'_*.ppm')); b=sorted(glob.glob(sys.argv[2]+'_*.ppm')); last=None
for p,q in zip(a,b):
    x=np.asarray(Image.open(p)).astype(int); y=np.asarray(Image.open(q)).astype(int)
    if x.shape!=y.shape: print(p,'sizes',x.shape,y.shape); continue
    d=np.abs(x-y).max(axis=2); mse=((x-y)**2).mean(); print(p.split('/')[-1],'>8: %.2f%%  >32: %.2f%%  mean %.2f  psnr %.1f'%((d>8).mean()*100,(d>32).mean()*100,np.abs(x-y).mean(),10*np.log10(65025/max(mse,1e-9)))); last=(x,y,d)
if len(sys.argv)>3 and last:
    x,y,d=last; z=np.repeat(np.clip(d*4,0,255)[:,:,None],3,axis=2); Image.fromarray(np.concatenate([x,y,z],axis=1).astype('uint8')).save(sys.argv[3])
