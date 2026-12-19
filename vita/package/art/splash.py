import sys; sys.path.insert(0,'/opt/gt4gxm/gt4/out/live_gxm/art')
from draw import *
B,R='archivo-expanded-700-normal','archivo-expanded-500-normal'
THANKS=[('moesuito','for the inspiration'),('Samir Nuri','for ps2-web-recomp'),('xerpi','for vita2d'),('Rinnegatamante','for vitaShaRK'),('yifanlu','for taiHEN'),('VitaSDK team','for the toolchain'),('Polyphony Digital','for Gran Turismo 4')]
def splash():
    L=Layer(960,544); c=L.c; c.set_source_rgba(0,0,0,1); c.paint(); c.set_source_rgba(1,1,1,1)
    def say(f,t,x,y,size,align='left'): c.new_path(); letters(c,f,t,x,y,size,0.2,align); c.fill()
    say(B,'Made by Karlo',480,152,38,'center'); say(R,'Thanks to',480,222,17,'center')
    x=480-(max(width(B,a,17,0.2) for a,b in THANKS)+14+max(width(R,b,17,0.2) for a,b in THANKS))/2+max(width(B,a,17,0.2) for a,b in THANKS)
    for n,(a,b) in enumerate(THANKS): say(B,a,x,258+n*29,17,'right'); say(R,b,x+14,258+n*29,17)
    return L.array()[:,:,:3].astype(np.float32)
if __name__=='__main__': save(splash(),'/tmp/sun/splash.png')
