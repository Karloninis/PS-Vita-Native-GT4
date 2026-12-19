#!/usr/bin/env python3
import struct,sys
d=open(sys.argv[1],'rb').read(); W=struct.unpack('<4096I',d)
D='xyzw'
def dst(v): return ''.join(c for k,c in enumerate(D) if v&(8>>k))
def upper(u):
    op=u&0x3f; fd=u>>6&31; fs=u>>11&31; ft=u>>16&31; m=dst(u>>21&15); bc=D[u&3]
    n=None
    if op<0x1c or op in(0x1c,0x1d,0x1e,0x1f,0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27):
        if op<0x1c:
            n=['add','sub','madd','msub','max','mini','mul'][op>>2]; return '%s.%s vf%d, vf%d, vf%d%s'%(n,m,fd,fs,ft,bc)
        n={0x1c:'mul %s q',0x1d:'max %s i',0x1e:'mul %s i',0x1f:'mini %s i',0x20:'add %s q',0x21:'madd %s q',0x22:'add %s i',0x23:'madd %s i',0x24:'sub %s q',0x25:'msub %s q',0x26:'sub %s i',0x27:'msub %s i'}[op]
        a,_,b=n.split(' '); return '%s.%s vf%d, vf%d, %s'%(a,m,fd,fs,b)
    if 0x28<=op<=0x2f:
        n={0x28:'add',0x29:'madd',0x2a:'mul',0x2b:'max',0x2c:'sub',0x2d:'msub',0x2e:'opmsub',0x2f:'mini'}[op]; return '%s.%s vf%d, vf%d, vf%d'%(n,m,fd,fs,ft)
    if op>=0x3c:
        x=(u>>4&0x7c)|(u&3)
        if x<0x10 or 0x18<=x<0x1c:
            n={0:'adda',1:'suba',2:'madda',3:'msuba',6:'mula'}[x>>2]; return '%s.%s acc, vf%d, vf%d%s'%(n,m,fs,ft,D[x&3])
        c={0x10:'itof0',0x11:'itof4',0x12:'itof12',0x13:'itof15',0x14:'ftoi0',0x15:'ftoi4',0x16:'ftoi12',0x17:'ftoi15',0x1d:'abs'}
        if x in c: return '%s.%s vf%d, vf%d'%(c[x],m,ft,fs)
        c={0x1c:('mula','q'),0x1e:('mula','i'),0x20:('adda','q'),0x21:('madda','q'),0x22:('adda','i'),0x23:('madda','i'),0x24:('suba','q'),0x25:('msuba','q'),0x26:('suba','i'),0x27:('msuba','i')}
        if x in c: return '%s.%s acc, vf%d, %s'%(c[x][0],m,fs,c[x][1])
        c={0x28:'adda',0x29:'madda',0x2a:'mula',0x2c:'suba',0x2d:'msuba',0x2e:'opmula'}
        if x in c: return '%s.%s acc, vf%d, vf%d'%(c[x],m,fs,ft)
        if x==0x1f: return 'clip.xyz vf%d, vf%dw'%(fs,ft)
        if x==0x2f: return 'nop'
        return 'up?%02x'%x
    return 'U?%02x'%op
