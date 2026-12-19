import sys,glob,os,numpy as np,cv2
a,b,d=sys.argv[1:4]
for f in sorted(glob.glob(d+'/'+a+'_*.ppm')):
    g=f.replace(a,b)
    if not os.path.exists(g): continue
    x=cv2.imread(f);y=cv2.imread(g)
    e=cv2.absdiff(x,y).max(axis=2)
    n=int((e>8).sum())
    if n: print(os.path.basename(f)[-9:-4],'%.3f%%'%(100*n/e.size),'max',int(e.max()))
