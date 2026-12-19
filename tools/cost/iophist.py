import numpy as np
h=np.fromfile('/tmp/iophist.bin',np.uint32).astype(float)
tot=h.sum(); print('%.0f instructions'%tot)
idx=np.flatnonzero(h); groups=[]; start=idx[0]; prev=idx[0]
for i in idx[1:]:
    if i-prev>24: groups.append((start,prev)); start=i
    prev=i
groups.append((start,prev))
g=sorted(((h[a:b+1].sum(),a*4,b*4) for a,b in groups),reverse=True)
for s,a,b in g[:14]: print('%5.1f%%  %06X-%06X'%(100*s/tot,a,b))
top=np.argsort(-h)[:40]; print(' '.join('%06X:%.1f%%'%(i*4,100*h[i]/tot) for i in sorted(top)))
