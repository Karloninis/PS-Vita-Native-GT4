import struct,sys,collections
f=open(sys.argv[1],'rb').read(); assert f[:4]==b'GSD1'; at=4
frames=[]; cur=None
PSM={0:'32',1:'24',2:'16',10:'16S',0x13:'T8',0x14:'T4',0x1b:'T8H',0x24:'T4HL',0x2c:'T4HH',0x30:'Z32',0x31:'Z24',0x32:'Z16',0x3a:'Z16S'}
def new(): return dict(g=collections.Counter(),gb=collections.Counter(),regs=collections.Counter(),img=[],verts=collections.Counter(),prims=collections.Counter(),priv=[],rb=[],packets=0,fmt=collections.Counter())
cur=new(); st={}
class P: pass
paths=[None]*4
for i in range(4):
    p=P(); p.active=False; paths[i]=p
bitblt=trxpos=trxreg=0; prim=0
def reg(r,v):
    global bitblt,trxpos,trxreg,prim
    cur['regs'][r]+=1
    if r==0x50: bitblt=v
    elif r==0x51: trxpos=v
    elif r==0x52: trxreg=v
    elif r==0x53:
        cur['img'].append((v&3,bitblt,trxpos,trxreg))
    elif r==0: prim=v&0x7ff
    elif r in(4,5): cur['verts'][prim&7]+=1
def gif(path,d):
    p=paths[path]; n=len(d)//16; i=0
    while i<n:
        if not p.active:
            lo,hi=struct.unpack_from('<QQ',d,i*16); i+=1
            p.nloop=lo&0x7fff; p.flg=(lo>>58)&3; p.nreg=(lo>>60)&15 or 16; p.regs=hi; p.loop=0; p.reg=0; p.active=p.nloop!=0
            cur['packets']+=1
            if (lo>>46)&1 and p.flg==0: reg(0,(lo>>47)&0x7ff)
            if p.nloop: cur['fmt'][(path,p.flg,p.nreg if p.flg<2 else 0,hi&((1<<(4*p.nreg))-1) if p.flg<2 else 0)]+=p.nloop
            continue
        if p.flg==0:
            lo,hi=struct.unpack_from('<QQ',d,i*16); r=(p.regs>>(p.reg*4))&15; i+=1
            if r==14: reg(hi&0xff,lo)
            elif r in(4,5): reg((0xc if r==4 else 0xd) if (hi>>47)&1 else r, 0)
            elif r!=15: reg(r if r!=0 else 0, lo)
            p.reg+=1
            if p.reg>=p.nreg:
                p.reg=0; p.loop+=1
                if p.loop>=p.nloop: p.active=False
        elif p.flg==1:
            for v in struct.unpack_from('<QQ',d,i*16):
                if not p.active: break
                r=(p.regs>>(p.reg*4))&15; reg(r,v); p.reg+=1
                if p.reg>=p.nreg:
                    p.reg=0; p.loop+=1
                    if p.loop>=p.nloop: p.active=False
            i+=1
        else:
            run=min(n-i,p.nloop-p.loop); p.loop+=run; i+=run; cur['g']['image qw']+=run
            if p.loop>=p.nloop: p.active=False
while at<len(f):
    t,a,n=struct.unpack_from('<III',f,at); at+=12; d=f[at:at+n]; at+=n; t=chr(t)
    if t=='G': cur['g']['path%d'%a]+=1; cur['gb']['path%d'%a]+=n; gif(a,d)
    elif t=='V': cur['disp']=struct.unpack('<6Q',d); frames.append(cur); cur=new()
    elif t=='R': cur['rb'].append(a)
    elif t=='W': cur['priv'].append((a,struct.unpack('<Q',d)[0]))
for k,c in enumerate(frames):
    print('--- frame',k,dict(c['g']),{x:'%.2f MB'%(y/1e6) for x,y in c['gb'].items()},'packets',c['packets'],'readbacks',c['rb'])
    print('  verts by prim',dict(c['verts']),'| no-draw verts',c['regs'][12]+c['regs'][13])
    print('  register writes',{('%02X'%r):n for r,n in sorted(c['regs'].items())})
    print('  formats (path,flg,nreg,regs: loops)',[(x[0],x[1],x[2],'%X'%x[3],n) for x,n in c['fmt'].most_common(12)])
    print('  display',['%X'%x for x in c['disp']])
    up=collections.Counter(); 
    for dr,b,p,r in c['img']:
        w=r&0xfff; h=(r>>32)&0xfff
        if dr==0: up[('up',PSM.get((b>>56)&63),(b>>48)&63,w,h)]+=1
        elif dr==2: up[('local',PSM.get((b>>24)&63),PSM.get((b>>56)&63),w,h,(b)&0x3fff,(b>>32)&0x3fff)]+=1
        else: up[('read',PSM.get((b>>24)&63),(b&0x3fff),w,h)]+=1
    print('  transfers',sum(up.values())); 
    for x,n in up.most_common(60): print('    ',n,x)
