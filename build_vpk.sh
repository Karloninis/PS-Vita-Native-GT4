#!/bin/bash
set -e
. /opt/gt4gxm/gt4vita/vita_flags.sh
B=$ROOT/build_vita; mkdir -p $B/gen $B/app $ROOT/out
$ROOT/build_core_vita.sh
for f in $ROOT/gen/*.cpp; do o=$B/gen/$(basename $f .cpp).o; [ $o -nt $f ] && [ $o -nt $B/core/libps2core.a ] || $VCXX $VFLAGS -w -c $f -o $o; done
for f in $ROOT/gen_vu_vita/*.cpp; do $VCXX $VUFLAGS -w -c $f -o $B/gen/$(basename $f .cpp).o; done
python3 $ROOT/tools/make_shaders.py
for f in main gpu console; do $VCXX $VFLAGS -Wall -Wextra -c $ROOT/vita/$f.cpp -o $B/app/$f.o; done
$VCXX -Wl,-q -Wl,-z,nocopyreloc -O2 $B/app/main.o $B/app/gpu.o $B/app/console.o $B/gen/*.o $B/core/libps2core.a -o $B/app/app.elf \
  -lvita2d -lvitashark -lSceShaccCgExt -lmathneon -ltaihen_stub -lSceShaccCg_stub -lSceKernelDmacMgr_stub -lfreetype -lpng16 -ljpeg -lz -lbz2 -lSceDisplay_stub -lSceGxm_stub -lSceCtrl_stub -lScePower_stub -lSceSysmodule_stub -lSceCommonDialog_stub -lScePgf_stub -lScePvf_stub \
  -lSceAppMgr_stub -lSceAppUtil_stub -lSceRtc_stub -lpthread -lm 2>&1 | grep -vE "^$" | head -40
arm-vita-eabi-size $B/app/app.elf
arm-vita-eabi-strip -g $B/app/app.elf -o $B/app/app.stripped.elf
vita-elf-create $B/app/app.stripped.elf $B/app/app.velf > /dev/null
vita-make-fself -c $B/app/app.velf $B/app/eboot.bin
vita-mksfoex -s TITLE_ID=KRLO00041 -s APP_VER=02.00 "PS2 Speed Test" $B/app/param.sfo
cp $ROOT/ps2test/ps2test.elf $B/app/ps2test.elf
vita-pack-vpk -s $B/app/param.sfo -b $B/app/eboot.bin \
  --add $B/app/ps2test.elf=ps2test.elf \
  --add $ROOT/vita/assets/icon0.png=sce_sys/icon0.png \
  --add $ROOT/vita/assets/bg.png=sce_sys/livearea/contents/bg.png \
  --add $ROOT/vita/assets/startup.png=sce_sys/livearea/contents/startup.png \
  --add $ROOT/vita/assets/template.xml=sce_sys/livearea/contents/template.xml \
  $ROOT/out/ps2speedtest.vpk
ls -la $ROOT/out/ps2speedtest.vpk
