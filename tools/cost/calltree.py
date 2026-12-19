#!/usr/bin/env python3
import sys,re
f,frames,root=sys.argv[1],float(sys.argv[2]),sys.argv[3]; least=float(sys.argv[4]) if len(sys.argv)>4 else 1; depth=int(sys.argv[5]) if len(sys.argv)>5 else 12
names={}; own={}; edge={}; cur=None; callee=None; pending=False
def name(s):
    m=re.match(r'\((\d+)\)(?: (.*))?$',s)
    if m.group(2): names[m.group(1)]=m.group(2)
    return m.group(1)
for l in open(f):
    l=l.rstrip('\n')
    if l.startswith('fn='): cur=name(l[3:])
    elif l.startswith('cfn='): callee=name(l[4:])
    elif l.startswith('calls='): pending=True; calls=int(l[6:].split()[0])
    elif l and (l[0].isdigit() or l[0] in '+-*'):
        p=l.split()
        if len(p)<2: continue
        c=int(p[1])
        if pending:
            e=edge.setdefault(cur,{}).setdefault(callee,[0,0]); e[0]+=calls; e[1]+=c; pending=False
        else: own[cur]=own.get(cur,0)+c
def short(s): return re.sub(r'\((?!anonymous).*','()',s.replace('(anonymous namespace)::','~').replace('ps2::','').replace("'2",''))[:70]
total={}
for a in set(own)|set(edge): total[a]=own.get(a,0)+sum(e[1] for b,e in edge.get(a,{}).items() if b!=a)
start=[k for k,v in names.items() if root in v]
start=max(start,key=lambda k: total.get(k,0)); whole=total[start]
print('%s: %.0f K per frame'%(short(names[start]),whole/frames/1e3))
def show(a,share,calls,d,seen):
    for b,e in sorted(edge.get(a,{}).items(),key=lambda x:-x[1][1]):
        if b==a or b in seen: continue
        v=e[1]*share
        if v/whole*100<least: continue
        print('%s%7.0f K %5.1f%%  own %6.0f K  %7.1f calls  %s'%('  '*d,v/frames/1e3,v/whole*100,own.get(b,0)*v/max(total[b],1)/frames/1e3,e[0]*share/frames,short(names[b])))
        if d<depth: show(b,share*e[1]/max(total[b],1),e[0],d+1,seen|{b})
show(start,1,1,1,{start})
