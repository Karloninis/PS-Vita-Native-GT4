#!/usr/bin/env python3
import sys,numpy as np,collections
f=sys.argv[1]; d=np.fromfile(f,np.uint32); names=open(f+'.names').read().split('\n'); P=[]; k=0
while k<len(d):
    h=d[k:k+8].astype(np.int32); n=int(h[6]); a=d[k+8:k+8+2*n].reshape(-1,2); k+=8+2*n
    P.append(dict(id=int(d[k-2*n-8]),no=int(h[1]),up=int(h[2]),thread=int(h[3]),start=int(h[4]),end=int(h[5]),frame=int(h[7]),words=a[:,0]>>2,how=a[:,0]&3,reader=a[:,1]>>16,writer=a[:,1]&0xffff))
P.sort(key=lambda p:p['start']); by={p['no']:p for p in P}
def depth(p):
    n=0
    while p['up']>=0 and p['up'] in by: p=by[p['up']]; n+=1
    return n
def place(w):
    a=w*4
    return '%08X'%(a if a<0x2000000 else 0x70000000+a-0x2000000)
if sys.argv[2]=='list':
    for p in P: print('%s%-28s no %4d thread %2d frame %d time %5d-%5d  reads %6d writes %6d words'%('  '*depth(p),'f_%08X'%p['id'],p['no'],p['thread'],p['frame'],p['start'],p['end'],((p['how']&1)!=0).sum(),((p['how']&2)!=0).sum()))
