import re,sys
rows=[]; b={}
for l in open(sys.argv[1],errors='replace'):
    m=re.match(r'frame (\d+)\s+speed\s+([\d.]+)%\s+([\d.]+) fps\s+cpu\s+([\d.]+)\s+vu\s+([-\d.]+)\s+gs\s+([\d.]+) ms\s+and ([\d.]+)',l)
    if m:
        if b: rows.append(b)
        b={'fr':int(m[1]),'fps':float(m[3]),'cpu':float(m[4]),'vu':float(m[5]),'gs':float(m[6]),'bet':float(m[7])}; continue
    if not b: continue
    m=re.search(r'threads, ms per frame.*?: (.*)',l)
    if m:
        for k,v in re.findall(r'([a-zA-Z ]+?) ([\d.]+) \(',m[1]): b['t_'+k.strip()]=float(v)
    m=re.search(r'telling the GPU, ms per picture.*?other ([\d.]+) .*?draws ([\d.]+) \((\d+)\).*?scene begins ([\d.]+) \((\d+)\), scene ends ([\d.]+)',l)
    if m: b['T']=(float(m[1]),float(m[2]),int(m[3]),float(m[4]),int(m[5]),float(m[6]))
    m=re.search(r'models per picture: (\d+) by the GPU, (\d+) out of sight, (\d+) turned',l)
    if m: b['mod']=int(m[1])
    m=re.search(r'lists of pictures: (\d+) followed',l)
    if m: b['pics']=int(m[1])
    m=re.search(r'; ([\d.]+) ms of work, from the first scene to the end ([\d.]+)',l)
    if m: b['gpu']=(float(m[1]),float(m[2]))
rows.append(b)
prev=None
print(' frame  fps bet | pieces draws | per picture: V  cars/fr  D     T   (us/draw) beside | per frame game IOP chip | sum/fr | gpu')
for b in rows:
    if prev and 'mod' in b and b['mod']>int(sys.argv[2]) and b.get('pics'):
        n=b['fr']-prev['fr']; k=n/b['pics']
        g=lambda x:b.get('t_'+x,0)
        tot=sum(v for a,v in b.items() if a.startswith('t_'))
        print('%6d %5.1f %4.1f | %4d %4d | %5.1f %4.1f %5.1f %5.1f (%4.1f) %5.1f | %4.1f %4.1f %4.1f | %5.1f | %s'%(b['fr'],b['fps'],b['bet'],b['mod'],b['T'][2] if 'T' in b else 0,g('vector unit')*k,g('cars'),g('drawing')*k,g('telling the GPU')*k,g('telling the GPU')*k*1000/max(1,b['T'][2] if 'T' in b else 1),g('pictures beside')*k,g('game'),g('second processor'),g('sound chip'),tot,b.get('gpu')))
    prev=b
