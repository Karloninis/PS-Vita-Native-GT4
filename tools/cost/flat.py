#!/usr/bin/env python3
import subprocess,sys,re,collections
elf,name=sys.argv[1],sys.argv[2]; many=int(sys.argv[3]) if len(sys.argv)>3 else 60; root=sys.argv[4] if len(sys.argv)>4 else None
sym={}
for l in subprocess.run(['arm-linux-gnueabihf-nm','-C','--defined-only',elf],capture_output=True,text=True).stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwWvV' and not p[2].startswith('$'): sym[int(p[0],16)&~1]=p[2]
def short(a):
    s=sym.get(a,'%x'%a if a else 'top'); return re.sub(r'\((?!anonymous).*','',s.replace('(anonymous namespace)::','~').replace('ps2::',''))[:60]
L=open('/tmp/tree/%s.tree'%name).read().split('\n'); frames=float(L[0])
N=[(int(a),int(b),int(c,16),int(d),int(e)) for a,b,c,d,e in (l.split() for l in L[1:] if l)]
inside={0:root is None}; own=collections.Counter(); calls=collections.Counter(); total=0
for k,up,f,n,c in N:
    if k: inside[k]=inside.get(up,False) or (root is not None and root in short(f))
    if not inside[k]: continue
    own[f]+=c; calls[f]+=n; total+=c
print('%.2f ms'%(total/frames/5e6)); so=0
for k,(f,c) in enumerate(own.most_common(many)):
    so+=c; print('%-44s %6.3f ms  %7.1f calls %6.0f cycles each  %5.1f%%'%(short(f),c/frames/5e6,calls[f]/frames,c*100/max(1,calls[f])/1 if 0 else c/ (calls[f] or 1)/10,so/total*100))
