#!/bin/bash
set -e
. /opt/gt4gxm/gt4vita/vita_flags.sh
O=$ROOT/build_arm; mkdir -p $O/core $O/gen
LF="-std=gnu++20 -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -DPS2_FAST_FLOAT -ffp-contract=off -fno-math-errno -frounding-math -I$ROOT/core/runtime/include -I$ROOT/core/runtime/src -I$ROOT/core/recomp -I$ROOT -w"
cat > $O/Makefile <<MK
SRC := $(cd $ROOT/core && ls runtime/src/*.cpp runtime/src/ipu/*.cpp runtime/src/gs/*.cpp runtime/src/iop/*.cpp recomp/r5900.cpp | tr '\n' ' ')
OBJ := \$(patsubst %.cpp,$O/core/%.o,\$(subst /,_,\$(SRC))) $O/core/thunks_arm.o
GEN := \$(patsubst $ROOT/gen/%.cpp,$O/gen/%.o,\$(wildcard $ROOT/gen/*.cpp))
GENVU := \$(patsubst $ROOT/gen_vu_vita/%.cpp,$O/gen/%.o,\$(wildcard $ROOT/gen_vu_vita/*.cpp))
HDR := \$(wildcard $ROOT/core/runtime/include/ps2/*.hpp) \$(wildcard $ROOT/core/runtime/src/*.hpp)
all: $O/test_arm
$O/test_arm: \$(OBJ) \$(GEN) \$(GENVU) $O/host_test.o
	arm-linux-gnueabihf-g++ -static \$^ -o \$@ -lpthread
$O/host_test.o: $ROOT/host_test.cpp \$(HDR)
	arm-linux-gnueabihf-g++ $LF -c \$< -o \$@
$O/gen/%.o: $ROOT/gen/%.cpp \$(HDR)
	$VCXX $VFLAGS -w -c \$< -o \$@
$O/gen/vu1_%.o: $ROOT/gen_vu_vita/vu1_%.cpp \$(HDR)
	$VCXX $VUFLAGS -w -c \$< -o \$@
$O/core/thunks_arm.o: $ROOT/core/runtime/src/thunks_arm.S
	arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -c \$< -o \$@
define rule
$O/core/\$(patsubst %.cpp,%.o,\$(subst /,_,\$(1))): $ROOT/core/\$(1) \$(HDR)
	arm-linux-gnueabihf-g++ $LF -c \$\$< -o \$\$@
endef
\$(foreach s,\$(SRC),\$(eval \$(call rule,\$(s))))
MK
make -s -j2 -f $O/Makefile
