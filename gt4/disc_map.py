import struct, sys
P=sys.argv[1]; SIZE=52428800
def read(sector,count):
    o=sector*2048; out=b''
    while count*2048>len(out):
        i=(o+len(out))//SIZE; k=(o+len(out))%SIZE
        with open('%s/%03d.bin'%(P,i),'rb') as f: f.seek(k); out+=f.read(min(count*2048-len(out),SIZE-k))
    return out
def walk(lba,size,prefix,base=0):
    d=read(base+lba,(size+2047)//2048); o=0
    while o<size:
        n=d[o]
        if not n: o=(o//2048+1)*2048; continue
        r=d[o:o+n]; o+=n; name=r[33:33+r[32]]
        if name in (b'\0',b'\1'): continue
        l,s=struct.unpack_from('<I',r,2)[0],struct.unpack_from('<I',r,10)[0]
        print('%10d %12d  piece %3d-%3d  %s%s'%(base+l,s,(base+l)*2048//SIZE,((base+l)*2048+max(s,1)-1)//SIZE,prefix,name.decode('latin1')))
        if r[25]&2: walk(l,s,prefix+name.decode('latin1')+'/',base)
p=read(16,1); assert p[1:6]==b'CD001'
print('volume',p[40:72].decode().strip(),'sectors',struct.unpack_from('<I',p,80)[0])
walk(struct.unpack_from('<I',p,158)[0],struct.unpack_from('<I',p,166)[0],'')
