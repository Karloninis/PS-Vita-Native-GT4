import sys,subprocess,bisect
f=sys.argv[1];elf=sys.argv[2];least=float(sys.argv[3]);depth=int(sys.argv[4]);root=sys.argv[5] if len(sys.argv)>5 else None
L=open(f).read().split('\n');frames=int(L[0])
syms=[]
for l in subprocess.run(['arm-linux-gnueabihf-nm','--defined-only','-C',elf],capture_output=True,text=True).stdout.split('\n'):
    p=l.split(None,2)
    if len(p)==3 and p[1] in 'tTwW': syms.append((int(p[0],16)&~1,p[2]))
syms.sort();A=[s[0] for s in syms]
def name(a):
    i=bisect.bisect_right(A,a)-1
    return syms[i][1].split('(')[0].replace('ps2::','') if i>=0 else hex(a)
N={};kids={}
base=None
for l in L[1:]:
    p=l.split()
    if len(p)<5: continue
    k,par,fn,calls,cost=int(p[0]),int(p[1]),int(p[2],16),int(p[3]),int(p[4])
    N[k]=[par,fn,calls,cost]; kids.setdefault(par,[]).append(k)
sys.setrecursionlimit(10000)
inc={}
def total(k):
    if k in inc: return inc[k]
    inc[k]=N[k][3]+sum(total(c) for c in kids.get(k,[]) if c!=k); return inc[k]
roots=[k for k in N if N[k][0]<0 or N[k][0] not in N or N[k][0]==k]
alltot=sum(total(k) for k in roots)
scale=1.0
fnmap={}
def show(k,d):
    t=total(k)
    if t<alltot*least/100 or d>depth: return
    print('%s%s  x%.1f  %.1f%%  own %.1f%%'%('  '*d,name(N[k][1]),N[k][2]/frames,100*t/alltot,100*N[k][3]/alltot))
    for c in sorted([c for c in kids.get(k,[]) if c!=k],key=total,reverse=True): show(c,d+1)
if root:
    for k in N:
        if name(N[k][1]).endswith(root): show(k,0)
else:
    for k in sorted(roots,key=total,reverse=True): show(k,0)
