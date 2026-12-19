import struct,sys
f=open(sys.argv[1],'rb').read(); want=int(sys.argv[2],16); left=int(sys.argv[3]) if len(sys.argv)>3 else 120; at=4
N={0:'PRIM',1:'RGBAQ',2:'ST',3:'UV',4:'XYZF2',5:'XYZ2',6:'TEX0',7:'TEX0_2',8:'CLAMP',0xa:'FOG',0xc:'XYZF3',0xd:'XYZ3',0x14:'TEX1',0x16:'TEX2',0x18:'XYOFF',0x1a:'PRMCONT',0x1b:'PRMODE',0x40:'SCISSOR',0x42:'ALPHA',0x47:'TEST',0x46:'COLCLAMP',0x4a:'FBA',0x4c:'FRAME',0x4e:'ZBUF',0x50:'BITBLT',0x51:'TRXPOS',0x52:'TRXREG',0x53:'TRXDIR',0x3f:'TEXFLUSH',0x3b:'TEXA',0x3d:'FOGCOL',0x49:'PABE'}
S=[dict(a=False) for _ in range(4)]; frame=0; buf=[]
def reg(p,r,v,hi=None):
    global frame,left
    if r==0x4c: frame=v&0x1ff
    if frame==want and left>0:
        print('p%d %-8s %016X%s'%(p,N.get(r,'%02X'%r),v,'' if hi is None else ' %016X'%hi)); left-=1
while at<len(f) and left>0:
    t,a,n=struct.unpack_from('<III',f,at); at+=12; d=f[at:at+n]; at+=n
    if chr(t)=='V': break
    if chr(t)!='G': continue
    p=S[a]; i=0; n//=16
    while i<n:
        if not p['a']:
            lo,hi=struct.unpack_from('<QQ',d,i*16); i+=1
            p.update(nl=lo&0x7fff,f=(lo>>58)&3,nr=(lo>>60)&15 or 16,regs=hi,l=0,r=0); p['a']=p['nl']!=0
            if (lo>>46)&1 and p['f']==0: reg(a,0,(lo>>47)&0x7ff)
            continue
        if p['f']>=2: run=min(n-i,p['nl']-p['l']); p['l']+=run; i+=run; p['a']=p['l']<p['nl']; continue
        q=struct.unpack_from('<QQ',d,i*16); i+=1
        for k in ([0] if p['f']==0 else [0,1]):
            if not p['a']: break
            r=(p['regs']>>(p['r']*4))&15
            if p['f']==0 and r==14: reg(a,q[1]&255,q[0])
            elif p['f']==0: reg(a,r,q[0],q[1])
            else: reg(a,r,q[k])
            p['r']+=1
            if p['r']>=p['nr']: p['r']=0; p['l']+=1; p['a']=p['l']<p['nl']
