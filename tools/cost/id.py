import re,sys
src=open('/tmp/iopdis.py').read()
i=src.index('def d(a):'); j=src.find('\n\n',i)
code=src[:i]+src[i:]
lines=src.split('\n'); keep=[]
for l in lines:
    if l and not l[0].isspace() and not l.startswith(('import','r=','R=','def')): break
    keep.append(l)
exec('\n'.join(keep))
import numpy as np
h=np.fromfile('/tmp/iophist.bin',np.uint32)
a,b=int(sys.argv[1],16),int(sys.argv[2],16)
for x in range(a,b,4): print('%06X %8d  %s'%(x,h[x//4],d(x)))
