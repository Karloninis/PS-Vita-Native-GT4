import glob,collections,re,bisect,subprocess
G='/opt/gt4gxm/gt4/'
starts=sorted(int(m,16) for m in re.findall(r'u32 f_([0-9A-F]{8})\(u32 e\);',open(G+'gen_hot/functions.hpp').read()))
def load(names):
    c=collections.Counter()
    for n in names:
        for l in open('/tmp/seen/%s.txt'%n) if glob.glob('/tmp/seen/%s.txt'%n) else []:
            a,k=l.split(); c[starts[bisect.bisect_right(starts,int(a,16))-1]]+=int(k)
    return c
race=load(['race','race1','race2','night']); every=collections.Counter()
for l in open(G+'seen.txt'):
    a,k=l.split(); every[starts[bisect.bisect_right(starts,int(a,16))-1]]+=int(k)
size={}
for o in glob.glob(G+'obj_hot/*.o'):
    for l in subprocess.run(['arm-linux-gnueabihf-nm','-S',o],capture_output=True,text=True).stdout.splitlines():
        m=re.match(r'([0-9a-f]+) ([0-9a-f]+) [tT] _ZN3gen10f_([0-9A-F]{8})Ej',l)
        if m: size[int(m.group(3),16)]=int(m.group(2),16)
often=set()
for p in glob.glob(G+'gen_hot/*.cpp'):
    for m in re.finditer(r'^EE_OFTEN u32 f_([0-9A-F]{8})\(',open(p).read(),re.M): often.add(int(m.group(1),16))
def dense(c): return lambda f:-c[f]/max(size.get(f,100),1)
a=sorted((f for f in race if race[f]>0),key=dense(race)); b=sorted((f for f in often if f not in race),key=dense(every))
with open(G+'order.ld','w') as o:
    o.write('.text : {\n')
    for f in a+b: o.write('  *(.text%s._ZN3gen10f_%08XEj)\n'%('.hot' if f in often else '',f))
    o.write('  *(.text.hot.ps2_thunks)\n}\n')
print(len(a),'functions of a race, %.0f KB;'%(sum(size.get(f,0) for f in a)/1024),len(b),'others that run often, %.0f KB'%(sum(size.get(f,0) for f in b)/1024))
