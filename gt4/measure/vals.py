import re,sys
def rd(p):
    r={}
    for l in open(p,errors='replace'):
        m=re.match(r'\[small\] (\d+):(.*)',l)
        if m: r[int(m[1])]=[int(x,16)>>24 for x in m[2].split()]
    return r
for p in sys.argv[1:]:
    a=rd(p); ks=sorted(a); print(p,len(ks),ks[:1],ks[-1:]); print(' '.join('%d'%a[k][0] for k in ks))
