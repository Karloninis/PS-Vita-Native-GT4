import cv2, numpy as np, cairocffi as cairo
from fontTools.ttLib import TTFont
from fontTools.pens.basePen import BasePen
A='/opt/gt4gxm/gt4/out/live_gxm/art/'
fonts={}
def font(n):
    if n not in fonts:
        f=TTFont(A+'fonts/'+n+'.ttf'); fonts[n]=(f,f.getGlyphSet(),f.getBestCmap(),f['head'].unitsPerEm)
    return fonts[n]
class Pen(BasePen):
    def __init__(s,g,c): super().__init__(g); s.c=c
    def _moveTo(s,p): s.c.move_to(*p)
    def _lineTo(s,p): s.c.line_to(*p)
    def _curveToOne(s,a,b,c): s.c.curve_to(*a,*b,*c)
    def _closePath(s): s.c.close_path()
def kern(f,a,b):
    return 0
def width(n,text,size,space=0):
    f,g,m,u=font(n); return sum(g[m[ord(c)]].width for c in text)*size/u+space*(len(text)-1)
def letters(c,n,text,x,y,size,space=0,align='left'):
    f,g,m,u=font(n); w=width(n,text,size,space)
    if align=='center': x-=w/2
    if align=='right': x-=w
    for ch in text:
        k=g[m[ord(ch)]]; c.save(); c.translate(x,y); c.scale(size/u,-size/u); k.draw(Pen(g,c)); c.restore(); x+=k.width*size/u+space
    return x-space
def cap(n):
    f=font(n)[0]; return f['OS/2'].sCapHeight/f['head'].unitsPerEm
class Layer:
    def __init__(s,w,h): s.s=cairo.ImageSurface(cairo.FORMAT_ARGB32,w,h); s.c=cairo.Context(s.s); s.w,s.h=w,h; s.c.set_antialias(cairo.ANTIALIAS_BEST)
    def array(s): s.s.flush(); return np.frombuffer(s.s.get_data(),np.uint8).reshape(s.h,s.w,4).copy()
def over(im,layer,strength=1.0):
    a=layer.astype(np.float32); k=a[:,:,3:]/255*strength; return im*(1-k)+a[:,:,:3]*strength
def rgb(h,a=1.0): h=h.lstrip('#'); return tuple(int(h[i:i+2],16)/255 for i in (0,2,4))+(a,)
def down(y0,y1,*stops):
    g=cairo.LinearGradient(0,y0,0,y1)
    for t,h in stops: g.add_color_stop_rgba(t,*(rgb(h) if isinstance(h,str) else h))
    return g
def across(x0,x1,*stops):
    g=cairo.LinearGradient(x0,0,x1,0)
    for t,h in stops: g.add_color_stop_rgba(t,*(rgb(h) if isinstance(h,str) else h))
    return g
def blur(im,s): return cv2.GaussianBlur(im,(0,0),s)

def save(im,path): cv2.imwrite(path,np.clip(im+0.5,0,255).astype(np.uint8))
