import glob,sys,numpy as np
from PIL import Image
R={}
for d in sys.argv[1:]:
    r={}
    for p in sorted(glob.glob('/tmp/sun/%s/*.ppm'%d)):
        a=np.asarray(Image.open(p).convert('RGB')).astype(np.float32); r[int(p[-9:-4])]=(a[:60,560:640].mean(),a[230:330,330:420].mean(),a[60:200,300:420].mean(),a.mean())
    R[d]=r
ks=sorted(set.intersection(*[set(r) for r in R.values()]))
for d in sys.argv[1:]:
    r=R[d]; print(d)
    for c,n in enumerate(('corner','road','sky','all')):
        v=np.array([r[k][c] for k in ks]); dv=np.abs(np.diff(v)); print('  %-7s mean %.1f, step from picture to picture: mean %.2f, largest %.1f at %d'%(n,v[40:].mean(),dv[40:].mean(),dv[40:].max(),ks[40+int(dv[40:].argmax())+1]))
        if n in ('corner','sky'): print('    ',' '.join('%d'%x for x in v[100:]))
