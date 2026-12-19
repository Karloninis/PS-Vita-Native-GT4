import numpy as np
from PIL import Image
def pam(f):
    d=open(f,'rb').read(); k=d.index(b'ENDHDR\n')+7; h=dict(l.split(b' ',1) for l in d[:k].split(b'\n')[1:5]); w,hh=int(h[b'WIDTH']),int(h[b'HEIGHT']); a=np.frombuffer(d[k:],np.uint8).reshape(hh,w,4).copy(); a[:,:,3]=np.minimum(a[:,:,3].astype(int)*2,255); return a
