import sys; sys.path.insert(0,'/opt/gt4gxm/gt4/out/live_gxm/art')
from PIL import Image, ImageFilter
import imagequant, os, numpy as np
from gt4page import page,button
from splash import splash
U='/mnt/user-data/uploads/'; O='/opt/gt4gxm/gt4/out/live_gxm/'
def rgb(a): return Image.fromarray(np.clip(a[:,:,2::-1]+0.5,0,255).astype(np.uint8))
def small(im,name,colours=255,dither=0.8):
    q=imagequant.quantize_pil_image(im.convert('RGBA'),dithering_level=dither,max_colors=colours,min_quality=0,max_quality=100)
    if im.mode=='RGBA': q.save(O+name)
    else: c=list(q.getpalette()[:colours*3]); c+=[0]*(colours*3-len(c)); p=Image.frombytes('P',q.size,q.tobytes()); p.putpalette(c); p.save(O+name)
    b=Image.open(O+name); print('%-12s'%name,b.mode,b.size,list(b.info.keys()),os.path.getsize(O+name)//1024,'KB'); return b
d=Image.open(U+'18c2b1ed-image.png'); a=d.getchannel('A').point(lambda v:255 if v>40 else 0).getbbox(); d=d.crop(a).convert('RGBA')
edge=Image.new('RGBA',d.size,(196,200,206,255)); edge.alpha_composite(d)
small(edge.convert('RGB').resize((128,128),Image.LANCZOS,box=(2,2,d.width-2,d.height-2)).filter(ImageFilter.UnsharpMask(0.6,70,0)),'icon0.png',255,1.0)
small(rgb(page()),'bg.png'); b=button(); k=b[:,:,3:].astype(np.float32)/255; straight=np.dstack([np.where(k>0,b[:,:,2::-1]/np.maximum(k,1e-3),0),b[:,:,3:]]); small(Image.fromarray(np.clip(straight+0.5,0,255).astype(np.uint8),'RGBA'),'start.png')
s=rgb(splash()); small(s,'pic0.png',256,0); s.save(O+'loading.jpg',quality=99,subsampling=0,progressive=False); print('loading.jpg',os.path.getsize(O+'loading.jpg')//1024,'KB')
