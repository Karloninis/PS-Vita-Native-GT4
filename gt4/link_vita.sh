#!/bin/bash
set -e
. /opt/gt4gxm/gt4vita/vita_flags.sh
NAME=${1:-GT4Vita}; DEF=$2; G=/opt/gt4gxm/gt4/app_vita; mkdir -p $G /opt/gt4gxm/gt4/out
$ROOT/build_core_vita.sh
for f in game console fast_gxm profile; do $VCXX $VFLAGS $DEF -Wall -Wextra -c $ROOT/vita/$f.cpp -o $G/app_$f.o; done
for PAD in 0 12288; do
  echo "extern const char ps2_pad[]; const char ps2_pad[$PAD + 4] __attribute__((used)) = {1};" > $G/pad.cpp
  $VCXX $VFLAGS -c $G/pad.cpp -o $G/app_pad.o
  $VCXX -Wl,-q -Wl,-z,nocopyreloc -Wl,--wrap=sceGxmInitialize,--wrap=sceGxmCreateContext,--wrap=_write_r $ORDER -O2 $G/app_*.o /opt/gt4gxm/gt4/${OBJ:-obj_ef}/*.o /opt/gt4gxm/gt4/obj_vita_vu/*.o /opt/gt4gxm/gt4/gen_iop/iop_vita.o $ROOT/build_vita/core/libps2core.a -o $G/app.elf \
    -lvita2d -lvitashark -lSceShaccCgExt -ltaihen_stub -lSceShaccCg_stub -lSceKernelDmacMgr_stub -lmathneon -lfreetype -lpng16 -ljpeg -lz -lbz2 -lSceDisplay_stub -lSceGxm_stub -lSceCtrl_stub -lScePower_stub -lSceAudio_stub -lSceSysmodule_stub -lSceCommonDialog_stub -lScePgf_stub -lScePvf_stub \
    -lSceKernelThreadMgr_stub -lSceAppMgr_stub -lSceAppUtil_stub -lSceRtc_stub -lpthread -lm 2>&1 | grep -E "error|undefined|overflow|truncated" | head -20
  arm-vita-eabi-size $G/app.elf
  if arm-vita-eabi-nm $G/app.elf | grep -E "ps2_(any_pointer|far_pointer|timeup)_veneer"; then echo "error: the thunks are too far away"; exit 1; fi
  arm-vita-eabi-strip -g $G/app.elf -o $G/app.stripped.elf
  vita-elf-create $G/app.stripped.elf $G/app.velf > $G/elf-create.log 2>&1 && OK=1 || OK=
  [ -n "$OK" ] && break
  tail -2 $G/elf-create.log
done
[ -n "$OK" ] || exit 1
vita-make-fself -c $G/app.velf $G/eboot.bin
vita-mksfoex -s TITLE_ID=KRLO00042 -s APP_VER=01.03 -d ATTRIBUTE2=12 "GT4-GXM" $G/param.sfo
$ROOT/vita/plugin/build.sh $G/gt4vita.skprx
L=/opt/gt4gxm/gt4/out/live_gxm
vita-pack-vpk -s $G/param.sfo -b $G/eboot.bin --add $L/icon0.png=sce_sys/icon0.png --add $L/pic0.png=sce_sys/pic0.png --add $L/bg.png=sce_sys/livearea/contents/bg-r4.png --add $L/start.png=sce_sys/livearea/contents/start-r4.png --add $L/template.xml=sce_sys/livearea/contents/template.xml \
  --add $L/loading.jpg=loading.jpg --add $ROOT/vita/package/licenses.txt=licenses.txt --add /opt/gt4gxm/gt4/card/empty.card=card.ps2 --add $G/gt4vita.skprx=gt4vita.skprx /opt/gt4gxm/gt4/out/$NAME.vpk
ls -la $G/*.elf $G/*.velf $G/eboot.bin /opt/gt4gxm/gt4/out/$NAME.vpk
