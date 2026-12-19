import re,sys
t=open(sys.argv[1],errors='replace').read()
f0,f1=int(sys.argv[2]),int(sys.argv[3]); least=float(sys.argv[4]) if len(sys.argv)>4 else 1.0
last=None
for m in re.finditer(r'frame (\d+)  speed ([\d.]+)%  ([\d.]+) fps  cpu ([-\d.]+)  vu ([-\d.]+)  gs ([-\d.]+) ms\n(.*?)(?=\nframe \d+  speed|\Z)',t,re.S):
    n=int(m.group(1)); b=m.group(7)
    def part(name):
        k=re.search(name+r'[^=\n]*= ([^\n]*)',b)
        return {a.strip():float(v) for a,v in re.findall(r'([a-zA-Z ]+?) ([\d.]+) \(',k.group(1))} if k else {}
    e=re.search(r'a picture every (\d+) blanks; the game.s thread: ([\d.]+) ms for a frame without one, ([\d.]+) with one; sound at ([\d.]+)',b)
    if f0<=n<=f1:
        g=lambda d:' '.join('%s %.1f'%(k,v) for k,v in sorted(d.items(),key=lambda x:-x[1]) if v>=least)
        w=re.search(r'for pictures ([\d.]+), lists ([\d.]+), vector unit ([\d.]+), pixels ([\d.]+)',b)
        print('%6d (+%4s) %5s%% %4s/s cpu %s vu %s gs %s'%(n,n-last if last else '-',m.group(2),m.group(3),m.group(4),m.group(5),m.group(6)),('every %s: %s/%s ms snd %s'%e.groups()) if e else '','wait p%s l%s v%s x%s'%w.groups() if w else '')
        print('        M:',g(part('main CPU, ms per frame'))); print('        V:',g(part('vector unit, ms per picture'))); print('        D:',g(part('drawing, ms per picture')))
    last=n
