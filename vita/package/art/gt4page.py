import sys; sys.path.insert(0,'/opt/gt4gxm/gt4/out/live_gxm/art')
from draw import *
W,H=840,500; G='/opt/gt4gxm/gt4/out/live_gxm/art/game/'; BI='archivo-expanded-800-italic'; BN='archivo-expanded-700-italic'; R='archivo-expanded-500-normal'
def pam(n):
    d=open(G+n+'.pam','rb').read(); k=d.index(b'ENDHDR\n')+7; h=dict(l.split(b' ',1) for l in d[:k].split(b'\n')[1:5]); a=np.frombuffer(d[k:],np.uint8).reshape(int(h[b'HEIGHT']),int(h[b'WIDTH']),4).astype(np.float32)
    k=np.minimum(a[:,:,3:]*2,255)/255; return np.dstack([a[:,:,2::-1]*k,k*255])
def resized(a,w,h): return cv2.resize(a,(int(round(w)),int(round(h))),interpolation=cv2.INTER_LANCZOS4 if w>a.shape[1] else cv2.INTER_AREA)
def lay(im,a,x,y,strength=1.0):
    x,y=int(round(x)),int(round(y)); h,w=a.shape[:2]; x0,y0,x1,y1=max(0,x),max(0,y),min(im.shape[1],x+w),min(im.shape[0],y+h); p=np.clip(a[y0-y:y1-y,x0-x:x1-x],0,255); im[y0:y1,x0:x1]=im[y0:y1,x0:x1]*(1-p[:,:,3:]/255*strength)+p[:,:,:3]*strength
def title(name='a_00151',top=30,bar=38):
    s=cv2.imread(G+name+'.ppm').astype(np.float32)[:406]; k=W/640; s=cv2.resize(s,(W,int(round(406*k))),interpolation=cv2.INTER_LANCZOS4); y=int(round(top*k)); im=np.zeros((H,W,3),np.float32); part=s[y:y+H-bar]; part=np.clip(part+(part-blur(part,1.4))*0.7,0,255); im[:part.shape[0]]=part; return im
def name(im,x,y,size=1.0,gxm=True):
    a=pam('logo'); h,w=a.shape[:2]
    if gxm:
        more=150; big=np.zeros((h,w+more,4),np.float32); big[:,:w]=a; L=Layer(w+more,h); c=L.c; c.new_path(); letters(c,BI,'GXM',w-9,206,28,0.6); c.set_source_rgba(*rgb('333438')); c.fill(); t=L.array().astype(np.float32)
        g=np.clip(blur(t[:,:,3],6)*2.3,0,255)*0.86; g=np.dstack([g]*4); keep=big[:,:,3:]/255; big=big+g*(1-keep); big=big*(1-t[:,:,3:]/255)+t; a=big
    lay(im,resized(a,a.shape[1]*size,a.shape[0]*size),x,y)
def bar(im,text,high=38):
    L=Layer(W,H); c=L.c; c.rectangle(0,H-high,W,high); c.set_source_rgba(0,0,0,1); c.fill(); c.new_path(); letters(c,R,text,W/2,H-high/2+4.2,11.6,0.25,'center'); c.set_source_rgba(*rgb('A9A9AC')); c.fill(); return over(im,L.array())
def button(text='Start',w=224,h=62,size=27):
    L=Layer(w,h); c=L.c
    def plate(d,r):
        c.new_path(); x,y,ww,hh=d,d,w-2*d,h-2*d; c.arc(x+r,y+r,r,np.pi,1.5*np.pi); c.arc(x+ww-r,y+r,r,1.5*np.pi,0); c.arc(x+ww-r,y+hh-r,r,0,0.5*np.pi); c.arc(x+r,y+hh-r,r,0.5*np.pi,np.pi); c.close_path()
    plate(1,7); c.set_source_rgba(*rgb('3E5360',0.80)); c.fill()
    c.set_operator(cairo.OPERATOR_SOURCE); plate(5,4); c.set_source(down(0,h,(0,rgb('93A9B5',0.74)),(1,rgb('6F8795',0.74)))); c.fill(); c.set_operator(cairo.OPERATOR_OVER)
    y=h/2+cap(BI)*size/2
    for k,a in ((3.2,0.16),(1.6,0.3)): c.new_path(); letters(c,BI,text,w/2+1.2,y+1.6,size,0.3,'center'); c.set_source_rgba(*rgb('1B262E',a)); c.set_line_width(k); c.stroke()
    c.new_path(); letters(c,BI,text,w/2+1.2,y+1.6,size,0.3,'center'); c.set_source_rgba(*rgb('1B262E',0.85)); c.fill()
    c.new_path(); letters(c,BI,text,w/2,y,size,0.3,'center'); c.set_source_rgba(*rgb('F6F7F8')); c.fill()
    return L.array()
LINE='\u00a92005 Sony Computer Entertainment Inc. Developed by Polyphony Digital Inc. Vita port by Karlo.'
def page():
    im=title('c_00451',34); name(im,193,62,0.98); return bar(im,LINE)
if __name__=='__main__':
    im=page(); b=button().astype(np.float32); lay(im,b,420-b.shape[1]/2,385-b.shape[0]/2); save(im,'/tmp/sun/page.png')
