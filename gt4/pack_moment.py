import sys,zlib,struct
d=open(sys.argv[1],'rb').read(); z=zlib.compress(d,9)
open(sys.argv[2],'wb').write(struct.pack('<I',len(d))+z); print(len(d),len(z)+4)
