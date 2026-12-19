import re,sys,collections
pics=[];cur=None
for l in open(sys.argv[1],errors='replace'):
    if l.startswith('[plan] ') and ' with ' in l and ' draws' in l:
        m=re.match(r'\[plan\] (\S+) with (\S+).*?, (\d+) draws',l)
        cur={'name':m[1],'n':int(m[3]),'d':[]}; pics.append(cur)
    elif l.startswith('[long]') and cur is not None:
        m=re.match(r'\[long\]\s+(\d+) (\w{8}) (.*?) (unit |blend |no )(\d{4}) fix ([\d.]+) test (\d) .*? date (\d) wr (\d\d) depth (\d)(w?) tex (\d+)(\S*) a .*?, (\d+) triangles',l)
        if not m: print('??',l[:200]); continue
        v=re.search(r'view (\d+) ',l); look=re.search(r'look (\d)',l)
        cur['d'].append(dict(n=int(m[1]),key=m[2],what=m[3],blend=m[4].strip(),abcd=m[5],fix=m[6],test=m[7],depth=m[10]+m[11],tex=m[12],tri=int(m[14]),view=int(v[1]) if v else 0,look=look[1] if look else '-',win=re.search(r'window ([\d ]+)',l)[1]))
for p in pics:
    if p['n']<200: continue
    D=p['d']; print('==',p['name'],p['n'],'draws, alive',len(D),'triangles',sum(d['tri'] for d in D),'views',len(set(d['view'] for d in D)))
    op=[d for d in D if d['blend']=='no' and d['depth']=='2w']
    print(' opaque',len(op),'other',len(D)-len(op))
    k=lambda d:(d['key'],d['tex'],d['view'],d['win'],d['fix'])
    print(' opaque: distinct with view',len(set(map(k,op))),' without view',len(set((d['key'],d['tex'],d['win']) for d in op)),' views',len(set(d['view'] for d in op)))
    c=collections.Counter()
    for a,b in zip(D,D[1:]): c[('V' if a['view']!=b['view'] else '-')+('T' if a['tex']!=b['tex'] else '-')+('K' if a['key']!=b['key'] else '-')]+=1
    print(' changes from one to the next',dict(c))
    c=collections.Counter((d['key'],d['blend'],d['abcd'],d['depth'],'test'+d['test'],'look'+d['look'],d['what']) for d in D)
    for a,n in c.most_common(26): print('  %4d'%n,a)
    vs=collections.Counter(d['view'] for d in D)
    print(' draws per view:',sorted(vs.values(),reverse=True)[:60])
    small=sum(1 for d in D if d['tri']<=4); print(' with at most 4 triangles:',small,' at most 12:',sum(1 for d in D if d['tri']<=12))
    break
