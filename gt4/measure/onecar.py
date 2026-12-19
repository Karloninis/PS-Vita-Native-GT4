import re,sys
w0=float(sys.argv[2]);big=0;seen=False;out=[]
for l in open(sys.argv[1],errors='replace'):
    if l.startswith('[plan] ') and ' with ' in l and ' draws' in l:
        m=re.search(r', (\d+) draws',l); big=int(m[1])>150
        if big and seen: break
        seen|=big; continue
    if not big or not l.startswith('[long]'): continue
    v=re.search(r'view (\d+) z \S+ \+ \S+, rows (\S+) (\S+) (\S+) (\S+) /',l)
    if not v or abs(float(v[5])-w0)>3: continue
    m=re.match(r'\[long\]\s+(\d+) (\w{8}) (.*?) fix',l); t=re.search(r'tex (\d+)\S* a (\S+) va (\S+), (\d+) triangles',l); look=re.search(r'look (\d)',l); ab=re.search(r"lamps' alpha (.*?);",l)
    out.append('%s v%s L%s %s tex %s tri %s w %s %s'%(m[1],v[1],look[1],m[2],t[1],t[4],v[5],''))
print(len(out)); 
for o in out: print(o)
