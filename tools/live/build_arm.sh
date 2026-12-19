#!/bin/bash
D=/opt/gt4gxm/gt4vita; G=/opt/gt4gxm/gt4; N=${1:-live_arm}; shift; O=$D/build_arm/$N; mkdir -p $O
if [ "$EE" = fast ]; then NOT=dispatch.cpp; GAME=${GAME:-$G/obj_ef}; S="thunks_arm thunks_ee"; else NOT=/ee.cpp; GAME=${GAME:-$G/obj_vita}; S=thunks_arm; fi
F="-std=gnu++20 -O2 -g -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -DPS2_FAST_FLOAT -DPS2_GPU_VU -DPS2_HW -DLIVE_NO_GL -ffp-contract=off -fno-math-errno -fno-trapping-math -frounding-math -w -I$D/core/runtime/include -I$D/core/runtime/src -I$D/core/recomp -I$D/tools/gsreplay -I$D $*"
K="-O3 -funsafe-math-optimizations -fno-associative-math -fno-reciprocal-math -fsigned-zeros -fno-tree-vectorize -fno-rounding-math"
cat > $O/Makefile <<MK
SRC := $(cd $D && ls core/runtime/src/*.cpp core/runtime/src/ipu/*.cpp core/runtime/src/gs/*.cpp core/runtime/src/iop/*.cpp core/recomp/r5900.cpp tools/live/live.cpp | grep -v "$NOT" | tr '\n' ' ')
OBJ := \$(patsubst %.cpp,$O/%.o,\$(subst /,_,\$(SRC))) $(for s in $S; do echo -n "$O/$s.o "; done)
all: $D/out/$N
$D/out/$N: \$(OBJ) \$(wildcard $GAME/*.o) \$(wildcard $G/gen_iop/iop_vita.o) \$(wildcard ${VUO:-$G/obj_vita_vu}/*.o)
	arm-linux-gnueabihf-g++ -no-pie $LD \$^ -o \$@ -lpthread 2>&1 | grep -E "error|undefined|multiple" | head -20
$O/thunks%.o: $D/core/runtime/src/thunks%.S
	arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -c \$< -o \$@
define rule
$O/\$(patsubst %.cpp,%.o,\$(subst /,_,\$(1))): $D/\$(1) \$(wildcard $D/core/runtime/include/ps2/*.hpp) \$(wildcard $D/core/runtime/src/*.hpp) \$(wildcard $D/core/runtime/src/gs/*.hpp)
	arm-linux-gnueabihf-g++ $F \$(if \$(findstring kernels,\$(1)),$K) -c \$\$< -o \$\$@
endef
\$(foreach s,\$(SRC),\$(eval \$(call rule,\$(s))))
MK
make -s -j2 -f $O/Makefile
