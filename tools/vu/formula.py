#!/usr/bin/env python3
import struct,sys,functools
sys.path.insert(0,'/opt/gt4gxm/gt4vita/tools/vu')
import dis
def lit(x): return ('lit',struct.unpack('<f',struct.pack('<f',float(x)))[0])
ZERO,ONE=lit(0),lit(1)
def islit(e,v=None): return e[0]=='lit' and (v is None or e[1]==v)
def add(a,b):
    if islit(a,0): return b
    if islit(b,0): return a
    if islit(a) and islit(b): return lit(a[1]+b[1])
    return ('add',)+tuple(sorted((a,b),key=repr))
def neg(a):
    if islit(a): return lit(-a[1])
    if a[0]=='neg': return a[1]
    return ('neg',a)
def sub(a,b):
    if islit(b,0): return a
    return add(a,neg(b)) if not islit(a,0) else neg(b)
def mul(a,b):
    if islit(a,0) or islit(b,0): return ZERO
    if islit(a,1): return b
    if islit(b,1): return a
    if islit(a) and islit(b): return lit(a[1]*b[1])
    return ('mul',)+tuple(sorted((a,b),key=repr))
def un(op,a):
    if islit(a):
        x=a[1]
        if op=='abs': return lit(abs(x))
    return (op,a)
def bi(op,a,b):
    if islit(a) and islit(b): return lit(max(a[1],b[1]) if op=='max' else min(a[1],b[1]))
    if a==b: return a
    return (op,)+tuple(sorted((a,b),key=repr))
def div(a,b):
    if islit(a) and islit(b) and b[1]: return lit(a[1]/b[1])
    return ('div',a,b)
