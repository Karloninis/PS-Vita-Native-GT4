#!/bin/bash
D=/opt/gt4gxm/gt4vita; N=${1:-live}; shift; X="$*"; O=$D/build_x86/$N; mkdir -p $O
[ "$EE" = fast ] && NOT=dispatch.cpp || NOT=/ee.cpp
F="-std=gnu++20 -O2 -g -w -DPS2_HW -DPS2_GPU_VU -I$D/core/runtime/include -I$D/core/runtime/src -I$D/core/recomp -I$D/tools/gsreplay -I$D $X"
cat > $O/Makefile <<MK
SRC := $(cd $D && ls core/runtime/src/*.cpp core/runtime/src/ipu/*.cpp core/runtime/src/gs/*.cpp core/runtime/src/iop/*.cpp core/recomp/r5900.cpp tools/gsreplay/gl_backend.cpp tools/live/live.cpp | grep -v "$NOT" | tr '\n' ' ')
OBJ := \$(patsubst %.cpp,$O/%.o,\$(subst /,_,\$(SRC)))
all: $D/out/$N
$D/out/$N: \$(OBJ)
	${CXX:-clang++} $X \$(OBJ) $GENS -o \$@ -lEGL -lGLESv2 -lpthread
define rule
$O/\$(patsubst %.cpp,%.o,\$(subst /,_,\$(1))): $D/\$(1) \$(wildcard $D/core/runtime/include/ps2/*.hpp) \$(wildcard $D/core/runtime/src/*.hpp) \$(wildcard $D/core/runtime/src/gs/*.hpp)
	${CXX:-clang++} $F -c \$\$< -o \$\$@
endef
\$(foreach s,\$(SRC),\$(eval \$(call rule,\$(s))))
MK
make -s -j2 -f $O/Makefile
