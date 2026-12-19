import sys,struct
d=bytearray(open(sys.argv[1],'rb').read()); P=528
par=[bin(b).count('1')&1 for b in range(256)]; cp=[sum(par[b&m]<<i for i,m in enumerate([0x55,0x33,0x0F,0,0xAA,0xCC,0xF0])) for b in range(256)]
def ecc(s):
    c,l0,l1=0x77,0x7F,0x7F
    for i,b in enumerate(s):
        c^=cp[b]
        if par[b]: l0^=~i; l1^=i
    return bytes([c,l0&0x7F,l1&0x7F])
def seal(n):
    o=n*P
    for k in range(4): d[o+512+3*k:o+515+3*k]=ecc(d[o+128*k:o+128*k+128])
def whole(n): return all(d[n*P+512+3*k:n*P+515+3*k]==ecc(d[n*P+128*k:n*P+128*k+128]) for k in range(4))
ppc,=struct.unpack_from('<H',d,42); cpc,alloc,end,root=struct.unpack_from('<IIII',d,48); ifc=struct.unpack_from('<32I',d,80)
def cluster(n): return b''.join(bytes(d[(n*ppc+k)*P:(n*ppc+k)*P+512]) for k in range(ppc))
def put(n,at,b):
    pg=n*ppc+at//512; o=pg*P+at%512; d[o:o+len(b)]=b; seal(pg)
def fat_at(n): return struct.unpack_from('<I',cluster(ifc[n//65536]),4*(n//256%256))[0],4*(n%256)
def fat(n): c,o=fat_at(n); return struct.unpack_from('<I',cluster(c),o)[0]
def chain(c):
    out=[]
    while len(out)<10000:
        out.append(c); f=fat(c)
        if f==0xFFFFFFFF: return out
        c=f&0x7FFFFFFF
print('super block whole:',whole(0),'root page whole:',whole((alloc+root)*ppc))
gone=[]
def drop(first):
    for c in chain(first): gone.append(c)
def entries(first,n):
    D=b''.join(cluster(alloc+x) for x in chain(first))
    for k in range(n):
        e=D[k*512:k*512+512]; mode,_,length=struct.unpack_from('<HHI',e,0); yield k,mode,length,struct.unpack_from('<I',e,16)[0],e[64:96].split(b'\0')[0].decode()
n0,=struct.unpack_from('<I',cluster(alloc+root),4)
for k,mode,length,first,name in list(entries(root,n0)):
    if k<2 or not mode&0x8000: continue
    print('away:',name,hex(mode),length)
    if mode&0x20:
        for k2,m2,l2,f2,n2 in list(entries(first,length)):
            if k2>=2 and m2&0x8000 and m2&0x10 and l2: drop(f2)
    drop(first)
rc=chain(root)
for c in gone+rc[1:]:
    f,o=fat_at(c); put(f,o,struct.pack('<I',0x7FFFFFFF))
    for k in range(ppc): q=((alloc+c)*ppc+k)*P; d[q:q+P]=b'\xFF'*P
if len(rc)>1: f,o=fat_at(root); put(f,o,b'\xFF\xFF\xFF\xFF')
put(alloc+root,4,struct.pack('<I',2))
print(len(gone),'clusters free again; root had',len(rc))
open(sys.argv[2],'wb').write(d)