L='xyzw'
class Stop(Exception): pass
class Machine:
    def __init__(s,ints,top,itop,choose=None):
        s.vf=[[('reg',r,c) for c in range(4)] for r in range(32)]; s.vf[0]=[ZERO,ZERO,ZERO,ONE]
        s.acc=[('acc',c) for c in range(4)]; s.q=('q',); s.p=('p',); s.i=ZERO
        s.vi=[0]*16; s.vi_sym={}
        s.mem={}; s.ints=dict(ints); s.top=top; s.itop=itop; s.kicks=[]; s.q_new=None; s.p_new=None; s.t=0
        s.ready=[0]*32; s.choose=choose; s.flags=[]; s.read=set(); s.path=[]; s.culls=[]; s.trace=[]
    def load(s,a,c):
        a&=1023
        if (a,c) in s.mem: return s.mem[(a,c)]
        if (a,c) in s.ints: return ('int',s.ints[(a,c)])
        return ('mem',a,c)
    def store(s,a,c,v): s.mem[(a&1023,c)]=v
    def loadint(s,a,c):
        v=s.load(a,c)
        if v[0]=='int': return v[1]
        if v[0]=='mem': raise Stop('whole number wanted from %d.%s'%(v[1],L[v[2]]))
        if islit(v): return struct.unpack('<I',struct.pack('<f',v[1]))[0]
        raise Stop('whole number wanted, there is '+repr(v)[:80])
    def lanes(s,m): return [k for k in range(4) if L[k] in m]
    def reg(s,n): return s.vf[n]
    def run(s,pc,limit=20000):
        ended=False; delay=None
        for step in range(limit):
            u,l=dis.pair(pc); w=dis.W[pc//4+1]
            s.trace.append(pc)
            e=w>>30&1; loi=w>>31&1
            s.wait(u,None if loi else l)
            s.t+=1
            if s.q_new and s.q_new[0]<=s.t: s.q=s.q_new[1]; s.q_new=None
            if s.p_new and s.p_new[0]<=s.t: s.p=s.p_new[1]; s.p_new=None
            branch=None
            before=[list(x) for x in s.vf]
            res=[]
            if u!='nop': s.upper(u,res)
            if loi: s.i=lit(struct.unpack('<f',struct.pack('<I',dis.W[pc//4]))[0])
            elif l!='nop': branch=s.lower(l.replace(' [E]',''),pc,res,before)
            for r,k,v in res:
                if r!=0: s.vf[r][k]=v
            if u.split('.')[0] in('opmsub','sub') : s.last_sub=(pc,u)
            nxt=pc+8
            if ended: return
            if delay is not None: nxt=delay; delay=None
            if branch is not None: delay=branch
            if e: ended=True
            pc=nxt&0x3fff
        raise Stop('no end')
    def wait(s,u,l):
        import re
        need=0
        for t in (u,l or ''):
            parts=t.split(' ',1)
            if len(parts)<2: continue
            regs=re.findall(r'vf(\d+)',parts[1]); op=parts[0].split('.')[0]
            stores=op in('sq','sqi','sqd','div','rsqrt','sqrt','mtir','clip') or op.startswith('e') or 'acc' in parts[1].split(',')[0]
            for r in (regs if stores else regs[1:]): need=max(need,s.ready[int(r)])
        if l and l.startswith('waitq') and s.q_new: need=max(need,s.q_new[0]-1)
        if l and (l.startswith('div') or l.startswith('sqrt') or l.startswith('rsqrt')) and s.q_new: need=max(need,s.q_new[0]-1)
        if l and l.startswith('waitp') and s.p_new: need=max(need,s.p_new[0]-1)
        if need>s.t: s.t=need
        for t in (u,l or ''):
            parts=t.split(' ',1)
            if len(parts)<2: continue
            regs=re.findall(r'vf(\d+)',parts[1]); op=parts[0].split('.')[0]
            stores=op in('sq','sqi','sqd','div','rsqrt','sqrt','mtir','clip') or op.startswith('e') or 'acc' in parts[1].split(',')[0]
            if regs and not stores: s.ready[int(regs[0])]=s.t+4
    def upper(s,t,res):
        op,rest=t.split(' ',1); op,m=op.split('.'); a=[x.strip() for x in rest.split(',')]
        ks=s.lanes(m)
        def val(x,k):
            if x=='q': return s.q
            if x=='i': return s.i
            if x=='acc': return s.acc[k]
            if x[-1] in L: return s.reg(int(x[2:-1]))[L.index(x[-1])]
            return s.reg(int(x[2:]))[k]
        if op=='clip': s.flags.append(('clip',)); return
        if op.startswith('itof') or op.startswith('ftoi') or op=='abs':
            for k in ks: res.append((int(a[0][2:]),k,un(op,val(a[1],k))))
            return
        if op in('opmula','opmsub'):
            x,y=s.reg(int(a[1][2:])),s.reg(int(a[2][2:]))
            for k in range(3):
                v=mul(x[(k+1)%3],y[(k+2)%3])
                if op=='opmula': s.acc[k]=v
                else: res.append((int(a[0][2:]),k,sub(s.acc[k],v)))
            return
        acc=a[0]=='acc'; b=op[:-1] if acc else op; out=[]
        for k in ks:
            x,y=val(a[1],k),val(a[2],k)
            v={'add':lambda:add(x,y),'sub':lambda:sub(x,y),'mul':lambda:mul(x,y),'madd':lambda:add(s.acc[k],mul(x,y)),'msub':lambda:sub(s.acc[k],mul(x,y)),'max':lambda:bi('max',x,y),'mini':lambda:bi('min',x,y)}[b]()
            out.append((k,v))
        for k,v in out:
            if acc: s.acc[k]=v
            else: res.append((int(a[0][2:]),k,v))
    def lower(s,t,pc,res,before):
        p=t.split(' ',1); op=p[0]; a=[x.strip() for x in p[1].split(',')] if len(p)>1 else []
        m='xyzw'
        if '.' in op: op,m=op.split('.')
        R=lambda x:before[int(x[2:])]
        vi=lambda x:s.vi[int(x[2:])]
        def setvi(x,v):
            if x!='vi0': s.vi[int(x[2:])]=v&0xffff
        def s16(v): return v-65536 if v&32768 else v
        if op in('lq','sq','ilw','isw'):
            off,base=a[1].rstrip(')').split('('); ad=(s16(vi(base))+int(off))&1023
            if op=='lq':
                for k in s.lanes(m): res.append((int(a[0][2:]),k,s.load(ad,k)))
            elif op=='sq':
                for k in s.lanes(m): s.store(ad,k,R(a[0])[k])
            elif op=='ilw': setvi(a[0],s.loadint(ad,s.lanes(m)[0]))
            else:
                for k in s.lanes(m): s.store(ad,k,('int',vi(a[0])))
            return
        if op in('lqi','sqi','lqd','sqd'):
            r=a[1].strip('()').replace('++','').replace('--','')
            if op in('lqd','sqd'): setvi(r,vi(r)-1)
            ad=vi(r)&1023
            for k in s.lanes(m):
                if op[0]=='l': res.append((int(a[0][2:]),k,s.load(ad,k)))
                else: s.store(ad,k,R(a[0])[k])
            if op in('lqi','sqi'): setvi(r,vi(r)+1)
            return
        if op in('ilwr','iswr'):
            ad=vi(a[1].strip('()'))&1023
            if op=='ilwr': setvi(a[0],s.loadint(ad,s.lanes(m)[0]))
            else:
                for k in s.lanes(m): s.store(ad,k,('int',vi(a[0])))
            return
        if op=='move' or op=='mr32':
            for k in s.lanes(m): res.append((int(a[0][2:]),k,R(a[1])[k if op=='move' else (k+1)%4]))
            return
        if op in('div','rsqrt'):
            x,y=R(a[1][:-1])[L.index(a[1][-1])],R(a[2][:-1])[L.index(a[2][-1])]
            s.q_new=(s.t+(7 if op=='div' else 13),div(x,y) if op=='div' else div(x,('sqrt',y))); return
        if op=='sqrt': s.q_new=(s.t+7,('sqrt',R(a[1][:-1])[L.index(a[1][-1])])); return
        if op in('waitq','waitp'): return
        if op=='mtir':
            v=R(a[1][:-1])[L.index(a[1][-1])]
            if v[0]=='int': setvi(a[0],v[1])
            elif islit(v): setvi(a[0],struct.unpack('<I',struct.pack('<f',v[1]))[0])
            else: s.vi[int(a[0][2:])]=0; s.notes=getattr(s,'notes',[])+['mtir of '+repr(v)[:60]]
            return
        if op=='mfir':
            for k in s.lanes(m): res.append((int(a[0][2:]),k,('int',vi(a[1]))))
            return
        if op=='mfp':
            for k in s.lanes(m): res.append((int(a[0][2:]),k,s.p))
            return
        if op=='xtop': setvi(a[0],s.top); return
        if op=='xitop': setvi(a[0],s.itop); return
        if op=='xgkick': s.kicks.append(vi(a[0])&1023); return
        if op[0]=='e':
            v=R(a[1][:-1]); s.p_new=(s.t+{'eleng':18,'erleng':24,'esadd':11,'ersadd':18,'esqrt':12,'ersqrt':18,'ercpr':12,'esum':12}.get(op,54),(op,v[0],v[1],v[2]) if op in('eleng','erleng','esadd','ersadd') else (op,v[L.index(a[1][-1])])); return
        if op in('iadd','isub','iand','ior'):
            x,y=vi(a[1]),vi(a[2]); setvi(a[0],{'iadd':x+y,'isub':x-y,'iand':x&y,'ior':x|y}[op]); return
        if op in('iaddi','iaddiu'): setvi(a[0],vi(a[1])+int(a[2])); return
        if op=='isubiu': setvi(a[0],vi(a[1])-int(a[2])); return
        if op in('fcand','fcor','fceq','fcget','fmand','fmor','fmeq','fsand','fsor','fseq'):
            setvi(a[0],0); 
            if op=='fmand': s.culls.append(pc)
            return
        if op in('fcset','fsset'): return
        if op=='b': return int(a[0],16)
        if op=='bal': setvi(a[0],(pc+16)//8); return int(a[1],16)
        if op=='jr': return vi(a[0])*8
        if op=='jalr':
            t=vi(a[1])*8; setvi(a[0],(pc+16)//8); return t
        x=s16(vi(a[0]))
        if op in('ibeq','ibne'):
            y=vi(a[1]); t=(vi(a[0])==y)==(op=='ibeq'); return int(a[2],16) if t else None
        t={'ibltz':x<0,'ibgtz':x>0,'iblez':x<=0,'ibgez':x>=0}[op]
        return int(a[1],16) if t else None
def text(e,k=None,top=0):
    o=e[0]
    if o=='lit': return '%g'%e[1]
    if o=='int': return '#%d'%e[1]
    if o=='mem':
        a=e[1]-top
        if 0<=a<192 and k is not None:
            d=a%64-k; return 'in%d%s.%s'%(a//64,'' if d==0 else '[%+d]'%d,L[e[2]])
        return ('top[%d].%s'%(a,L[e[2]]) if 0<=a<435 else 'mem[%d].%s'%(e[1],L[e[2]]))
    if o=='reg': return 'vf%d.%s'%(e[1],L[e[2]])
    if o in('q','p'): return o
    if o=='acc': return 'acc.'+L[e[1]]
    f=lambda x:text(x,k,top)
    if o=='add': return '(%s + %s)'%(f(e[1]),f(e[2])) if e[2][0]!='neg' else '(%s - %s)'%(f(e[1]),f(e[2][1]))
    if o=='mul': return '%s*%s'%(f(e[1]),f(e[2]))
    if o=='neg': return '-'+f(e[1])
    if o=='div': return '%s/(%s)'%(f(e[1]),f(e[2]))
    return '%s(%s)'%(o,', '.join(f(x) for x in e[1:]))
def extract(entry,itop,n=10,strips=None,top=0):
    strips=strips or [n]
    ints={(top+192,0):n,(top+192,1):n,(top+192,2):n}
    ints[(top+64-1,3)]=len(strips); ints[(top+64,3)]=len(strips)
    for k,c in enumerate(strips): ints[(top+65+k-1,3)]=c*3; 
    ints[(top+64,3)]=len(strips)
    for k,c in enumerate(strips): ints[(top+65+k,3)]=c*3
    m=Machine(ints,top,itop); m.run(entry); return m
if __name__=='__main__':
    entry=int(sys.argv[2],16); itop=int(sys.argv[3],16); n=10
    m=extract(entry,itop,n)
    print('kicks',m.kicks,'steps',len(m.trace),'cull tests',[hex(x) for x in m.culls][:4],getattr(m,'notes',''))
    at=m.kicks[-1]
    for v in (4,5):
        print('vertex',v)
        for q,name in enumerate(('st','rgba','xyzf')):
            for c in range(4):
                e=m.load(at+1+v*3+q,c)
                print('  %s.%s = %s'%(name,L[c],text(e,v,0)[:900]))