elif sys.argv[2]=='against':
    import os
    lo,hi=(int(x,16)//4 for x in os.environ.get('STACK','6D0000-6DE400').split('-'))
    A=int(sys.argv[3],16); many=int(sys.argv[4]) if len(sys.argv)>4 else 6; todo=[p for p in P if p['id']==A]
    for n,a in enumerate(todo[:-1]):
        if n!=1: continue
        for b in P:
            if b['start']<a['end'] or b['start']>todo[n+1]['start'] or b['thread']!=a['thread'] and b['thread']<0: continue
            common,ia,ib=np.intersect1d(a['words'],b['words'],return_indices=True); ha,hb=a['how'][ia],b['how'][ib]; st=(common>=lo)&(common<hi)
            rw=((hb&2)!=0)&((ha&1)!=0)&~st; wr=((ha&2)!=0)&((hb&1)!=0)&~st; ww=((ha&2)!=0)&((hb&2)!=0)&((ha&1)==0)&((hb&1)==0)&~st
            if not (rw.any() or wr.any() or ww.any()): 
                print('%s%-12s %d free'%('  '*depth(b),'f_%08X'%b['id'],b['thread'])); continue
            def who(m,x,y): return ' '.join('%s(%s/%s)'%(place(int(w)),names[(a['reader'] if x=='r' else a['writer'])[i]][4:],names[(b['reader'] if y=='r' else b['writer'])[j]][4:]) for w,i,j in list(zip(common[m],ia[m],ib[m]))[:many])
            print('%s%-12s %d it writes what A reads: %d %s | reads what A writes: %d %s | both write: %d %s'%('  '*depth(b),'f_%08X'%b['id'],b['thread'],rw.sum(),who(rw,'r','w'),wr.sum(),who(wr,'w','r'),ww.sum(),who(ww,'w','w')))
elif sys.argv[2]=='cars':
    import os
    lo,hi=(int(x,16)//4 for x in os.environ.get('STACK','6D0000-6DE400').split('-'))
    ph=[int(x,16) for x in sys.argv[3:] if '=' not in x]; most=int(next((x[5:] for x in sys.argv[3:] if x.startswith('most=')),'30'))
    rounds=collections.defaultdict(lambda: collections.defaultdict(list))
    for p in P:
        if p['id'] in ph: rounds[p['up']][p['id']].append(p)
    bad=collections.defaultdict(set); n=0; uneven=0; words=0
    for up,by_phase in rounds.items():
        sizes={len(v) for v in by_phase.values()}
        if len(sizes)!=1: uneven+=1
        cars=max(sizes)
        if cars<2: continue
        n+=1
        R=[];W=[]
        for c in range(cars):
            r={};w={}
            for h in ph:
                if c>=len(by_phase.get(h,[])): continue
                q=by_phase[h][c]
                for a_,how,rd,wr in zip(q['words'].tolist(),q['how'].tolist(),q['reader'].tolist(),q['writer'].tolist()):
                    if lo<=a_<hi: continue
                    if how&1 and a_ not in w: r.setdefault(a_,(h,rd))
                    if how&2: w.setdefault(a_,(h,wr))
            R.append(r);W.append(w); words+=len(w)
        for i in range(cars):
            for j in range(cars):
                if i==j: continue
                for a_ in W[i].keys()&R[j].keys(): bad[a_].add(('read',W[i][a_],R[j][a_]))
                if i<j:
                    for a_ in W[i].keys()&W[j].keys(): bad[a_].add(('written',W[i][a_],W[j][a_]))
    print('%d rounds (%d uneven), %d words written; %d words in the way'%(n,uneven,words,len(bad)))
    lines=collections.defaultdict(list)
    for a_ in sorted(bad): lines[a_>>4].append(a_)
    for l in list(sorted(lines))[:most]:
        s_=set().union(*(bad[a_] for a_ in lines[l]))
        print('  ',' '.join(place(a_) for a_ in lines[l][:4]),'(%d)'%len(lines[l]),'; '.join(sorted({'%s: by %X %s, by %X %s'%(k,x[0],names[x[1]][4:],y[0],names[y[1]][4:]) for k,x,y in s_})[:5]))
    if len(lines)>most: print('   and %d more lines'%(len(lines)-most))
elif sys.argv[2]=='later':
    import os
    lo,hi=(int(x,16)//4 for x in os.environ.get('STACK','6D0000-6DE400').split('-'))
    ph=[int(x,16) for x in sys.argv[3:] if '=' not in x]; most=int(next((x[5:] for x in sys.argv[3:] if x.startswith('most=')),'12'))
    groups=[]
    for p in P:
        if p['id'] not in ph: continue
        if groups and groups[-1][0]['up']==p['up']: groups[-1].append(p)
        else: groups.append([p])
    print('%d times'%len(groups))
    tell=collections.OrderedDict()
    for n,g in enumerate(groups[:-1]):
        R={};W={}
        for q in g:
            for a_,how,rd,wr in zip(q['words'].tolist(),q['how'].tolist(),q['reader'].tolist(),q['writer'].tolist()):
                if lo<=a_<hi: continue
                if how&1: R.setdefault(a_,rd)
                if how&2: W.setdefault(a_,wr)
        end=max(q['end'] for q in g); stop=groups[n+1][0]['start']; inside=set()
        up=set(); q=g[0]
        while q['up']>=0 and q['up'] in by: up.add(q['up']); q=by[q['up']]
        for b in P:
            if b['start']<end or b['start']>=stop or b['thread']==-1: continue
            if b['up'] in inside and b['up'] not in up: pass
            key='  '*depth(b)+'f_%08X (thread %d)'%(b['id'],b['thread'])
            t=tell.setdefault(key,[0,collections.Counter()]); t[0]+=1
            for a_,how,rd,wr in zip(b['words'].tolist(),b['how'].tolist(),b['reader'].tolist(),b['writer'].tolist()):
                if lo<=a_<hi: continue
                if a_ in W: t[1][(place(a_),'%s it has written'%('reads what' if how&1 else 'writes where'),names[W[a_]][4:],names[rd if how&1 else wr][4:])]+=1
                elif a_ in R and how&2: t[1][(place(a_),'writes what it reads',names[R[a_]][4:],names[wr][4:])]+=1
    for key,(n,c) in tell.items():
        print('%s x%d: %s'%(key,n,'free' if not c else '%d words'%len(c)))
        if c and (len(key)-len(key.lstrip()))<=20:
            for (w,k,x,y),m in list(c.items())[:most]: print('      %s %s (%s / %s)'%(w,k,x,y))
elif sys.argv[2]=='beside':
    import os
    lo,hi=(int(x,16)//4 for x in os.environ.get('STACK','6D0000-6DE400').split('-'))
    k=sys.argv.index('--'); A={int(x,16) for x in sys.argv[3:k]}; B={int(x,16) for x in sys.argv[k+1:] if '=' not in x}; most=int(next((x[5:] for x in sys.argv[3:] if x.startswith('most=')),'20'))
    frames=collections.defaultdict(lambda: ([],[]))
    for p in P:
        if p['id'] in A: frames[p['frame']][0].append(p)
        elif p['id'] in B: frames[p['frame']][1].append(p)
    tell=collections.Counter(); n=0
    for a,b in frames.values():
        if not a or not b: continue
        n+=1; s=[]
        for side in (a,b):
            R={};W={}
            for q in side:
                for a_,how,rd,wr in zip(q['words'].tolist(),q['how'].tolist(),q['reader'].tolist(),q['writer'].tolist()):
                    if lo<=a_<hi: continue
                    if how&1 and a_ not in W: R.setdefault(a_,rd)
                    if how&2: W.setdefault(a_,wr)
            s.append((R,W))
        (ra,wa),(rb,wb)=s
        for a_ in wa.keys()&rb.keys(): tell[(place(a_),'A writes, B reads',names[wa[a_]][4:],names[rb[a_]][4:])]+=1
        for a_ in ra.keys()&wb.keys(): tell[(place(a_),'A reads, B writes',names[ra[a_]][4:],names[wb[a_]][4:])]+=1
        for a_ in wa.keys()&wb.keys(): tell[(place(a_),'both write',names[wa[a_]][4:],names[wb[a_]][4:])]+=1
    print(n,'frames;',len(tell),'words in the way')
    for (w,k_,x,y),m in sorted(tell.items())[:most]: print('   %s %s (%s / %s) x%d'%(w,k_,x,y,m))
else:
    A=int(sys.argv[3],16); B=int(sys.argv[4],16); many=int(sys.argv[5]) if len(sys.argv)>5 else 40
    tot=collections.Counter(); seen=collections.defaultdict(list); rounds=0
    for i,a in enumerate(P):
        if a['id']!=A: continue
        b=next((q for q in P[i+1:] if q['id']==B and q['start']>=a['end'] and q['thread']==a['thread']),None)
        if b is None: continue
        rounds+=1
        common,ia,ib=np.intersect1d(a['words'],b['words'],return_indices=True)
        ha,hb=a['how'][ia],b['how'][ib]
        for kind,m in (('A reads, B writes',((ha&1)!=0)&((ha&2)==0)&((hb&2)!=0)&((hb&1)==0)),('A reads, B reads and writes',((ha&1)!=0)&((ha&2)==0)&((hb&2)!=0)&((hb&1)!=0)),('A writes, B reads',((ha&2)!=0)&((hb&1)!=0)),('both write',((ha&2)!=0)&((hb&2)!=0)&((hb&1)==0))):
            for w,x,y in zip(common[m],ia[m],ib[m]):
                tot[kind]+=1; seen[(kind,int(w)>>4)].append((int(w),names[a['writer' if 'A writes' in kind or kind=='both write' else 'reader'][x]],names[b['reader' if kind=='A writes, B reads' else 'writer'][y]]))
    print('%d rounds;'%rounds,', '.join('%s: %.0f words'%(k,v/max(1,rounds)) for k,v in tot.items()))
    for kind in ('A reads, B writes','A reads, B reads and writes','A writes, B reads','both write'):
        L=[(at,v) for (kk,at),v in seen.items() if kk==kind]; L.sort()
        print('--',kind,len(L),'lines of 64 bytes')
        for at,v in L[:many]:
            print('  ',place(at<<4),'%5.1f words'%(len(v)/rounds),'A:',' '.join(sorted({x[1] for x in v})[:4]),' B:',' '.join(sorted({x[2] for x in v})[:4]))
        if len(L)>many: print('   ... and %d more'%(len(L)-many))
