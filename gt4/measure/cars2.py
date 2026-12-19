import re,sys,collections
cur=None;big=0;V=collections.OrderedDict()
for l in open(sys.argv[1],errors='replace'):
    if l.startswith('[plan] ') and ' with ' in l and ' draws' in l:
        m=re.search(r', (\d+) draws',l); big=int(m[1])>150
        if big and V: break
        continue
    if not big or not l.startswith('[long]'): continue
    v=re.search(r'view (\d+) z \S+ \+ \S+, rows (\S+) (\S+) (\S+) (\S+) /',l)
    t=int(re.search(r'(\d+) triangles',l)[1]); look=(re.search(r'look (\d)',l) or [0,'-'])[1]
    if not v: continue
    e=V.setdefault(int(v[1]),dict(n=0,t=0,w=float(v[5]),r=float(v[2]),look=look))
    e['n']+=1;e['t']+=t
cars=[]
for k,e in V.items():
    for c in cars:
        if abs(c['w']-e['w'])<3: break
    else:
        c=dict(w=e['w'],n=0,t=0,v=0,l=0); cars.append(c)
    c['n']+=e['n'];c['t']+=e['t'];c['v']+=1;c['l']+=e['look'] in '12'
print(sys.argv[2],'; '.join('w %.0f: %d draws %d tri %d matrices'%(c['w'],c['n'],c['t'],c['v']) for c in sorted(cars,key=lambda c:c['w']) if c['l']>2))
