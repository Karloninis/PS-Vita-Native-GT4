import glob,sys
from PIL import Image
fs=sorted(glob.glob('/opt/gt4gxm/gt4/shots/*.ppm')); n=int(sys.argv[2]) if len(sys.argv)>2 else 1; fs=fs[::n][:20]
W=Image.new('RGB',(4*362,((len(fs)+3)//4)*256),(40,0,40))
for k,f in enumerate(fs): W.paste(Image.open(f).convert('RGB').resize((360,254)),((k%4)*362,(k//4)*256))
W.save(sys.argv[1]); print(len(fs),fs[0][-9:-4],fs[-1][-9:-4],Image.open(fs[-1]).size)
