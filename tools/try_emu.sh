#!/bin/bash
/opt/gt4gxm/gt4/link_vita.sh GT4Vita-test2 2>&1 | grep -iE " error|undefined"
cd /opt/gt4gxm/gt4vita && tools/emu_run.sh /opt/gt4gxm/gt4/out/GT4Vita-test2.vpk KRLO00042 ${1:-35} "x@6 x@9 x@12" ${1:-35} > /dev/null 2>&1
f=$(ls out/emu/*.png | tail -1); python3 -c "
from PIL import Image; import sys
Image.open('$f').crop((160,128,1120,672)).resize((640,363)).save('/tmp/emu.png')"
grep "sceClibPrintf" out/emu/vita3k.log | grep -v "per frame" | tail -2 | cut -c40-200
