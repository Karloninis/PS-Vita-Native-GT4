#!/bin/bash
set -e
. /opt/gt4gxm/gt4vita/vita_flags.sh
NAME=$1; GEN=$2; ID=$3; TITLE=$4; DEF=$5
B=$ROOT/build_vita; G=$B/game_$NAME; mkdir -p $G $ROOT/out
$ROOT/build_core_vita.sh
GF="${VFLAGS//-I$ROOT\/gen /-I$GEN }"
cat > $G/Makefile <<MK
OBJ := \$(patsubst $GEN/%.cpp,$G/%.o,\$(filter-out $GEN/vu1_%,\$(wildcard $GEN/*.cpp)))
VU := \$(patsubst $GEN/%.cpp,$G/%.o,\$(filter $GEN/vu1_%,\$(wildcard $GEN/*.cpp)))
all: \$(OBJ) \$(VU)
$G/vu1_%.o: $GEN/vu1_%.cpp
	$VCXX $VUFLAGS -w -c \$< -o \$@
$G/%.o: $GEN/%.cpp
	$VCXX $GF -w -c \$< -o \$@
MK
make -s -k -j2 -f $G/Makefile
for f in game console; do $VCXX $VFLAGS $DEF -Wall -Wextra -c $ROOT/vita/$f.cpp -o $G/app_$f.o; done
$VCXX -Wl,-q -Wl,-z,nocopyreloc -O2 $G/*.o $B/core/libps2core.a -o $G/app.elf \
  -lvita2d -lfreetype -lpng16 -ljpeg -lz -lbz2 -lSceDisplay_stub -lSceGxm_stub -lSceCtrl_stub -lScePower_stub -lSceAudio_stub -lSceSysmodule_stub -lSceCommonDialog_stub -lScePgf_stub -lScePvf_stub \
  -lSceAppMgr_stub -lSceAppUtil_stub -lSceRtc_stub -lpthread -lm 2>&1 | grep -E "error|undefined" | head -20
arm-vita-eabi-size $G/app.elf
arm-vita-eabi-strip -g $G/app.elf -o $G/app.stripped.elf
vita-elf-create $G/app.stripped.elf $G/app.velf > /dev/null
vita-make-fself -c $G/app.velf $G/eboot.bin
vita-mksfoex -s TITLE_ID=$ID -s APP_VER=00.01 "$TITLE" $G/param.sfo
ADD=""; [ -n "$DEF" ] && ADD="--add $ROOT/ps2test/ps2test.elf=ps2test.elf"
vita-pack-vpk -s $G/param.sfo -b $G/eboot.bin $ADD --add $ROOT/vita/assets/icon0.png=sce_sys/icon0.png $ROOT/out/$NAME.vpk
ls -la $ROOT/out/$NAME.vpk