def lower(l,pc):
    op=l>>25; fs=l>>11&31; ft=l>>16&31; fd=l>>6&31; m=dst(l>>21&15); i=l&0x7ff; i11=i-2048 if i&1024 else i; i15=(l&0x7ff)|((l>>21&15)<<11)
    tgt=(pc+8+i11*8)&0x3fff; f0='xyzw'[l>>21&3]; f1='xyzw'[l>>23&3]
    if op==0x40:
        f=l&63
        if f<0x3c:
            n={0x30:'iadd',0x31:'isub',0x34:'iand',0x35:'ior'}.get(f)
            if n: 
                if l&0x1ffffff==0x33c: return 'nop'
                return '%s vi%d, vi%d, vi%d'%(n,fd&15,fs&15,ft&15)
            if f==0x32: return 'iaddi vi%d, vi%d, %d'%(ft&15,fs&15,fd-32 if fd&16 else fd)
            return 'L?%02x'%f
        x=(l>>4&0x7c)|(l&3)
        if x==0x30: return 'nop' if not l>>21&15 else 'move.%s vf%d, vf%d'%(m,ft,fs)
        if x==0x31: return 'mr32.%s vf%d, vf%d'%(m,ft,fs)
        if x==0x34: return 'lqi.%s vf%d, (vi%d++)'%(m,ft,fs&15)
        if x==0x35: return 'sqi.%s vf%d, (vi%d++)'%(m,fs,ft&15)
        if x==0x36: return 'lqd.%s vf%d, (--vi%d)'%(m,ft,fs&15)
        if x==0x37: return 'sqd.%s vf%d, (--vi%d)'%(m,fs,ft&15)
        if x==0x38: return 'div q, vf%d%s, vf%d%s'%(fs,f0,ft,f1)
        if x==0x39: return 'sqrt q, vf%d%s'%(ft,f1)
        if x==0x3a: return 'rsqrt q, vf%d%s, vf%d%s'%(fs,f0,ft,f1)
        if x==0x3b: return 'waitq'
        if x==0x3c: return 'mtir vi%d, vf%d%s'%(ft&15,fs,f0)
        if x==0x3d: return 'mfir.%s vf%d, vi%d'%(m,ft,fs&15)
        if x==0x3e: return 'ilwr.%s vi%d, (vi%d)'%(m,ft&15,fs&15)
        if x==0x3f: return 'iswr.%s vi%d, (vi%d)'%(m,ft&15,fs&15)
        if x==0x64: return 'mfp.%s vf%d, p'%(m,ft)
        if x==0x68: return 'xtop vi%d'%(ft&15)
        if x==0x69: return 'xitop vi%d'%(ft&15)
        if x==0x6c: return 'xgkick vi%d'%(fs&15)
        c={0x70:'esadd',0x71:'ersadd',0x72:'eleng',0x73:'erleng',0x74:'eatanxy',0x75:'eatanxz',0x76:'esum',0x78:'esqrt',0x79:'ersqrt',0x7a:'ercpr',0x7b:'waitp',0x7c:'esin',0x7d:'eatan',0x7e:'eexp'}
        if x in c: return '%s p, vf%d%s'%(c[x],fs,f0)
        return 'low?%02x'%x
    if op==0: return 'lq.%s vf%d, %d(vi%d)'%(m,ft,i11,fs&15)
    if op==1: return 'sq.%s vf%d, %d(vi%d)'%(m,fs,i11,ft&15)
    if op==4: return 'ilw.%s vi%d, %d(vi%d)'%(m,ft&15,i11,fs&15)
    if op==5: return 'isw.%s vi%d, %d(vi%d)'%(m,ft&15,i11,fs&15)
    if op==8: return 'iaddiu vi%d, vi%d, %d'%(ft&15,fs&15,i15)
    if op==9: return 'isubiu vi%d, vi%d, %d'%(ft&15,fs&15,i15)
    i24=l&0xffffff
    if op==0x10: return 'fceq vi1, %06X'%i24
    if op==0x11: return 'fcset %06X'%i24
    if op==0x12: return 'fcand vi1, %06X'%i24
    if op==0x13: return 'fcor vi1, %06X'%i24
    i12=(l>>10&0x800)|(l&0x7ff)
    if op in(0x14,0x16,0x17): return '%s vi%d, %03X'%({0x14:'fseq',0x16:'fsand',0x17:'fsor'}[op],ft&15,i12)
    if op==0x15: return 'fsset %03X'%i12
    if op in(0x18,0x1a,0x1b): return '%s vi%d, vi%d'%({0x18:'fmeq',0x1a:'fmand',0x1b:'fmor'}[op],ft&15,fs&15)
    if op==0x1c: return 'fcget vi%d'%(ft&15)
    if op==0x20: return 'b %04X'%tgt
    if op==0x21: return 'bal vi%d, %04X'%(ft&15,tgt)
    if op==0x24: return 'jr vi%d'%(fs&15)
    if op==0x25: return 'jalr vi%d, vi%d'%(ft&15,fs&15)
    if op in(0x28,0x29): return '%s vi%d, vi%d, %04X'%({0x28:'ibeq',0x29:'ibne'}[op],ft&15,fs&15,tgt)
    if op in(0x2c,0x2d,0x2e,0x2f): return '%s vi%d, %04X'%({0x2c:'ibltz',0x2d:'ibgtz',0x2e:'iblez',0x2f:'ibgez'}[op],fs&15,tgt)
    return 'L?%02x %08X'%(op,l)
def pair(pc):
    l,u=W[pc//4],W[pc//4+1]; e=' [E]' if u>>30&1 else ''
    if u>>31: return upper(u&0x1ffffff),'loi %g'%struct.unpack('<f',struct.pack('<I',l))[0]+e
    return upper(u&0x1ffffff),lower(l,pc)+e
def flow(pc):
    l,u=W[pc//4],W[pc//4+1]
    if u>>31: return None
    op=l>>25; i=l&0x7ff; i=i-2048 if i&1024 else i; t=(pc+8+i*8)&0x3fff
    return {0x20:('b',t),0x21:('bal',t),0x24:('jr',None),0x25:('jalr',None),0x28:('c',t),0x29:('c',t),0x2c:('c',t),0x2d:('c',t),0x2e:('c',t),0x2f:('c',t)}.get(op)
def reach(entries):
    seen=set(); todo=list(entries)
    while todo:
        pc=todo.pop()
        while pc not in seen and 0<=pc<0x4000:
            seen.add(pc); f=flow(pc); end=W[pc//4+1]>>30&1
            if f or end:
                seen.add(pc+8)
                if f and f[1] is not None: todo.append(f[1])
                if end or (f and f[0] in('b','jr')): break
                if f: todo.append(pc+16); break
            pc+=8
    return seen
if __name__=='__main__':
    ent=[int(x,16) for x in sys.argv[2:]]
    pcs=sorted(reach(ent)) if ent else range(0,0x4000,8)
    labels={flow(p)[1] for p in pcs if flow(p) and flow(p)[1] is not None}
    last=None
    for p in pcs:
        if last is not None and p!=last+8: print()
        a,b=pair(p); print('%s%04X  %-34s %s'%('>' if p in labels or p in ent else ' ',p,a,b)); last=p
